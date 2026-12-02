# SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

"""Compare VFX strengths against quality 4 / strength 1 using known references."""
from pathlib import Path
import argparse
import hashlib
import json

from assess import metrics, read, validate_fixtures, validate_runs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--lab', required=True, type=Path)
    args = parser.parse_args()
    lab = args.lab.resolve()
    manifest = json.loads((lab / 'fixtures.json').read_text(encoding='utf-8'))
    validate_fixtures(lab, manifest)
    plan, runs = validate_runs(lab, manifest, 'vfx')
    cases = {case['id']: case for case in manifest['cases']}
    pairs = {(r['quality'], r['strength']) for r in runs}
    keys = {(r['case'], r['quality'], r['strength']) for r in runs}
    expected = {(case, quality, strength) for case in cases for quality, strength in pairs}
    if (4, 1) not in pairs or keys != expected or len(keys) != len(runs):
        raise ValueError('Every requested setting and the quality 4 / strength 1 baseline must cover all fixtures exactly once')
    ngx_plan, ngx_runs = validate_runs(lab, manifest, 'ngx')
    ngx_endpoints = {(r['case'], r['quality']): r for r in ngx_runs}
    if any((r['case'], r['quality']) not in ngx_endpoints for r in runs if r['strength'] == 1):
        raise ValueError('Missing validated NGX comparison endpoint')
    for run in runs:
        if run['input_sha256'] != cases[run['case']]['input_sha256'] or hashlib.sha256((lab / run['output']).read_bytes()).hexdigest() != run['output_sha256']:
            raise ValueError('Run input/output hash mismatch: ' + run['case'])
    endpoints, rows = [], []
    for case in manifest['cases']:
        ref = read(lab / case['reference'])
        baseline_run = next(r for r in runs if r['case'] == case['id'] and r['quality'] == 4 and r['strength'] == 1)
        baseline = read(lab / baseline_run['output'])
        base_score = metrics(ref, baseline)
        for run in [r for r in runs if r['case'] == case['id']]:
            candidate = read(lab / run['output'])
            score = metrics(ref, candidate)
            regions = []
            for name, (x0, y0, x1, y1) in case['rois'].items():
                target = ref[y0:y1, x0:x1]
                a = metrics(target, baseline[y0:y1, x0:x1])
                b = metrics(target, candidate[y0:y1, x0:x1])
                regions.append({'region': name, 'psnr_delta_db': b['psnr_rgb_db'] - a['psnr_rgb_db'],
                                'ssim_delta': b['ssim_luma_box7'] - a['ssim_luma_box7'],
                                'edge_error_delta': b['edge_derivative_mae_luma'] - a['edge_derivative_mae_luma']})
            rows.append({'case': case['id'], 'quality': run['quality'], 'strength': run['strength'], 'metrics': score,
                         'psnr_delta_db': score['psnr_rgb_db'] - base_score['psnr_rgb_db'],
                         'ssim_delta': score['ssim_luma_box7'] - base_score['ssim_luma_box7'], 'regions': regions})
            if run['strength'] == 1:
                ngx = lab / ngx_endpoints[(case['id'], run['quality'])]['output']
                endpoints.append({'case': case['id'], 'quality': run['quality'],
                                  'identical_to_ngx': (lab / run['output']).read_bytes() == ngx.read_bytes()})
    summary = []
    for quality, strength in sorted({(r['quality'], r['strength']) for r in rows}):
        group = [r for r in rows if r['quality'] == quality and r['strength'] == strength]
        regions = [roi for r in group for roi in r['regions']]
        summary.append({'quality': quality, 'strength': strength, 'cases': len(group),
                        'whole_psnr_regressions': sum(r['psnr_delta_db'] < -1e-10 for r in group),
                        'whole_ssim_regressions': sum(r['ssim_delta'] < -1e-10 for r in group),
                        'mean_psnr_delta_db': sum(r['psnr_delta_db'] for r in group) / len(group),
                        'worst_psnr_delta_db': min(r['psnr_delta_db'] for r in group),
                        'roi_psnr_regressions': sum(r['psnr_delta_db'] < -1e-10 for r in regions),
                        'roi_ssim_regressions': sum(r['ssim_delta'] < -1e-10 for r in regions),
                        'roi_edge_regressions': sum(r['edge_error_delta'] > 1e-10 for r in regions),
                        'worst_roi_psnr_delta_db': min(r['psnr_delta_db'] for r in regions)})
    report = {'scope': 'Fixed procedural stills and intra-frame encodes; settings selected on the same dataset. '
                       'No held-out, temporal, gameplay or combined latency verification.',
              'baseline': 'VFX quality 4 / strength 1', 'run_plan': plan, 'ngx_comparison_run_plan': ngx_plan,
              'summary': summary, 'endpoint_checks': endpoints, 'cases': rows}
    (lab / 'strength-assessment.json').write_text(json.dumps(report, indent=2), encoding='utf-8')
    print(json.dumps({'summary': summary, 'endpoint_matches': sum(r['identical_to_ngx'] for r in endpoints),
                      'endpoints': len(endpoints)}, indent=2))


if __name__ == '__main__':
    main()
