# SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

"""Run fresh, bounded native probes on the generated fixtures; no console session."""
from pathlib import Path
import argparse
import hashlib
import json
import math
import re
import subprocess


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--lab', required=True, type=Path)
    parser.add_argument('--exe', required=True, type=Path)
    parser.add_argument('--backend', required=True, choices=['ngx', 'vfx'])
    parser.add_argument('--runtime', type=Path, help='Required VFX runtime directory.')
    parser.add_argument('--qualities', nargs='+', type=int, default=[4, 19])
    parser.add_argument('--strengths', nargs='+', type=float, default=[0, .25, .5, .75, 1])
    args = parser.parse_args()
    lab, executable = args.lab.resolve(), args.exe.resolve()
    if not executable.is_file() or any(q not in [4, 19] for q in args.qualities):
        parser.error('An existing probe and qualities 4/19 are required')
    if any(not 0 <= s <= 1 for s in args.strengths):
        parser.error('Strength must be in [0, 1]')
    if len(set(args.qualities)) != len(args.qualities) or len(set(args.strengths)) != len(args.strengths):
        parser.error('Requested qualities and strengths must be unique')
    if args.backend == 'vfx' and (not args.runtime or not args.runtime.is_dir()):
        parser.error('--runtime must point to the VFX runtime directory')
    manifest = json.loads((lab / 'fixtures.json').read_text(encoding='utf-8'))
    if manifest['input_size'] != [640, 360] or manifest['reference_size'] != [1280, 720]:
        parser.error('The assessment expects the fixed 640x360 to 1280x720 fixture contract')
    destination = lab / ('results' if args.backend == 'ngx' else 'results-vfx')
    destination.mkdir(exist_ok=True)
    case_ids = [case['id'] for case in manifest['cases']]
    if not case_ids or len(set(case_ids)) != len(case_ids):
        parser.error('Fixture identifiers must be nonempty and unique')
    for case in manifest['cases']:
        if not re.fullmatch('[a-z0-9-]+', case['id']):
            parser.error('Invalid fixture identifier')
        for name in ['input', 'reference']:
            if sha((lab / case[name]).resolve()) != case[name + '_sha256']:
                raise ValueError('Fixture ' + name + ' hash mismatch: ' + case['id'])
    executable_sha256 = sha(executable)
    plan = {'schema_version': 1, 'backend': args.backend, 'recorded': 'before_execution',
            'case_ids': case_ids,
            'requested_pairs': [{'quality': q, 'strength': s} for q in args.qualities
                                for s in ([1] if args.backend == 'ngx' else args.strengths)],
            'executable_sha256': executable_sha256,
            'fixture_manifest_sha256': sha(lab / 'fixtures.json'),
            'warmup_frames': 10 if args.backend == 'ngx' else 3, 'measured_frames': 10}
    (destination / 'run-plan.json').write_text(json.dumps(plan, indent=2), encoding='utf-8')
    records = []
    (destination / 'runs.json').write_text('[]\n', encoding='utf-8')
    for case in manifest['cases']:
        if not re.fullmatch('[a-z0-9-]+', case['id']):
            parser.error('Invalid fixture identifier')
        source = (lab / case['input']).resolve()
        if sha(source) != case['input_sha256']:
            raise ValueError('Fixture hash mismatch: ' + case['id'])
        for quality in args.qualities:
            for strength in ([1] if args.backend == 'ngx' else args.strengths):
                suffix = '' if args.backend == 'ngx' else '-s' + f'{strength:g}'.replace('.', 'p')
                output = destination / (case['id'] + f'-q{quality}' + suffix + '.rgba')
                command = [str(executable), '--input', str(source), '--width', '640', '--height', '360',
                           '--out-width', '1280', '--out-height', '720', '--quality', str(quality), '--output', str(output)]
                if args.backend == 'vfx':
                    command += ['--strength', str(strength), '--runtime', str(args.runtime.resolve()), '--warmup', '3', '--frames', '10']
                try:
                    result = subprocess.run(command, cwd=executable.parent, capture_output=True, timeout=60,
                                            creationflags=subprocess.CREATE_NO_WINDOW)
                    code, log = result.returncode, result.stdout + result.stderr
                except subprocess.TimeoutExpired as error:
                    code, log = 124, (error.stdout or b'') + b'\nWRAPPER TIMEOUT\n'
                Path(str(output) + '.log').write_bytes(log)
                text = log.decode('utf-8', errors='replace')
                parameters_valid = True
                if args.backend == 'vfx':
                    reported = re.search(r'effectiveStrengthStatus=0 effectiveStrength=([\d.]+) '
                                         r'effectiveQualityStatus=0 effectiveQuality=(\d+)', text)
                    parameters_valid = bool(reported) and math.isclose(float(reported[1]), strength, abs_tol=1e-7) and int(reported[2]) == quality
                valid = code == 0 and parameters_valid and output.is_file() and output.stat().st_size == 1280 * 720 * 4
                record = {'case': case['id'], 'backend': args.backend, 'quality': quality, 'strength': strength,
                          'status': 'PASS' if valid else 'FAIL', 'exit_code': code, 'input_sha256': sha(source),
                          'parameter_readback_verified': parameters_valid if args.backend == 'vfx' else None,
                          'output': str(output.relative_to(lab)), 'output_sha256': sha(output) if valid else None,
                          'executable_sha256': executable_sha256,
                          'warmup_frames': 10 if args.backend == 'ngx' else 3, 'measured_frames': 10,
                          'result_lines': [line for line in text.splitlines()
                                           if line.startswith(('RESULT ', 'GPU_RESULT ', 'DEVICE '))],
                          'loaded_modules': [line for line in text.splitlines() if line.startswith(('LOADED ', 'loaded module: '))]}
                records.append(record)
                (destination / 'runs.json').write_text(json.dumps(records, indent=2), encoding='utf-8')
                print(json.dumps(record), flush=True)
                if not valid:
                    raise RuntimeError('Probe failed: ' + str(output))


if __name__ == '__main__':
    main()
