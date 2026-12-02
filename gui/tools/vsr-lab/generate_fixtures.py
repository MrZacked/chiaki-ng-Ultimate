# SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

from pathlib import Path
import argparse
import hashlib
import json
import subprocess
import sys

LAB = Path(__file__).resolve().parent
import numpy as np
from PIL import Image, ImageDraw, ImageFont
import PIL

FFMPEG = None
FONT = None
W, H = 1280, 720

def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()

def to_linear(rgb):
    x = np.asarray(rgb, dtype=np.float32) / 255
    return np.where(x <= .04045, x / 12.92, ((x + .055) / 1.055) ** 2.4)

def to_code(x):
    x = np.clip(x, 0, 1)
    y = np.where(x <= .0031308, x * 12.92, 1.055 * x ** (1 / 2.4) - .055)
    return np.floor(np.clip(y, 0, 1) * 255 + .5).astype(np.uint8)

def resize_linear(rgb, size):
    linear = to_linear(rgb)
    channels = [np.asarray(Image.fromarray(linear[..., c]).resize(size, Image.Resampling.LANCZOS)) for c in range(3)]
    return to_code(np.stack(channels, axis=2))

def save_rgb(rgb, base):
    Image.fromarray(rgb).save(base.with_suffix('.png'))
    alpha = np.full((*rgb.shape[:2], 1), 255, dtype=np.uint8)
    base.with_suffix('.rgba').write_bytes(np.concatenate([rgb, alpha], axis=2).tobytes())

def text_ui():
    im = Image.new('RGB', (W, H), '#172032')
    d = ImageDraw.Draw(im)
    d.rectangle((20, 20, 1260, 700), fill='#273348', outline='#91b6d7', width=1)
    d.rectangle((40, 42, 1240, 120), fill='#0b101a')
    d.text((56, 56), 'KNOWN REFERENCE / UI + distant text', font=ImageFont.truetype(str(FONT), 32), fill='white')
    for n, size in enumerate([10, 12, 14, 18, 24, 32]):
        y = 150 + n * 71
        d.text((55, y), f'{size}px  B8 0O 1Il  rn m  +0123456789  NORTH 183m', font=ImageFont.truetype(str(FONT), size), fill='#edf5ff')
        d.text((700, y), 'LOW CONTRAST  HUD  00:42', font=ImageFont.truetype(str(FONT), size), fill='#a0acb5')
        d.line((40, y + 46, 1240, y + 46), fill='#3c4c62', width=1)
    for width in [1, 2, 3, 4]:
        x = 60 + width * 180
        d.line((x, 620, x + 140, 665), fill='#ecf9ff', width=width)
        d.rectangle((x + 15, 670, x + 150, 682), outline='#ffaa55', width=width)
    return np.asarray(im), {'small_text': [40, 145, 660, 350], 'low_contrast_text': [690, 145, 1235, 565], 'thin_lines': [40, 610, 1000, 690]}

def fine_detail():
    rng = np.random.default_rng(20261202)
    yy, xx = np.mgrid[:H, :W]
    base = np.stack([35 + yy * .028, 63 + yy * .047, 78 - yy * .045], axis=2)
    im = Image.fromarray(np.clip(base, 0, 255).astype(np.uint8))
    d = ImageDraw.Draw(im)
    for _ in range(2300):
        x, y = int(rng.integers(0, W)), int(rng.integers(80, 640))
        r = int(rng.integers(1, 5))
        color = (int(rng.integers(32, 110)), int(rng.integers(60, 160)), int(rng.integers(12, 70)))
        d.line((x, y + 9, x + r, y - r), fill=(30, 62, 25), width=1)
        d.ellipse((x - r, y - r, x + r, y + r), fill=color)
    for n, period in enumerate([2, 3, 4, 5, 7, 9]):
        x0 = 35 + n * 205
        d.rectangle((x0, 560, x0 + 175, 685), fill='#55595e')
        for x in range(x0, x0 + 176, period * 2):
            d.line((x, 565, x + 40, 678), fill='#b0b8bc', width=period)
    d.text((35, 22), 'PROCEDURAL foliage-like marks / frequency detail', font=ImageFont.truetype(str(FONT), 26), fill='white')
    return np.asarray(im), {'fine_foliage': [20, 90, 620, 540], 'far_detail': [650, 90, 1260, 540], 'frequency_patterns': [20, 555, 1260, 690]}

def dark_gradient():
    yy, xx = np.mgrid[:H, :W]
    v = 8 + xx / (W - 1) * 60 + 3 * np.sin(yy / 100)
    rgb = np.stack([v * .83, v * .94, v], axis=2)
    im = Image.fromarray(np.clip(np.floor(rgb + .5), 0, 255).astype(np.uint8))
    d = ImageDraw.Draw(im)
    for n in range(12):
        x, shade = 45 + n * 99, 12 + n * 4
        d.rectangle((x, 430, x + 80, 550), fill=(shade, shade, shade))
        d.text((x, 568), str(shade), font=ImageFont.truetype(str(FONT), 12), fill=(shade + 12,) * 3)
    for n in range(25):
        x, y = 40 + n * 47, 90 + ((n * 83) % 240)
        d.ellipse((x, y, x + 2, y + 2), fill=(160, 170, 190))
    d.text((35, 25), 'DARK GRADIENT  0123456789', font=ImageFont.truetype(str(FONT), 24), fill='#697888')
    return np.asarray(im), {'smooth_gradient': [20, 100, 620, 410], 'dark_steps': [30, 420, 1250, 610], 'dark_text': [25, 15, 850, 75]}

def command(args, log):
    result = subprocess.run([str(FFMPEG), '-hide_banner', '-nostdin', '-y', *args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90, creationflags=subprocess.CREATE_NO_WINDOW)
    log.write_text(result.stdout.decode('utf-8', errors='replace'), encoding='utf-8')
    if result.returncode:
        raise RuntimeError(f'FFmpeg failed: {log}')

def main():
    global LAB, FFMPEG, FONT
    parser = argparse.ArgumentParser(description='Generate deterministic known-reference VSR fixtures.')
    parser.add_argument('--lab', type=Path, default=LAB)
    parser.add_argument('--ffmpeg', type=Path, required=True, help='Path to an existing verified FFmpeg executable.')
    parser.add_argument('--font', type=Path, required=True, help='Path to the exact local TrueType font; hash is recorded, font is not copied.')
    args = parser.parse_args()
    LAB, FFMPEG, FONT = args.lab.resolve(), args.ffmpeg.resolve(), args.font.resolve()
    if not FFMPEG.is_file() or not FONT.is_file():
        parser.error('--ffmpeg and --font must point to existing files')
    LAB.mkdir(parents=True, exist_ok=True)
    fixtures = LAB / 'fixtures'
    fixtures.mkdir(exist_ok=True)
    manifest = {'reference_size': [W, H], 'input_size': [W // 2, H // 2], 'raw_format': 'top-down packed RGBA8, opaque alpha255', 'lab_transfer': 'sRGB; linear resizing and blending use the explicit IEC sRGB piecewise transfer. This is an offline lab choice, not verified Chiaki end-to-end color matching.', 'reference_provenance': 'Locally generated procedural images. No game captures, proprietary images or live session.', 'compression_scope': 'Single-frame intra H.264/HEVC CRF28 yuv420p, medium preset. Not a reproduction of Remote Play encoding or temporal artifacts.', 'versions': {'numpy': np.__version__, 'pillow': PIL.__version__, 'ffmpeg': subprocess.check_output([str(FFMPEG), '-version']).decode().splitlines()[0]}, 'files': {'ffmpeg': {'path': str(FFMPEG), 'sha256': sha(FFMPEG)}, 'font': {'path': str(FONT), 'sha256': sha(FONT)}, 'numpy_wheel': {p.name: sha(p) for p in (LAB / 'packages').glob('*.whl')}}, 'cases': []}
    for name, build in [('text-ui', text_ui), ('fine-detail', fine_detail), ('dark-gradient', dark_gradient)]:
        folder = fixtures / name
        folder.mkdir(exist_ok=True)
        ref, rois = build()
        save_rgb(ref, folder / 'reference')
        small = resize_linear(ref, (W // 2, H // 2))
        save_rgb(small, folder / 'input-clean')
        save_rgb(resize_linear(small, (W, H)), folder / 'baseline-clean-lanczos')
        for codec, encoder in [('h264', 'libx264'), ('hevc', 'libx265')]:
            encoded = folder / f'{codec}-crf28.mkv'
            params = ['-f', 'rawvideo', '-pixel_format', 'rgba', '-video_size', '640x360', '-framerate', '60', '-i', str(folder / 'input-clean.rgba'), '-frames:v', '1', '-vf', 'scale=in_range=full:out_range=tv:out_color_matrix=bt709', '-c:v', encoder, '-threads', '1', '-preset', 'medium', '-crf', '28', '-pix_fmt', 'yuv420p', '-color_range', 'tv', '-colorspace', 'bt709', '-color_primaries', 'bt709', '-color_trc', 'iec61966-2-1']
            if codec == 'hevc':
                params += ['-x265-params', 'pools=1:frame-threads=1:log-level=error']
            command([*params, str(encoded)], folder / f'{codec}-encode.log')
            raw = folder / f'input-{codec}.rgba'
            command(['-i', str(encoded), '-frames:v', '1', '-vf', 'scale=in_color_matrix=bt709:in_range=tv:out_range=full', '-pix_fmt', 'rgba', '-f', 'rawvideo', str(raw)], folder / f'{codec}-decode.log')
            data = np.frombuffer(raw.read_bytes(), np.uint8).reshape(H // 2, W // 2, 4)
            Image.fromarray(data).save(folder / f'input-{codec}.png')
            save_rgb(resize_linear(data[..., :3], (W, H)), folder / f'baseline-{codec}-lanczos')
        for variant in ['clean', 'h264', 'hevc']:
            raw = folder / f'input-{variant}.rgba'
            manifest['cases'].append({'id': f'{name}-{variant}', 'scene': name, 'variant': variant, 'input': str(raw.relative_to(LAB)), 'input_sha256': sha(raw), 'reference': str((folder / 'reference.rgba').relative_to(LAB)), 'reference_sha256': sha(folder / 'reference.rgba'), 'rois': rois})
    (LAB / 'fixtures.json').write_text(json.dumps(manifest, indent=2), encoding='utf-8')
    print(json.dumps({'fixtures': len(manifest['cases']), 'manifest': str(LAB / 'fixtures.json'), 'ffmpeg': manifest['versions']['ffmpeg']}))

if __name__ == '__main__':
    main()
