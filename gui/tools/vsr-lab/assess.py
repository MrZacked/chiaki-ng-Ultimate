# SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

from pathlib import Path
import argparse
import csv
import json
import hashlib
import math
import re
import sys

LAB = Path(__file__).resolve().parent
import numpy as np
from PIL import Image
from generate_fixtures import to_linear, to_code

def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()

def validate_fixtures(lab, manifest):
    cases = manifest['cases']
    identifiers = [case['id'] for case in cases]
    if not identifiers or len(set(identifiers)) != len(identifiers):
        raise ValueError('Fixture identifiers must be nonempty and unique')
    for case in cases:
        for name in ['input', 'reference']:
            if sha(lab / case[name]) != case[name + '_sha256']:
                raise ValueError('Current fixture ' + name + ' hash mismatch: ' + case['id'])

def validate_runs(lab, manifest, backend):
    """Validate the intended matrix and every file before costly image scoring."""
    destination = lab / ('results' if backend == 'ngx' else 'results-vfx')
    plan = json.loads((destination / 'run-plan.json').read_text(encoding='utf-8'))
    runs = json.loads((destination / 'runs.json').read_text(encoding='utf-8'))
    cases = {case['id']: case for case in manifest['cases']}
    identifiers = plan['case_ids']
    if (plan['schema_version'] != 1 or plan['backend'] != backend
            or plan['recorded'] not in ['before_execution', 'posthoc_from_completed_run_contract']
            or len(set(identifiers)) != len(identifiers) or set(identifiers) != set(cases)
            or plan['fixture_manifest_sha256'] != sha(lab / 'fixtures.json')
            or not re.fullmatch('[0-9a-f]{64}', plan['executable_sha256'])):
        raise ValueError('Invalid or mismatched run plan: ' + backend)
    if (type(plan['warmup_frames']) is not int or plan['warmup_frames'] < 0
            or type(plan['measured_frames']) is not int or plan['measured_frames'] < 1):
        raise ValueError('Invalid frame counts in run plan: ' + backend)
    pairs = [(p['quality'], p['strength']) for p in plan['requested_pairs']]
    if (not pairs or len(set(pairs)) != len(pairs)
            or any(q not in [4, 19] or not isinstance(s, (int, float)) or not math.isfinite(s)
                   or not 0 <= s <= 1 or (backend == 'ngx' and s != 1) for q, s in pairs)):
        raise ValueError('Invalid requested settings in run plan: ' + backend)
    expected = {(case, quality, strength) for case in identifiers for quality, strength in pairs}
    keys = [(r['case'], r['quality'], r['strength']) for r in runs]
    if set(keys) != expected or len(set(keys)) != len(keys):
        raise ValueError('Run matrix differs from independently recorded plan: ' + backend)
    for run in runs:
        case = cases[run['case']]
        if (run['backend'] != backend or run['status'] != 'PASS' or run['exit_code'] != 0
                or run['input_sha256'] != case['input_sha256']
                or run['executable_sha256'] != plan['executable_sha256']
                or not run['result_lines'] or not run['loaded_modules']
                or (backend == 'vfx' and run['parameter_readback_verified'] is not True)):
            raise ValueError('Missing successful run provenance: ' + run['case'])
        for name in ['warmup_frames', 'measured_frames']:
            # Earlier completed runs did not record these fields. Their independent
            # plan must explicitly label the posthoc reconstruction of that contract.
            if name in run and run[name] != plan[name]:
                raise ValueError('Run frame counts differ from plan: ' + run['case'])
            if name not in run and plan['recorded'] != 'posthoc_from_completed_run_contract':
                raise ValueError('Missing run frame counts: ' + run['case'])
        result_lines = [line for line in run['result_lines']
                        if line.startswith('GPU_RESULT ' if backend == 'ngx' else 'RESULT ')]
        if len(result_lines) != 1:
            raise ValueError('Missing unique native result: ' + run['case'])
        parameters = dict(item.split('=', 1) for item in result_lines[0].split()[1:] if '=' in item)
        if (int(parameters.get('quality', -1)) != run['quality']
                or int(parameters.get('samples', -1)) != plan['measured_frames']):
            raise ValueError('Native result differs from plan: ' + run['case'])
        if backend == 'vfx' and (int(parameters.get('effectiveStrengthStatus', -1)) != 0
                or int(parameters.get('effectiveQualityStatus', -1)) != 0
                or not math.isclose(float(parameters.get('effectiveStrength', 'nan')), run['strength'], abs_tol=1e-7)
                or int(parameters.get('effectiveQuality', -1)) != run['quality']):
            raise ValueError('Native parameter readback differs from request: ' + run['case'])
        if not any('nvngx_vsr.dll' in line.lower() for line in run['loaded_modules']):
            raise ValueError('Missing loaded VSR runtime provenance: ' + run['case'])
        output = lab / run['output']
        if output.stat().st_size != 1280 * 720 * 4 or sha(output) != run['output_sha256']:
            raise ValueError('Output hash or size mismatch: ' + output.name)
    return plan, runs

def read(path):
    data = np.frombuffer(Path(path).read_bytes(), np.uint8)
    assert data.size == 1280 * 720 * 4, (path, data.size)
    rgba = data.reshape(720, 1280, 4)
    assert np.all(rgba[..., 3] == 255), f'non-opaque output: {path}'
    return rgba[..., :3].copy()

def box(a, radius=3):
    width = 2 * radius + 1
    p = np.pad(a, radius, mode='reflect')
    integral = np.pad(p, ((1, 0), (1, 0))).cumsum(axis=0).cumsum(axis=1)
    return (integral[width:, width:] - integral[:-width, width:] - integral[width:, :-width] + integral[:-width, :-width]) / (width * width)

def luma(a):
    return np.asarray(a, dtype=np.float64) @ np.array([.2126, .7152, .0722]) / 255

def metrics(ref, candidate):
    x, y = np.asarray(ref, np.float64) / 255, np.asarray(candidate, np.float64) / 255
    mse = float(np.mean((x - y) ** 2))
    lx, ly = luma(ref), luma(candidate)
    ux, uy = box(lx), box(ly)
    vx, vy = np.maximum(0, box(lx * lx) - ux * ux), np.maximum(0, box(ly * ly) - uy * uy)
    vxy = box(lx * ly) - ux * uy
    ssim = ((2 * ux * uy + .01 ** 2) * (2 * vxy + .03 ** 2)) / ((ux * ux + uy * uy + .01 ** 2) * (vx + vy + .03 ** 2))
    edge = (np.mean(np.abs(np.diff(lx, axis=0) - np.diff(ly, axis=0))) + np.mean(np.abs(np.diff(lx, axis=1) - np.diff(ly, axis=1)))) / 2
    return {'psnr_rgb_db': 10 * math.log10(1 / mse) if mse else None, 'ssim_luma_box7': float(np.mean(ssim)), 'mae_rgb_8bit': float(np.mean(np.abs(x - y)) * 255), 'edge_derivative_mae_luma': float(edge)}

def blend(a, b, weight, method):
    if weight == 0:
        return a.copy()
    if weight == 1:
        return b.copy()
    if method == 'code-value':
        return np.floor(a.astype(np.float32) * (1 - weight) + b.astype(np.float32) * weight + .5).astype(np.uint8)
    alpha = weight
    if method == 'linear-disagreement-mask':
        # Uses only endpoint disagreement, never the high-resolution reference.
        # An unvalidated heuristic, not confidence in either model's correctness.
        disagreement = np.mean(np.abs(a.astype(np.float32) - b.astype(np.float32)), axis=2) / 255
        confidence = 1 / (1 + 10 * box(disagreement, 2))
        alpha = np.clip(weight + 2 * weight * (1 - weight) * (confidence - .5), 0, 1)[..., None]
    return to_code(to_linear(a) * (1 - alpha) + to_linear(b) * alpha)

def main():
    global LAB
    parser = argparse.ArgumentParser(description='Assess same-input NGX endpoints and offline blend sweeps against known HR references.')
    parser.add_argument('--lab', type=Path, default=LAB)
    LAB = parser.parse_args().lab.resolve()
    manifest = json.loads((LAB / 'fixtures.json').read_text(encoding='utf-8'))
    validate_fixtures(LAB, manifest)
    plan, runs = validate_runs(LAB, manifest, 'ngx')
    if not {(4, 1), (19, 1)}.issubset({(p['quality'], p['strength']) for p in plan['requested_pairs']}):
        raise ValueError('Blend assessment requires quality 4 and 19 endpoints in the run plan')
    rows, cases, missing = [], [], []
    for case in manifest['cases']:
        paths = [LAB / 'results' / f"{case['id']}-q{q}.rgba" for q in [4, 19]]
        if not all(p.exists() for p in paths):
            missing.append(case['id'])
            continue
        for quality, path in zip([4, 19], paths):
            matches = [r for r in runs if r['case'] == case['id'] and r['quality'] == quality]
            if len(matches) != 1 or matches[0]['status'] != 'PASS' or matches[0]['input_sha256'] != case['input_sha256']:
                raise ValueError('Missing successful run provenance for ' + path.name)
            if hashlib.sha256(path.read_bytes()).hexdigest() != matches[0]['output_sha256']:
                raise ValueError('Output hash mismatch: ' + path.name)
        ref, a, b = read(LAB / case['reference']), read(paths[0]), read(paths[1])
        baseline = read(LAB / 'fixtures' / case['scene'] / f"baseline-{case['variant']}-lanczos.rgba")
        endpoints = {'q4': metrics(ref, a), 'q19': metrics(ref, b), 'lanczos': metrics(ref, baseline)}
        all_case = {'case': case['id'], 'endpoints': endpoints, 'variants': []}
        for method in ['code-value', 'linear', 'linear-disagreement-mask']:
            for weight in [0, .25, .5, .75, 1]:
                image = blend(a, b, weight, method)
                score = metrics(ref, image)
                roi_scores = {name: metrics(ref[y0:y1, x0:x1], image[y0:y1, x0:x1]) for name, (x0, y0, x1, y1) in case['rois'].items()}
                variant = {'method': method, 'weight_q19': weight, 'metrics': score, 'rois': roi_scores, 'psnr_delta_vs_q4_db': score['psnr_rgb_db'] - endpoints['q4']['psnr_rgb_db'], 'ssim_delta_vs_q4': score['ssim_luma_box7'] - endpoints['q4']['ssim_luma_box7'], 'beats_both_endpoint_psnr': score['psnr_rgb_db'] > max(endpoints['q4']['psnr_rgb_db'], endpoints['q19']['psnr_rgb_db']), 'beats_both_endpoint_ssim': score['ssim_luma_box7'] > max(endpoints['q4']['ssim_luma_box7'], endpoints['q19']['ssim_luma_box7'])}
                all_case['variants'].append(variant)
                rows.append({'case': case['id'], 'method': method, 'weight_q19': weight, **score, 'psnr_delta_vs_q4_db': variant['psnr_delta_vs_q4_db'], 'ssim_delta_vs_q4': variant['ssim_delta_vs_q4']})
                if weight == .5:
                    Image.fromarray(image).save(LAB / 'results' / f"{case['id']}-{method}-w050.png")
        cases.append(all_case)
    summary = []
    for method in ['code-value', 'linear', 'linear-disagreement-mask']:
        for weight in [.25, .5, .75]:
            subset = [r for r in rows if r['method'] == method and r['weight_q19'] == weight]
            if subset:
                summary.append({'method': method, 'weight_q19': weight, 'cases': len(subset), 'psnr_regressions_vs_q4': sum(r['psnr_delta_vs_q4_db'] < 0 for r in subset), 'ssim_regressions_vs_q4': sum(r['ssim_delta_vs_q4'] < 0 for r in subset), 'worst_psnr_delta_vs_q4_db': min(r['psnr_delta_vs_q4_db'] for r in subset), 'worst_ssim_delta_vs_q4': min(r['ssim_delta_vs_q4'] for r in subset)})
    report = {'scope': 'Known procedural HR references and single intra-frame compressed variants. Metrics are matched-reference reconstruction measures, not universal perceived quality or gameplay evidence. No temporal test or combined GPU-cost test.', 'run_plan': plan, 'ssim_definition': 'Luma derived with BT709 coefficients in normalized sRGB code values; 7x7 uniform windows with reflect padding, C1=.01^2,C2=.03^2. Not libvmaf/standard Gaussian SSIM.', 'mask_definition': 'alpha=w+2*w*(1-w)*(1/(1+10*box5(mean(abs(q4-q19))/255))-.5); clip0..1. Uses only outputs; unvalidated heuristic. Endpoints exact.', 'missing': missing, 'cases': cases, 'summary': summary}
    (LAB / 'assessment.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
    if rows:
        with (LAB / 'assessment.csv').open('w', newline='', encoding='utf-8') as stream:
            writer = csv.DictWriter(stream, fieldnames=rows[0].keys())
            writer.writeheader()
            writer.writerows(rows)
    print(json.dumps({'cases_assessed': len(cases), 'variants_assessed': len(rows), 'missing': missing, 'summary': summary}, indent=2))
    if missing:
        raise ValueError('The assessment requires both endpoints for all nine cases')

if __name__ == '__main__':
    main()
