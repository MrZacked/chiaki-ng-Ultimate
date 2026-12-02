# SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

"""Exercise actual assessment guards with temporary mock records; no GPU calls."""
from pathlib import Path
import argparse
import copy
import hashlib
import json
import subprocess
import sys
import tempfile
from unittest.mock import patch

import assess
import assess_strength
import run_probes


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write_json(path, value):
    path.write_text(json.dumps(value), encoding='utf-8')


def make_lab(lab):
    (lab / 'results').mkdir()
    (lab / 'results-vfx').mkdir()
    raw = bytes([12, 34, 56, 255]) * (1280 * 720)
    (lab / 'input.rgba').write_bytes(bytes([12, 34, 56, 255]) * (640 * 360))
    (lab / 'reference.rgba').write_bytes(raw)
    for directory in ['results', 'results-vfx']:
        (lab / directory / 'shared.rgba').write_bytes(raw)
    manifest = {'input_size': [640, 360], 'reference_size': [1280, 720], 'cases': [
        {'id': f'case-{n}', 'scene': 'mock', 'variant': 'clean', 'input': 'input.rgba',
         'input_sha256': sha(lab / 'input.rgba'), 'reference': 'reference.rgba',
         'reference_sha256': sha(lab / 'reference.rgba'), 'rois': {'mock': [0, 0, 8, 8]}}
        for n in range(9)]}
    write_json(lab / 'fixtures.json', manifest)
    original = {}
    for backend in ['ngx', 'vfx']:
        pairs = [(q, s) for q in [4, 19]
                 for s in ([1] if backend == 'ngx' else [0, .25, .5, .75, 1])]
        plan = {'schema_version': 1, 'backend': backend, 'recorded': 'before_execution',
                'case_ids': [c['id'] for c in manifest['cases']],
                'requested_pairs': [{'quality': q, 'strength': s} for q, s in pairs],
                'executable_sha256': 'a' * 64, 'fixture_manifest_sha256': sha(lab / 'fixtures.json'),
                'warmup_frames': 10 if backend == 'ngx' else 3, 'measured_frames': 10}
        destination = 'results' if backend == 'ngx' else 'results-vfx'
        runs = []
        for case in manifest['cases']:
            for quality, strength in pairs:
                result = (f'GPU_RESULT quality={quality} samples=10' if backend == 'ngx' else
                          f'RESULT quality={quality} strength={strength} effectiveStrengthStatus=0 '
                          f'effectiveStrength={strength} effectiveQualityStatus=0 '
                          f'effectiveQuality={quality} samples=10')
                runs.append({'case': case['id'], 'backend': backend, 'quality': quality,
                             'strength': strength, 'status': 'PASS', 'exit_code': 0,
                             'input_sha256': case['input_sha256'],
                             'parameter_readback_verified': True if backend == 'vfx' else None,
                             'output': destination + '/shared.rgba',
                             'output_sha256': sha(lab / destination / 'shared.rgba'),
                             'executable_sha256': plan['executable_sha256'],
                             'warmup_frames': plan['warmup_frames'], 'measured_frames': 10,
                             'result_lines': [result],
                             'loaded_modules': ['loaded module: MOCK/nvngx_vsr.dll '
                                                'version=1.8.3.0 sha256=' + 'b' * 64]})
        original[backend] = plan, runs
        write_json(lab / destination / 'run-plan.json', plan)
        write_json(lab / destination / 'runs.json', runs)
    return manifest, original


class ScoringReached(Exception):
    pass


def check_main(module, lab, error, should_score):
    calls = []

    def scoring(*args, **kwargs):
        calls.append(True)
        raise ScoringReached()

    with patch.object(module, 'metrics', scoring), patch.object(sys, 'argv', [module.__name__, '--lab', str(lab)]):
        try:
            module.main()
        except error:
            pass
        else:
            raise AssertionError('Expected rejection did not occur')
    assert bool(calls) == should_score, 'Validation must finish before image scoring'


def checks(lab):
    manifest, original = make_lab(lab)
    assess.validate_fixtures(lab, manifest)
    for backend in ['ngx', 'vfx']:
        assess.validate_runs(lab, manifest, backend)
    print('PASS intact nine-case plans and all108 mock records')

    plan, runs = original['vfx']
    subset = {(4, 1), (19, .75)}
    subset_plan = copy.deepcopy(plan)
    subset_plan['requested_pairs'] = [{'quality': q, 'strength': s} for q, s in sorted(subset)]
    write_json(lab / 'results-vfx/run-plan.json', subset_plan)
    write_json(lab / 'results-vfx/runs.json', [r for r in runs if (r['quality'], r['strength']) in subset])
    check_main(assess_strength, lab, ScoringReached, True)
    print('PASS intentional two-setting subset reaches scoring')
    write_json(lab / 'results-vfx/run-plan.json', plan)
    write_json(lab / 'results-vfx/runs.json', [r for r in runs if not (r['quality'] == 4 and r['strength'] == .5)])
    check_main(assess_strength, lab, ValueError, False)
    print('PASS deleting all nine records for one strength rejects before scoring')
    write_json(lab / 'results-vfx/runs.json', runs)

    for filename, description in [('reference.rgba', 'changed HR reference'),
                                  ('input.rgba', 'changed LR input'),
                                  ('results-vfx/shared.rgba', 'changed VFX output'),
                                  ('results/shared.rgba', 'changed NGX output')]:
        path = lab / filename
        original_bytes = path.read_bytes()
        path.write_bytes(bytes([original_bytes[0] ^ 1]) + original_bytes[1:])
        check_main(assess_strength, lab, ValueError, False)
        print('PASS ' + description + ' rejects strength assessment before scoring')
        if filename in ['reference.rgba', 'input.rgba', 'results/shared.rgba']:
            check_main(assess, lab, ValueError, False)
            print('PASS ' + description + ' rejects blend assessment before scoring')
        path.write_bytes(original_bytes)

    _, ngx_runs = original['ngx']
    for field, value, description in [('status', 'FAIL', 'failed NGX endpoint'),
                                      ('loaded_modules', [], 'missing NGX runtime provenance'),
                                      ('executable_sha256', 'c' * 64, 'changed NGX executable provenance')]:
        tampered = copy.deepcopy(ngx_runs)
        tampered[0][field] = value
        write_json(lab / 'results/runs.json', tampered)
        check_main(assess_strength, lab, ValueError, False)
        print('PASS ' + description + ' rejects before scoring')
    write_json(lab / 'results/runs.json', ngx_runs)
    check_main(assess_strength, lab, ScoringReached, True)
    print('PASS restored valid data reaches scoring')

    old_runs = copy.deepcopy(runs)
    for run in old_runs:
        del run['warmup_frames']
        del run['measured_frames']
    write_json(lab / 'results-vfx/runs.json', old_runs)
    check_main(assess_strength, lab, ValueError, False)
    print('PASS missing per-run frame counts reject a before-execution plan')
    old_plan = copy.deepcopy(plan)
    old_plan['recorded'] = 'posthoc_from_completed_run_contract'
    write_json(lab / 'results-vfx/run-plan.json', old_plan)
    check_main(assess_strength, lab, ScoringReached, True)
    print('PASS explicitly labelled posthoc contract preserves earlier completed runs')
    write_json(lab / 'results-vfx/run-plan.json', plan)
    write_json(lab / 'results-vfx/runs.json', runs)

    # Ensure planned intent survives a failure before the first native result.
    executable = lab / 'mock-probe.exe'
    executable.write_bytes(b'mock; never executed')

    def failed_probe(*args, **kwargs):
        saved = json.loads((lab / 'results-vfx/run-plan.json').read_text(encoding='utf-8'))
        assert saved['recorded'] == 'before_execution'
        assert saved['requested_pairs'] == [{'quality': 4, 'strength': .5}, {'quality': 4, 'strength': 1}]
        assert saved['case_ids'] == [c['id'] for c in manifest['cases']]
        assert saved['executable_sha256'] == sha(executable)
        assert json.loads((lab / 'results-vfx/runs.json').read_text(encoding='utf-8')) == []
        return subprocess.CompletedProcess([], 1, b'MOCK FAILURE\n', b'')

    command = ['run_probes', '--lab', str(lab), '--exe', str(executable), '--backend', 'vfx',
               '--runtime', str(lab), '--qualities', '4', '--strengths', '.5', '1']
    with patch.object(sys, 'argv', command), patch.object(run_probes.subprocess, 'run', failed_probe), \
            patch.object(run_probes.subprocess, 'CREATE_NO_WINDOW', 0, create=True):
        try:
            run_probes.main()
        except RuntimeError:
            pass
        else:
            raise AssertionError('Mock failed native process must stop the runner')
    print('PASS run plan records requested intent before the first native process')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--work-dir', required=True, type=Path, help='Scratch parent for temporary mock files.')
    work = parser.parse_args().work_dir.resolve()
    work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='vsr-guard-check-', dir=work) as directory:
        lab = Path(directory).resolve()
        assert lab.is_relative_to(work)
        checks(lab)
    print('PASS provenance checks; no native probe or GPU work executed')


if __name__ == '__main__':
    main()
