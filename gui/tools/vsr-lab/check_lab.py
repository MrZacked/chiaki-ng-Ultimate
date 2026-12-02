# SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

from pathlib import Path
import argparse
import hashlib
import json
import sys

LAB = Path(__file__).resolve().parent
import numpy as np
from assess import blend, box, metrics
from generate_fixtures import resize_linear, to_code, to_linear

def main():
    global LAB
    parser = argparse.ArgumentParser(description='Check the actual fixture generation and assessment math.')
    parser.add_argument('--lab', type=Path, default=LAB)
    LAB = parser.parse_args().lab.resolve()
    manifest = json.loads((LAB / 'fixtures.json').read_text(encoding='utf-8'))
    assert len(manifest['cases']) == 9
    for case in manifest['cases']:
        for field, count in [('reference', 1280 * 720 * 4), ('input', 640 * 360 * 4)]:
            data = (LAB / case[field]).read_bytes()
            assert len(data) == count
            assert hashlib.sha256(data).hexdigest() == case[field + '_sha256']
            assert set(data[3::4]) == {255}
    codes = np.arange(256, dtype=np.uint8)
    assert np.array_equal(to_code(to_linear(codes)), codes)
    assert np.all(resize_linear(np.full((16, 16, 3), 128, np.uint8), (8, 8)) == 128)
    a = np.full((16, 16, 3), 32, np.uint8)
    b = np.full((16, 16, 3), 224, np.uint8)
    for method in ['code-value', 'linear', 'linear-disagreement-mask']:
        assert np.array_equal(blend(a, b, 0, method), a)
        assert np.array_equal(blend(a, b, 1, method), b)
        assert np.array_equal(blend(a, a, .5, method), a)
    assert np.all(blend(a, b, .5, 'code-value') == 128)
    assert np.all(blend(a, b, .5, 'linear') > 128), 'linear-light blend was code-value averaging'
    target = np.arange(16 * 16 * 3, dtype=np.uint8).reshape(16, 16, 3)
    identical = metrics(target, target)
    assert identical['psnr_rgb_db'] is None and abs(identical['ssim_luma_box7'] - 1) < 1e-12
    assert identical['edge_derivative_mae_luma'] == 0
    ten_error = metrics(np.full((16, 16, 3), 100, np.uint8), np.full((16, 16, 3), 110, np.uint8))
    assert abs(ten_error['mae_rgb_8bit'] - 10) < 1e-10
    assert abs(ten_error['psnr_rgb_db'] - 28.130803608679102) < 1e-10
    grid = np.arange(100, dtype=np.float64).reshape(10, 10)
    assert abs(box(grid)[5, 5] - np.mean(grid[2:9, 2:9])) < 1e-12
    print('PASS: 9 fixture contracts/hashes/opaque alpha; all 256 transfer round-trips; constant downsample; exact blend endpoints and identity; linear-light versus code-value distinction; known PSNR/MAE and box-window SSIM checks.')

if __name__ == '__main__':
    main()
