# SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

# SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

"""Small CPU-only checks for score_motion.py; creates no application state."""
from pathlib import Path
import argparse
import copy
import importlib.util
import json
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ffmpeg', required=True, type=Path)
    parser.add_argument('--scorer', type=Path, default=Path(__file__).with_name('score_motion.py'))
    parser.add_argument('--deps', type=Path, help='Optional isolated NumPy package directory.')
    parser.add_argument('--vmaf-neg', action='store_true')
    parser.add_argument('--report', type=Path)
    args = parser.parse_args()
    if args.deps:
        sys.path.insert(0, str(args.deps.resolve()))
    spec = importlib.util.spec_from_file_location('motion_scorer', args.scorer.resolve())
    scorer = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(scorer)
    np = scorer.numpy()
    checks = []

    def check(condition, label):
        if not condition:
            raise AssertionError(label)
        checks.append(label)

    def reject(function, label):
        try:
            function()
        except ValueError:
            checks.append(label)
        else:
            raise AssertionError(label)

    with tempfile.TemporaryDirectory(prefix='vsr-motion-check-') as temporary:
        root = Path(temporary)
        reference = np.zeros((5, 64, 64, 4), np.uint8)
        for i in range(5):
            reference[i, :, :, :3] = 20 + 10 * i
        reference[..., 3] = 255
        candidate = reference.copy()
        for i, error in enumerate([99, 10, 10, 20, 10]):
            candidate[i, :, :, :3] += error
        reference.tofile(root / 'reference.rgba')
        candidate.tofile(root / 'candidate.rgba')
        ref = {'path': str(root / 'reference.rgba'), 'sha256': scorer.sha256(root / 'reference.rgba')}
        output = {'path': str(root / 'candidate.rgba'), 'sha256': scorer.sha256(root / 'candidate.rgba')}
        scorer.validate_rgba({**ref, 'path': Path(ref['path'])}, 64, 64, 5)
        check(True, 'valid packed RGBA8 contract')
        reject(lambda: scorer.validate_rgba({'path': Path(ref['path']), 'sha256': '0' * 64}, 64, 64, 5),
               'reject changed reference/input/output hash')
        reject(lambda: scorer.validate_rgba({**ref, 'path': Path(ref['path'])}, 64, 64, 4),
               'reject wrong raw byte count')
        transparent = reference.copy()
        transparent[0, 0, 0, 3] = 0
        transparent.tofile(root / 'transparent.rgba')
        reject(lambda: scorer.validate_rgba({'path': root / 'transparent.rgba',
                                             'sha256': scorer.sha256(root / 'transparent.rgba')}, 64, 64, 5),
               'reject nonopaque alpha')

        offset = scorer.score_raw_paths(args.ffmpeg.resolve(), Path(ref['path']), Path(output['path']),
                                        64, 64, 5, 1, {'tile': [0, 0, 32, 32]}, root / 'offset', args.vmaf_neg)
        rows, summary = offset['full']['frames'], offset['full']['summary']
        check([r['sequence_frame_index'] for r in rows] == [1, 2, 3, 4], 'exclude warmup frame indices')
        check([r['mse_luma8_exact'] for r in rows] == [100, 100, 400, 100], 'known exact per-frame MSE')
        check(summary['pooled_mse_luma8'] == 175, 'pool MSE before PSNR')
        check(abs(summary['pooled_psnr_luma8_db'] - scorer.psnr_from_mse(175)) < 1e-12, 'known pooled PSNR')
        check([r['temporal_residual_derivative_mae_luma8'] for r in rows] == [None, 0, 10, 10],
              'reference motion cancels; exclude temporal warmup boundary')
        check(summary['temporal_pairs'] == 3, 'correct temporal pair count')
        check(all(r['edge_derivative_mae_luma8'] == 0 for r in rows), 'constant spatial bias has no derivative error')
        check(offset['tile']['summary']['pooled_mse_luma8'] == 175, 'ROI crop uses aligned samples')
        identity = scorer.score_raw_paths(args.ffmpeg.resolve(), Path(ref['path']), Path(ref['path']),
                                          64, 64, 5, 1, {}, root / 'identity')
        check(identity['full']['summary']['pooled_psnr_luma8_db'] is None, 'infinite identity PSNR represented as null')
        check(all(r['ssim_luma8_ffmpeg'] == 1 for r in identity['full']['frames']), 'actual FFmpeg identity SSIM')
        check(all(r['mae_luma8'] == 0 for r in identity['full']['frames']), 'identity absolute error')
        check(scorer.luma8(np.array([[[255, 255, 255], [0, 0, 0], [255, 0, 0], [0, 255, 0], [0, 0, 255]]], np.uint8)).tolist()
              == [[255, 0, 54, 182, 18]], 'specified full-range luma weights and rounding')
        json.dumps(identity, allow_nan=False)
        check(True, 'identity report contains no NaN/infinity')

        clip = {'name': 'first', 'w': 64, 'h': 64, 'frames': 5, 'warmup': 1, 'ref': ref, 'input': ref,
                'outputs': [{'name': 'q4-s1', **ref}, {'name': 'q4-s0p75', **output}],
                'rois': {'tile': [0, 0, 32, 32]}}
        second = copy.deepcopy(clip)
        second['name'] = 'second'
        manifest = {'input_size': [64, 64], 'clips': [clip, second],
                    'expected_outputs': ['q4-s1', 'q4-s0p75'], 'expected_clips': ['first', 'second']}
        path = root / 'manifest.json'

        def load(value):
            path.write_text(json.dumps(value), encoding='utf-8')
            return scorer.load_manifest(path)

        check(len(load(manifest)) == 2, 'complete independently declared clip/setting matrix accepted')
        altered = copy.deepcopy(manifest)
        for c in altered['clips']:
            c['outputs'] = c['outputs'][:1]
        reject(lambda: load(altered), 'reject wholly absent setting')
        altered = copy.deepcopy(manifest)
        altered['clips'].pop()
        reject(lambda: load(altered), 'reject wholly absent clip')
        altered = copy.deepcopy(manifest)
        altered['clips'][0]['outputs'].append(altered['clips'][0]['outputs'][0])
        reject(lambda: load(altered), 'reject duplicate output')
        altered = copy.deepcopy(manifest)
        altered['clips'][0]['outputs'][0]['status'] = 'FAIL'
        reject(lambda: load(altered), 'reject failed probe status')
        altered = copy.deepcopy(manifest)
        altered['clips'][0]['rois']['tile'] = [0, 0, 99999, 1]
        reject(lambda: load(altered), 'reject out-of-bounds/tiny ROI')
        if args.vmaf_neg:
            vmaf = offset['vmaf_neg_full']
            check(vmaf['status'] == 'PASS' and len(vmaf['frames']) == 4
                  or vmaf['status'] == 'UNAVAILABLE' and bool(vmaf['reason']),
                  'optional VMAF has complete frames or explicit unsupported status')
    report = {'status': 'PASS', 'assertions': len(checks), 'checks': checks}
    if args.report:
        args.report.write_text(json.dumps(report, indent=2), encoding='utf-8')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
