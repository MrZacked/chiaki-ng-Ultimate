# VSR investigation, 2026-12-02

The strongest conservative candidate tested is **standard Ultra (4), VFX
Strength 0.75**. It is not a universal improvement and is not included in the
released application. The lab adds no application backend, setting or default.
The next production feature worth investigating is adjustable single-pass VFX
strength with the existing NGX path retained as a fallback.

## What ran

The RTX 5070, driver 616.92 and NVIDIA VFX 1.3.0 / VSR DLL 1.8.3.0 processed:

- Nine matched-reference procedural still cases, clean/H.264/HEVC variants.
  Eighteen fresh NGX processes and ninety fresh VFX processes completed.
  VFX quality 4/19 at Strength 1 matched all eighteen NGX endpoints byte-for-byte.
  Strength changes produced actual pixel differences, not merely getter success.
- Three previously unscored *Sintel* sequences, frames 1000–1023, 8000–8023,
  and 16000–16023, chosen before processing. Each was centrally cropped to
  3072x1728, then downsampled in linear sRGB to a 2560x1440 reference and
  1920x1080 input. Clean and temporal HEVC CRF18/28 encodes gave nine cases.
- Five fixed settings on every motion case: quality 4 at strengths 1/.75/.5,
  quality 19 at 1, and quality 3 at 1. All 45 stateful processes succeeded.
  Each retained one effect for 24 successive real frames; the first three warmed
  it. Every output was saved, but scores and GPU timing exclude warm-up frames.

Sintel source material: **(c) copyright Blender Foundation | durian.blender.org**,
[CC BY 3.0](https://durian.blender.org/sharing/), distributed by
[Xiph](https://media.xiph.org/sintel/sintel-4k-png/). Frames were cropped,
resized, encoded and processed for this experiment. No source movie, runtime
DLL, SDK dependency, user session log or private setting is committed here.

## Held-out motion results

All deltas are against quality 4 / Strength 1. Mean PSNR delta is the mean of
per-case pooled-luma PSNR differences, not one pooled result across all scenes.
NEG is a gray-only diagnostic using the same full-range code-value luma plus
neutral chroma, without rescaling. It is not a validated perceptual measurement
for this display or for gameplay.

| Setting | Mean PSNR delta | Cases with worse PSNR | Regions with worse PSNR | Cases with worse NEG | GPU median of case medians |
|---|---:|---:|---:|---:|---:|
| Ultra, Strength 1 | baseline | — | — | — | 5.95 ms |
| Ultra, Strength .75 | +0.70 dB | 0/9 | 0/27 | 2/9 | 5.95 ms |
| Ultra, Strength .5 | +1.21 dB | 0/9 | 0/27 | 3/9 | 6.13 ms |
| HighBitrate Ultra, Strength 1 | +0.94 dB | 3/9 | 10/27 | 5/9 | 9.09 ms |
| High, Strength 1 | −0.23 dB | 7/9 | 20/27 | 6/9 | 4.53 ms |

Strength .75 improved SSIM, edge error and temporal reconstruction error in all
nine cases and all 27 predeclared regions. Its worst PSNR gain was +0.122 dB
per case and +0.100 dB per region. Its mean NEG gain was only +0.063 points,
with a worst change of −0.119 points. These small NEG differences do not
establish visible improvement. Strength .5 had a larger worst NEG loss of
−0.524 points and regressed on some regions in the earlier still experiment.
Thus .75 is a more conservative candidate than .5, not a proven optimum.

Lower strength did not establish lower GPU cost. The calls exclude transfers,
decoding, display, production interop and scheduling overhead. Short runs and
uncontrolled clocks/load prevent treating these numbers as gameplay latency,
stable throughput, or a guaranteed 60 fps result.

## Alternatives investigated

NVIDIA's [mode guidance](https://docs.nvidia.com/maxine/vfx/latest/Filters/VideoSuperResolution.html)
already assigns compression cleanup and upscaling to standard modes. Its
[Strength control](https://docs.nvidia.com/maxine/vfx/latest/API/Reference/TypeDefinitions.html)
controls overall enhancement. It does not independently tune cleanup/detail or
fuse model weights. No documented NGX equivalent was established. The
[official package index](https://pypi.nvidia.com/nvidia-vfx/) listed 0.2.0.0 as
the newest package reviewed; replacing it with an alleged newer runtime was
not a verified shortcut.

Parallel 4/19 blends were tested on the procedural stills. A 25% quality-19
linear-light blend improved whole-image metrics but regressed on 6/27 regions
by PSNR, 2/27 by SSIM and 2/27 by edge error. Larger blends and the tested
disagreement mask had more regressions. They were not promoted to the moving
test or application. Two inferences also add work; separate call medians must
not be summed and represented as measured combined latency.

Temporal/compression-aware research remains a separate model integration:
[COMISR](https://research.google/pubs/comisr-compression-informed-video-super-resolution/)
uses recurrent warping and compression-aware processing, not a VSR mode switch.
[FlashVSR](https://github.com/OpenImagingLab/FlashVSR) reports about 17 fps at
768x1408 on A100 in its original pipeline. The newer
[FlashVSR+](https://github.com/OpenImagingLab/FlashVSR_Plus) documents Linux/CUDA
requirements, temporal grouping and a 24 GB RTX 4090 4K configuration. Its
released default loads the full input unless incremental decoding is selected.
These are not measurements on this RTX 5070 and were researched, not installed
or benchmarked locally. They do not establish an immediate low-latency Windows
Remote Play upgrade. Actual temporal DLSS integration also needs engine data
that a decoded video stream does not provide directly.

## Limits and next production step

The motion test covers only 21 scored frames per clip, approximately 0.875
seconds at 24 fps, with correlated codec variants of three animated scenes.
The temporal metric is the derivative of error against the reference, which
does not reward merely suppressing real motion; it is still unwarped and is
not an isolated flicker measurement. No long session, scene-cut recovery,
network, controller-to-display latency or live PS5 test is established.

An experimental application control would require a real VFX backend with
Vulkan/CUDA interop, resource lifetime and frame-cache handling, mode/strength
invalidation, safe fallback and measured integration cost. Lab host-memory
copies must not be inserted into the realtime renderer as an assumed fast path.
Retain the released Upscale Ultra comparison and user settings until that work
is verified. The client cannot increase actual game draw distance or recover
verified geometry absent from the encoded source.

See [summarized measurements](results-2026-12-02.json) and the
[reproduction instructions](README.md). No new application release was produced
by this research branch.
