# SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

"""Score aligned RGBA8 motion outputs against known references, using CPU only.

Example: python score_motion.py --manifest motion-manifest.json --ffmpeg PATH
The first warmup frames are discarded, including the temporal warmup boundary.
"""
from pathlib import Path
import argparse
import hashlib
import json
import math
import os
import re
import subprocess
import sys
import tempfile

# Avoid BLAS worker pools competing with separately scheduled GPU experiments.
os.environ.setdefault('OPENBLAS_NUM_THREADS', '1')
os.environ.setdefault('OMP_NUM_THREADS', '1')
np = None


def numpy():
    global np
    if np is None:
        import numpy as module
        np = module
    return np


def sha256(path):
    digest = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(chunk)
    return digest.hexdigest()


def file_record(value, expected_hash=None, base=Path('.')):
    if isinstance(value, dict):
        expected_hash = value.get('sha256', expected_hash)
        value = value['path']
    path = Path(value)
    if not path.is_absolute():
        path = base / path
    if not isinstance(expected_hash, str) or not re.fullmatch('[0-9a-fA-F]{64}', expected_hash):
        raise ValueError('A SHA256 is required for ' + str(path))
    return {'path': path.resolve(), 'sha256': expected_hash.lower()}


def validate_rgba(record, width, height, frames):
    np = numpy()
    path = record['path']
    if path.stat().st_size != width * height * frames * 4:
        raise ValueError('RGBA byte count mismatch: ' + str(path))
    if sha256(path) != record['sha256']:
        raise ValueError('SHA256 mismatch: ' + str(path))
    data = np.memmap(path, mode='r', dtype=np.uint8, shape=(frames, height, width, 4))
    for frame in data:
        if not np.all(frame[..., 3] == 255):
            raise ValueError('Expected opaque RGBA8: ' + str(path))
    del data


def luma8(rgb):
    """Full-range luma-like code value, not linear luminance or limited-range YUV.

    RGB is treated as sRGB code values. No transfer decoding is performed.
    Integer arithmetic specifies nearest rounding consistently for all paths.
    """
    np = numpy()
    r, g, b = (rgb[..., i].astype(np.uint32) for i in range(3))
    return ((2126 * r + 7152 * g + 722 * b + 5000) // 10000).astype(np.uint8)


def write_gray(source, destination, width, height, frames, warmup):
    np = numpy()
    data = np.memmap(source, mode='r', dtype=np.uint8, shape=(frames, height, width, 4))
    with Path(destination).open('wb') as stream:
        for index in range(warmup, frames):
            stream.write(luma8(data[index]).tobytes())
    del data


def parse_stats(path, fields, count):
    rows = []
    for line in Path(path).read_text(encoding='utf-8').splitlines():
        tokens = dict(re.findall(r'([A-Za-z0-9_]+):([^\s]+)', line))
        if 'n' not in tokens:
            continue
        row = {'n': int(tokens['n'])}
        for name in fields:
            value = float(tokens[name])
            if math.isnan(value):
                raise ValueError('NaN metric in ' + str(path))
            row[name] = value
        rows.append(row)
    if len(rows) != count or [r['n'] for r in rows] != list(range(1, count + 1)):
        raise ValueError('Metric frame coverage mismatch: ' + str(path))
    return rows


def ffmpeg_metrics(ffmpeg, reference, output, width, height, count, roi, directory):
    """Use actual FFmpeg psnr/ssim filters, with no color conversion."""
    x0, y0, x1, y1 = roi
    crop = f'crop={x1-x0}:{y1-y0}:{x0}:{y0},split=2'
    graph = (f'[0:v]{crop}[a][b];[1:v]{crop}[c][d];'
             '[a][c]psnr=stats_file=psnr.txt:stats_version=2[p];'
             '[b][d]ssim=stats_file=ssim.txt[s]')
    command = [str(ffmpeg), '-hide_banner', '-nostats', '-nostdin', '-y',
               '-threads', '1', '-filter_complex_threads', '1']
    for path in (output, reference):
        command += ['-f', 'rawvideo', '-pixel_format', 'gray', '-video_size', f'{width}x{height}',
                    '-framerate', '1', '-color_range', 'pc', '-i', str(path)]
    command += ['-filter_complex', graph, '-map', '[p]', '-map', '[s]', '-f', 'null', '-']
    result = subprocess.run(command, cwd=directory, capture_output=True, timeout=180,
                            creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
    Path(directory, 'ffmpeg.log').write_bytes(result.stdout + result.stderr)
    if result.returncode:
        raise RuntimeError('FFmpeg metrics failed: ' + result.stderr.decode('utf-8', errors='replace')[-3000:])
    psnr = parse_stats(Path(directory, 'psnr.txt'), ['mse_avg', 'psnr_avg'], count)
    ssim = parse_stats(Path(directory, 'ssim.txt'), ['All'], count)
    return psnr, ssim


def write_neutral_yuv(gray, destination, width, height, count):
    """Preserve full-range gray bytes exactly; add neutral U/V without conversion."""
    np = numpy()
    data = np.memmap(gray, mode='r', dtype=np.uint8, shape=(count, height, width))
    chroma = bytes([128]) * (width // 2 * (height // 2))
    with Path(destination).open('wb') as stream:
        for frame in data:
            stream.write(frame.tobytes())
            stream.write(chroma)
            stream.write(chroma)
    del data


def ffmpeg_vmaf_neg(ffmpeg, reference, output, width, height, count, directory):
    """Optional full-frame VMAF NEG diagnostic, without resize or range remapping."""
    directory = Path(directory)
    directory.mkdir(exist_ok=True)
    if width % 2 or height % 2:
        return {'status': 'UNAVAILABLE', 'reason': 'Neutral YUV420P requires even dimensions'}
    try:
        with tempfile.TemporaryDirectory(prefix='yuv-', dir=directory) as scratch:
            paths = [Path(scratch, 'output.yuv'), Path(scratch, 'reference.yuv')]
            write_neutral_yuv(output, paths[0], width, height, count)
            write_neutral_yuv(reference, paths[1], width, height, count)
            command = [str(ffmpeg), '-hide_banner', '-nostats', '-nostdin', '-y',
                       '-threads', '1', '-filter_complex_threads', '1']
            for path in paths:
                command += ['-f', 'rawvideo', '-pixel_format', 'yuv420p', '-video_size', f'{width}x{height}',
                            '-framerate', '1', '-color_range', 'pc', '-i', str(path)]
            command += ['-filter_complex',
                        '[0:v][1:v]libvmaf=model=version=vmaf_v0.6.1neg:log_fmt=json:log_path=vmaf-neg.json:n_threads=1[v]',
                        '-map', '[v]', '-f', 'null', '-']
            result = subprocess.run(command, cwd=directory, capture_output=True, timeout=300,
                                    creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
            text = result.stderr.decode('utf-8', errors='replace')
            Path(directory, 'ffmpeg.log').write_bytes(result.stdout + result.stderr)
            if result.returncode:
                return {'status': 'UNAVAILABLE', 'reason': text[-1500:]}
            metric_path = Path(directory, 'vmaf-neg.json')
            if not metric_path.is_file():
                return {'status': 'UNAVAILABLE', 'reason': 'FFmpeg returned without a VMAF log: ' + text[-1500:]}
            metrics = json.loads(metric_path.read_text(encoding='utf-8'))
            rows = metrics['frames']
            values = [float(r['metrics']['vmaf']) for r in rows]
            if len(rows) != count or [r['frameNum'] for r in rows] != list(range(count)) or not all(math.isfinite(v) for v in values):
                raise ValueError('VMAF frame coverage or finite-score check failed')
            return {'status': 'PASS', 'model': 'vmaf_v0.6.1neg', 'summary': summarize(values),
                    'frames': [{'scored_frame_index': r['frameNum'], 'vmaf_neg': value} for r, value in zip(rows, values)],
                    'input_definition': 'Same full-range gray8 luma, unchanged, plus U=V=128 YUV420P. No resize. Gray-only diagnostic; model viewing conditions/transfer assumptions are not validated for this content/display.'}
    except subprocess.TimeoutExpired:
        return {'status': 'UNAVAILABLE', 'reason': 'VMAF NEG CPU subprocess exceeded 300 seconds'}


def summarize(values):
    np = numpy()
    values = np.asarray(values, dtype=np.float64)
    return {'mean': float(np.mean(values)), 'median': float(np.median(values)),
            'p05': float(np.percentile(values, 5)), 'p95': float(np.percentile(values, 95)),
            'minimum': float(np.min(values)), 'maximum': float(np.max(values))}


def psnr_from_mse(mse):
    return 10 * math.log10(255 ** 2 / mse) if mse else None


def score_gray_region(reference, output, width, height, frames, warmup, roi, psnr, ssim):
    np = numpy()
    count = frames - warmup
    ref = np.memmap(reference, mode='r', dtype=np.uint8, shape=(count, height, width))
    out = np.memmap(output, mode='r', dtype=np.uint8, shape=(count, height, width))
    x0, y0, x1, y1 = roi
    rows, previous_error = [], None
    for i in range(count):
        target = ref[i, y0:y1, x0:x1].astype(np.int16)
        candidate = out[i, y0:y1, x0:x1].astype(np.int16)
        error = candidate - target
        exact_mse = float(np.mean(error.astype(np.float64) ** 2))
        # FFmpeg prints per-frame MSE to two decimal places.
        if abs(exact_mse - psnr[i]['mse_avg']) > .011:
            raise ValueError('FFmpeg/NumPy sample alignment or format mismatch')
        edge = (np.mean(np.abs(np.diff(error, axis=0))) + np.mean(np.abs(np.diff(error, axis=1)))) / 2
        temporal = None if previous_error is None else float(np.mean(np.abs(error - previous_error)))
        row = {'sequence_frame_index': i + warmup, 'mse_luma8_exact': exact_mse,
               'psnr_luma8_ffmpeg_db': psnr[i]['psnr_avg'] if math.isfinite(psnr[i]['psnr_avg']) else None,
               'ssim_luma8_ffmpeg': ssim[i]['All'], 'mae_luma8': float(np.mean(np.abs(error))),
               'edge_derivative_mae_luma8': float(edge), 'temporal_residual_derivative_mae_luma8': temporal}
        rows.append(row)
        previous_error = error
    del ref, out
    pooled_mse = sum(row['mse_luma8_exact'] for row in rows) / len(rows)
    summary = {'frames': count, 'temporal_pairs': count - 1, 'pooled_mse_luma8': pooled_mse,
               'pooled_psnr_luma8_db': psnr_from_mse(pooled_mse)}
    for field in ['ssim_luma8_ffmpeg', 'mae_luma8', 'edge_derivative_mae_luma8',
                  'temporal_residual_derivative_mae_luma8']:
        summary[field] = summarize([r[field] for r in rows if r[field] is not None])
    return {'roi': roi, 'summary': summary, 'frames': rows}


def score_raw_paths(ffmpeg, reference, output, width, height, frames, warmup, rois, directory, vmaf_neg=False):
    """Score already validated/aligned packed RGBA8 paths, bounded to one frame RAM.

    Call validate_rgba on all inputs before calling this lower-level function.
    directory receives reproducibility logs; gray scratch data is removed.
    """
    directory = Path(directory)
    directory.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='gray-', dir=directory) as scratch:
        ref_gray, out_gray = Path(scratch, 'reference.gray'), Path(scratch, 'output.gray')
        write_gray(reference, ref_gray, width, height, frames, warmup)
        write_gray(output, out_gray, width, height, frames, warmup)
        result = {}
        for name, roi in {'full': [0, 0, width, height], **rois}.items():
            region = directory / name
            region.mkdir(exist_ok=True)
            psnr, ssim = ffmpeg_metrics(ffmpeg, ref_gray, out_gray, width, height,
                                       frames - warmup, roi, region)
            result[name] = score_gray_region(ref_gray, out_gray, width, height, frames,
                                              warmup, roi, psnr, ssim)
        result['vmaf_neg_full'] = (ffmpeg_vmaf_neg(ffmpeg, ref_gray, out_gray, width, height,
                                                 frames - warmup, directory / 'vmaf-neg') if vmaf_neg
                                    else {'status': 'NOT_REQUESTED'})
    return result


def load_manifest(path):
    path = Path(path).resolve()
    manifest = json.loads(path.read_text(encoding='utf-8'))
    base, clips, seen, settings = path.parent, [], set(), None
    default_input = manifest.get('input_size', [1920, 1080])
    for clip in manifest['clips']:
        name = clip['name']
        if not re.fullmatch('[A-Za-z0-9_-]+', name) or name in seen:
            raise ValueError('Invalid or duplicate clip name: ' + name)
        seen.add(name)
        w, h = int(clip.get('width', clip.get('w', 0))), int(clip.get('height', clip.get('h', 0)))
        frames, warmup = int(clip['frames']), int(clip['warmup'])
        if w < 8 or h < 8 or not 0 <= warmup < frames - 1:
            raise ValueError('Invalid dimensions/frame range: ' + name)
        reference = file_record(clip['ref'], clip.get('ref_sha256'), base)
        source = file_record(clip['input'], clip.get('input_sha256'), base)
        iw, ih = clip.get('input_size', default_input)
        if isinstance(clip['input'], dict):
            iw, ih = clip['input'].get('width', iw), clip['input'].get('height', ih)
        outputs, names = [], set()
        for item in clip['outputs']:
            label = item['name']
            if not re.fullmatch('[A-Za-z0-9_-]+', label) or label in names:
                raise ValueError('Invalid or duplicate output: ' + label)
            names.add(label)
            if item.get('status', 'PASS') != 'PASS':
                raise ValueError('Cannot score failed output: ' + label)
            outputs.append({'name': label, **file_record(item, base=base)})
        if not outputs or 'q4-s1' not in names:
            raise ValueError('Every clip needs outputs and the q4-s1 baseline')
        if settings is None:
            settings = names
        if names != settings:
            raise ValueError('All clips must have identical candidate coverage')
        rois = clip.get('rois') or {f'grid_{y}_{x}': [x*w//3, y*h//3, (x+1)*w//3, (y+1)*h//3]
                                    for y in range(3) for x in range(3)}
        for label, bounds in rois.items():
            if label == 'full' or not re.fullmatch('[A-Za-z0-9_-]+', label) or len(bounds) != 4:
                raise ValueError('Invalid ROI: ' + label)
            x0, y0, x1, y1 = bounds
            if not all(isinstance(n, int) for n in bounds) or not (0 <= x0 < x1 <= w and 0 <= y0 < y1 <= h) or min(x1-x0, y1-y0) < 8:
                raise ValueError('ROI must be in bounds and at least 8x8: ' + label)
        clips.append({'name': name, 'w': w, 'h': h, 'frames': frames, 'warmup': warmup,
                      'ref': reference, 'input': source, 'input_size': [int(iw), int(ih)],
                      'outputs': outputs, 'rois': rois})
    if not clips:
        raise ValueError('No clips in manifest')
    expected = manifest.get('expected_outputs')
    if expected is not None and (len(expected) != len(set(expected)) or set(expected) != settings):
        raise ValueError('Candidate coverage differs from expected_outputs')
    expected_clips = manifest.get('expected_clips')
    if expected_clips is not None and (len(expected_clips) != len(set(expected_clips)) or set(expected_clips) != seen):
        raise ValueError('Clip coverage differs from expected_clips')
    return clips


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--manifest', required=True, type=Path)
    parser.add_argument('--ffmpeg', required=True, type=Path)
    parser.add_argument('--deps', type=Path, help='Optional directory containing the isolated NumPy dependency.')
    parser.add_argument('--report', type=Path, help='Default: motion-assessment.json beside manifest.')
    parser.add_argument('--vmaf-neg', action='store_true', help='Optional CPU full-frame VMAF v0.6.1 NEG; clearly reports unavailable builds/models.')
    args = parser.parse_args()
    if args.deps:
        sys.path.insert(0, str(args.deps.resolve()))
    ffmpeg = args.ffmpeg.resolve()
    if not ffmpeg.is_file():
        parser.error('--ffmpeg must name an existing executable')
    clips = load_manifest(args.manifest)
    # Validate every file before scoring or publishing any result.
    for clip in clips:
        validate_rgba(clip['ref'], clip['w'], clip['h'], clip['frames'])
        validate_rgba(clip['input'], *clip['input_size'], clip['frames'])
        for output in clip['outputs']:
            validate_rgba(output, clip['w'], clip['h'], clip['frames'])
    version = subprocess.run([str(ffmpeg), '-version'], capture_output=True, check=True, timeout=20,
                             creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0)).stdout.decode('utf-8', errors='replace').splitlines()[0]
    report_path = (args.report or args.manifest.parent / 'motion-assessment.json').resolve()
    logs = report_path.parent / (report_path.stem + '-logs')
    report = {'scope': 'Held-out aligned motion clips, not gameplay or universal quality evidence.',
              'manifest_sha256': sha256(args.manifest), 'ffmpeg': {'path': str(ffmpeg), 'sha256': sha256(ffmpeg), 'version': version},
              'luma_definition': 'Full-range gray8, floor((2126*R+7152*G+722*B+5000)/10000) from sRGB code values; no transfer decoding or TV-range conversion.',
              'metric_definition': 'Actual FFmpeg psnr/ssim filters on matching gray8 frames/ROIs. Pooled PSNR uses exact NumPy MSE, cross-checked against per-frame FFmpeg MSE. Not the previous box7 SSIM.',
              'temporal_definition': 'mean(abs((out[t]-ref[t])-(out[t-1]-ref[t-1]))) on gray8 code values; excludes warm-up boundary; unwarped temporal reconstruction error, not isolated flicker or perceptual proof.',
              'clips': []}
    for clip in clips:
        record = {'name': clip['name'], 'frames': clip['frames'], 'warmup': clip['warmup'],
                  'reference_sha256': clip['ref']['sha256'], 'input_sha256': clip['input']['sha256'], 'outputs': []}
        for output in clip['outputs']:
            scores = score_raw_paths(ffmpeg, clip['ref']['path'], output['path'], clip['w'], clip['h'],
                                     clip['frames'], clip['warmup'], clip['rois'], logs / clip['name'] / output['name'], args.vmaf_neg)
            record['outputs'].append({'name': output['name'], 'sha256': output['sha256'], 'regions': scores})
            print(json.dumps({'clip': clip['name'], 'output': output['name'], 'status': 'SCORED'}), flush=True)
        report['clips'].append(record)
    # Reject concurrent changes rather than silently mixing provenance and metrics.
    if report['manifest_sha256'] != sha256(args.manifest):
        raise ValueError('Manifest changed during assessment')
    for clip in clips:
        for item in [clip['ref'], clip['input'], *clip['outputs']]:
            if sha256(item['path']) != item['sha256']:
                raise ValueError('Input or output changed during assessment: ' + str(item['path']))
    report_path.write_text(json.dumps(report, indent=2, allow_nan=False), encoding='utf-8')
    print('PASS: ' + str(report_path), flush=True)


if __name__ == '__main__':
    main()
