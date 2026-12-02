# Offline VSR laboratory

These optional Windows console tools investigate VSR quality and cost without
launching Chiaki or opening a PlayStation session. They are separate from the
application build and do not change its renderer, settings, defaults or release.
There is no claimed universal improvement over Upscale Ultra.

## Build

Use Windows x64 with Visual Studio 2019 or later (MSVC or clang-cl), CMake 3.18+,
the public NVIDIA DLSS/NGX and Video Effects headers, and Vulkan headers:

```powershell
cmake -S gui/tools/vsr-lab -B build-vsr-lab -A x64 `
  -DCHIAKI_NGX_SDK_DIR=C:/sdk/DLSS `
  -DCHIAKI_VULKAN_HEADERS_DIR=C:/sdk/Vulkan-Headers `
  -DCHIAKI_VFX_SDK_DIR=C:/sdk/Maxine-VFX-SDK `
  -DCHIAKI_VSR_LAB_RUNTIME_DIR=C:/runtime/vfx
cmake --build build-vsr-lab --config Release
```

The NGX executable needs `nvngx_vsr.dll` beside it. The optional runtime CMake
argument copies your local DLL there. The VFX executable takes a runtime folder
explicitly. No runtime, model, SDK header, font or third-party binary is included
in this directory. Obtain dependencies from their official sources and retain
their licenses. The CUDA driver library is loaded from Windows System32; a CUDA
toolkit is not required by these executables.

The checked local configuration used:

- [NVIDIA DLSS](https://github.com/NVIDIA/DLSS), commit
  `9981c6350dc58c0ce21f024fd65e31e851c31689`.
- [Khronos Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers), commit
  `d277a0a3cda9c682708c93279f0c72cd6b0ae3f3`.
- [NVIDIA Maxine VFX headers](https://github.com/NVIDIA-Maxine/Maxine-VFX-SDK), commit
  `f12bd18929e9065cff4f24cb93ac5f4202dc1c4a` (`nvvfx/include`).
- NVIDIA's [official nvidia-vfx package](https://pypi.nvidia.com/nvidia-vfx/),
  `nvidia_vfx-0.2.0.0-cp312-abi3-win_amd64.whl`, SHA-256
  `cebaa12411f7e22b39293205c5c4d07b8073d14ca1e0e7727ee4375207a36445`.
  Extract its unmodified `nvvfx/libs` DLLs together into a local runtime folder.
  The native probes use the C APIs, not the proprietary Python wrapper code.

The observed runtime was Video Effects 1.3.0 with `nvngx_vsr.dll` 1.8.3.0,
SHA-256 `0cc98643a76c05ca6d73ec81a898d545b18e5c080667d72854a1bfaebd56e1ed`.

## Native probes

Input and output are tightly packed, top-down RGBA8 with no row padding.
The file probes require different input/output files and terminate after 60
seconds. Use a new process for each setting. Only a single NVIDIA GPU was
validated: the CUDA probe chooses device 0 and the NGX probe enumerates Vulkan
devices, so verify that both select the same GPU before comparing on other PCs.

```powershell
build-vsr-lab/Release/vsr-ngx-lab.exe `
  --input input.rgba --output ngx.rgba --width 640 --height 360 `
  --out-width 1280 --out-height 720 --quality 4
build-vsr-lab/Release/vfx-strength-probe.exe `
  --runtime C:/runtime/vfx --input input.rgba --output vfx.rgba `
  --width 640 --height 360 --out-width 1280 --out-height 720 `
  --quality 4 --strength 0.75 --warmup 3 --frames 10
```

NGX uses the application's existing Vulkan `Reserved16` feature and
`VSR.QualityLevel`. The VFX probe uses `VideoSuperRes`, `QualityLevel` and the
documented floating-point `Strength` selector. It checks parameter readback and
logs loaded modules. Successful setters alone do not establish a visible effect;
compare output hashes and reference-based results too. Strength 0 is a resized
output with zero enhancement, not native-resolution video or proof of VSR-off
equivalence.

For ordered moving frames, concatenate exact RGBA8 frames and use VFX sequence
mode. This retains one effect instance, processes every input once, and writes
every output in order:

```powershell
build-vsr-lab/Release/vfx-strength-probe.exe `
  --runtime C:/runtime/vfx --input input-sequence.rgba --output output-sequence.rgba `
  --width 1920 --height 1080 --out-width 2560 --out-height 1440 `
  --quality 4 --strength 0.75 --sequence 24 --warmup 3
```

Here the first three **real** pictures warm the effect; the next 21 contribute
timings. The evaluator must exclude warm-up frames from quality scores as well.
The `RESULT` checksum describes the last frame; hash the entire output file for
sequence provenance. GPU timings exclude upload, readback, decoding and display.
CUDA and Vulkan timing methods differ; do not interpret their numbers as an
apples-to-apples API comparison or end-to-end latency. GPU clocks/background
load are uncontrolled. The still protocol uses 10 NGX warm-ups versus 3 VFX
warm-ups, then 10 timed evaluations each. Those short samples are exploratory.

## Reproduce the still-image experiment

Install `requirements.txt` into an isolated Python environment. Supply an
existing FFmpeg executable with libx264/libx265 and a local TrueType font. Their
versions and hashes are recorded; neither is redistributed.

```powershell
python gui/tools/vsr-lab/generate_fixtures.py --lab C:/lab/vsr `
  --ffmpeg C:/tools/ffmpeg.exe --font C:/Windows/Fonts/arial.ttf
python gui/tools/vsr-lab/check_lab.py --lab C:/lab/vsr
python gui/tools/vsr-lab/check_provenance.py --work-dir C:/lab/provenance-checks
python gui/tools/vsr-lab/run_probes.py --lab C:/lab/vsr `
  --exe C:/build/Release/vsr-ngx-lab.exe --backend ngx
python gui/tools/vsr-lab/run_probes.py --lab C:/lab/vsr `
  --exe C:/build/Release/vfx-strength-probe.exe --backend vfx --runtime C:/runtime/vfx
python gui/tools/vsr-lab/assess.py --lab C:/lab/vsr
python gui/tools/vsr-lab/assess_strength.py --lab C:/lab/vsr
```

The three generated scenes contain text/UI, fine procedural detail and dark
gradients. Each 1280x720 reference is downsampled in linear sRGB to 640x360;
clean and single-frame H.264/HEVC CRF28 variants give nine cases. The explicit
sRGB/BT.709-matrix convention is a laboratory choice, not verification of the
application's complete color-management or Remote Play encoding path.

Each run plan independently records the requested matrix before execution.
Evaluators require successful runs, complete requested coverage, runtime/native
result provenance, and current input/reference/output hashes before scoring.
Results from the earlier exploratory runs have plans explicitly labelled
`posthoc_from_completed_run_contract`; they must not be represented as plans
recorded before those runs.

Scores include matched-reference RGB PSNR, mean error, luma 7x7 uniform-window
SSIM and edge-derivative error, with fixed local regions. This SSIM is a defined
box-window implementation, not standard Gaussian SSIM or libvmaf. Blending has
explicit code-value and linear-light variants; the disagreement mask is an
unvalidated heuristic and never uses the high-resolution reference to decide
weights. A sharper image, a higher single metric, or an average gain is not
proof of perceptual superiority. Region-level regressions matter.

## Motion scoring

`score_motion.py` accepts a JSON manifest with `input_size`, `expected_outputs`,
`expected_clips` and `clips`. Each clip declares `name`, `w`, `h`, `frames`,
`warmup`, `ref`, `ref_sha256`, `input`, `input_sha256`, fixed `rois` rectangles
`[x0,y0,x1,y1]`, and `outputs` records containing `name`, `path`, `sha256` and
`status: "PASS"`. File paths can be absolute or relative to the manifest.
Include the `q4-s1` baseline. The independently declared expected lists prevent
a wholly missing clip or setting from being silently omitted.

```powershell
python gui/tools/vsr-lab/check_motion.py --ffmpeg C:/tools/ffmpeg.exe --vmaf-neg
python gui/tools/vsr-lab/score_motion.py --manifest C:/lab/motion-manifest.json `
  --ffmpeg C:/tools/ffmpeg.exe --vmaf-neg
```

The CPU scorer verifies hashes, exact frame counts and opaque alpha before
processing and rechecks hashes before its final report. It uses FFmpeg's actual
PSNR/SSIM filters on an explicitly derived full-range gray8 signal, checks
per-frame MSE independently, and preserves full-frame and regional results.
Temporal reconstruction error compares output error changes with the reference;
it is not raw output difference or proof of flicker. Optional VMAF NEG uses the
same gray luma with neutral chroma and reports unavailable filters/models
explicitly. This is a gray-only diagnostic, not a calibrated perceptual test for
1440p gameplay. Warm-up frames and the temporal warm-up boundary are excluded.

Read the [recorded results and limitations](RESULTS.md) before treating the lab
as evidence for a product change.

Read the [NVIDIA mode guidance](https://docs.nvidia.com/maxine/vfx/latest/Filters/VideoSuperResolution.html)
and [Strength definition](https://docs.nvidia.com/maxine/vfx/latest/API/Reference/TypeDefinitions.html).
Standard modes target compressed input. High-bitrate modes are a different
source assumption; Strength is overall enhancement intensity, not a model-fusion
or independent artifact/detail control. Production integration requires GPU
interop, failure fallback and live application tests in addition to this lab.
