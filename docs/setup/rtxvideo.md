# RTX Video Super Resolution

chiaki-ng can upscale the stream with NVIDIA RTX Video Super Resolution (VSR), the same
technology the NVIDIA driver uses for browser video. It runs on the GPU right before
the frame is presented. GPU cost varies with the mode, scaling and GPU; measure
it on your system rather than assuming a fixed processing or latency budget.

## Requirements

- Windows 10/11 x64 build of chiaki-ng compiled with `CHIAKI_ENABLE_NGX=ON`
  (the `Build chiaki-ng Windows x86_64 (VC)` workflow does this)
- NVIDIA GeForce RTX 20 series or newer with a current driver
- Renderer Backend: **Vulkan**
- An SDR stream (HDR streams keep using the regular libplacebo scaler)
- `nvngx_vsr.dll` from the [NVIDIA RTX Video SDK](https://developer.nvidia.com/rtx-video-sdk)
  copied next to `chiaki.exe`. The SDK is a free download with an NVIDIA developer
  account; the DLL is not bundled with chiaki-ng.

## Modes

| Mode | What it does | nvngx_vsr.dll |
|---|---|---|
| Upscale Low … Ultra | AI upscaling when the window is larger than the stream | any (RTX Video SDK 1.1 ships 1.6.0) |
| Artifact Reduction Low … Ultra | removes compression blocking and banding at stream resolution; libplacebo scales afterwards | 1.8.2 or newer (NVIDIA VFX SDK 1.2+) |
| HighBitrate Ultra (experimental), quality 19 | requests high-bitrate upscaling through NGX; actual model selection is unverified | existing 1.8.2+ UI gate only; no documented NGX guarantee |
| Streaming Medium / Ultra | experimental requests for clean input before re-encoding; NVIDIA does not recommend these for post-encode upscaling such as Remote Play; RTX 30 series or newer | 1.8.3 or newer (NVIDIA VFX SDK 1.3+) |

chiaki-ng reads the version of the installed `nvngx_vsr.dll` at startup. With a
DLL older than 1.8.2 the Artifact Reduction and Streaming entries are greyed out
in Settings (the tooltip shows the installed version). If a mode is still
rejected by the DLL or GPU, only that mode is skipped, the overlay shows
"not supported (DLL/GPU)" and the log identifies the rejected mode.

### Experimental HighBitrate Ultra: NGX versus Video Effects

NVIDIA's [Video Effects VSR documentation](https://docs.nvidia.com/maxine/vfx/latest/Filters/VideoSuperResolution.html)
defines **19 = HighBitrate_Ultra** for clean, high-bitrate natural or gaming
video. It is not recommended for heavily compressed or severely blurred input.
That mode table documents the **Video Effects API**, not NGX's
`VSR.QualityLevel` parameter.

At the default **100% strength**, this option passes 19 to the existing
Vulkan/NGX VSR path. A successful NGX evaluation alone does not identify the
selected model: the runtime could ignore or normalize the value. The option
therefore remains labelled experimental. Lower strengths can use the separate,
documented Video Effects backend described below.

The existing extended-mode DLL gate (1.8.2+) also applies to 19, including
restoring the last mode after toggling VSR. This is a conservative prerequisite,
not a verified minimum version or proof of support for 19. A rejected request
uses the existing failure handling and regular scaler fallback. After three
evaluation failures that mode is skipped for the session; an NGX exception
disables VSR for the session. Other modes retain their existing behavior.

For the documented Video Effects route, NVIDIA lists Windows 10/11 x64,
Tensor Core GPUs from Turing through Blackwell, and driver 570.65 or newer
([Windows requirements](https://docs.nvidia.com/maxine/vfx/latest/WindowsVFXSDK/GetStartedonWindows.html)).
Its [installation guide](https://docs.nvidia.com/maxine/vfx/latest/WindowsVFXSDK/InstalltheVFXSDK.html)
requires the SDK Core plus the separate `nvvfxvideosuperres` feature libraries
and models for the GPU. Copying a newer `nvngx_vsr.dll` does not implement that
API. Both the core runtime and the VideoSuperRes feature must be installed for
the optional strength backend; the existing NGX path remains available.

## Optional strength control

**VSR strength** is available in Video settings, the in-stream Enhancement
dialog and the quick RTX panel's Eye Candy tab. **100%** preserves the existing
NGX processing and is the saved-setting default. Lower values request NVIDIA's
documented [Video Effects Strength parameter](https://docs.nvidia.com/maxine/vfx/latest/Filters/VideoSuperResolution.html)
for Upscale Low through Ultra and HighBitrate Ultra. Other modes retain NGX at
100%; their strength control is disabled. A value of 0 is the weakest effect,
not VSR Off.

Install the optional [NVIDIA Video Effects runtime](framegen.md#nvidia-vfg-windows-experimental)
with the existing download script/settings button. It must include
`NVVideoEffects.dll`, `NVCVImage.dll`, `nvVFXVideoSuperRes.dll`, `nvngxruntime.dll`,
`nvngx_vsr.dll` and the matching models. Run the updated script again if an
older download lacks the two wrapper DLLs. The full runtime is discovered through `CHIAKI_VFX_PATH`, a local `vfx`
folder, the per-user runtime folder, `NV_VIDEO_EFFECTS_PATH` or NVIDIA's default
installation. No VFX runtime DLLs are bundled with the app.

Check **Active** status rather than assuming the requested strength ran:

- `VFX 75%` means the optional backend produced the displayed upscaled frame.
- `NGX (strength unavailable; 100%)` means VFX could not run and NGX full
  strength was used. Check the log for the runtime/GPU failure. An optional
  runtime failure disables that backend until the app restarts; restart chiaki-ng
  after correcting the installation.
- Idle, unsupported and neural-upscaling-bypassed states still mean VSR did
  not process that frame.

Try **Upscale Ultra at 75%** as a comparison candidate, with Neural Rendering
off and RCAS at 0 initially. Offline reference tests of three short animated
sequences, each clean and HEVC-compressed at two qualities, favored 75% over
100% in PSNR, SSIM, edge error and temporal reconstruction error in all nine
cases. VMAF-NEG declined slightly in two cases. These short correlated clips
are not PS5 gameplay and do not establish a universal perceptual improvement.
The fixtures, scoring methods and limits are in `gui/tools/vsr-lab`.

The optional backend uses GPU-only Vulkan/CUDA shared buffers on the same
adapter. It synchronously waits for transfer/effect completion, so its host
blocking and interop cost can affect frame pacing. The displayed GPU time
covers the effect, not total rendering, decoding, presentation or input latency.
Changing strength or geometry reloads the effect and can cause a short pause.
Lower strength is a quality control, not a performance mode. Keep 100% available
for comparison and use live gameplay to judge the result on your system.

## Frame delivery and audio observations

Direct Mapping now keeps only the latest decoded frame and one pending GUI
notification before presentation. Every source frame still feeds repeat-cadence
detection and counters; ordered frame-mixer delivery remains ordered. This
limits stale work after a GUI stall, but does not change console/network latency.

The **Full** stream-stats overlay shows stored SDL software-queue and application
audio-ring durations, observation age, trim counts and the nominal obtained
device buffer. Empty SDL observations are not hardware-underrun counts, and
these values are not total audible latency. Audio buffer defaults and queue
thresholds are unchanged. Automatic shared GPU budgeting, automatic audio
retuning and an in-app same-frame split view are not part of this update.

## Usage

1. Copy `nvngx_vsr.dll` (x64 release build from the SDK) into the chiaki-ng folder.
2. Settings → Video → **RTX Video Super Resolution**: pick a mode (see above).
3. Start a stream. Upscale, HighBitrate Ultra and Streaming modes are only used when the window/screen
   is larger than the stream resolution (e.g. 1080p stream on a 1440p/4K monitor).
   The stream stats overlay shows the active mode and its GPU time.

The log tells you what happened:

- `[rtx-vsr] RTX Video Super Resolution initialized` and
  `RTX Video Super Resolution active` → VSR is working.
- `FeatureNotFound` → `nvngx_vsr.dll` is missing or in the wrong folder.
- `OutOfDate` → update the NVIDIA driver.

When VSR is active it replaces the spatial upscaler of the selected video preset
(FSR / FSRCNNX); everything else (color mapping, frame mixer, display target) still
applies.

### Comparing distant detail

For compressed Remote Play video, start with **Upscale High or Ultra**. NVIDIA's
[mode guidance](https://docs.nvidia.com/maxine/vfx/latest/Filters/VideoSuperResolution.html#choosing-a-vsr-mode)
recommends standard upscaling for compressed sources. Its
[Python API reference](https://docs.nvidia.com/maxine/vfx-python/latest/api.html#nvvfx.VideoSuperRes.QualityLevel)
explains that high-bitrate modes skip artifact suppression to preserve already-clean
detail. A higher numeric mode is not a higher quality tier for every source.

Use a stationary game view containing foliage, distant geometry and small text:

1. Keep the stream resolution, codec, requested bitrate and window size unchanged.
   Make the window larger than the source so the upscaling modes can run.
2. Turn **Neural Rendering off** and set **RCAS to 0** for the initial comparison.
   Neural Rendering can change the image before VSR even when its upscaling does
   not run. Enabling its upscaling checkbox alone does not prove it is active;
   the requested output size and runtime capabilities also matter.
3. Compare VSR off, Upscale Ultra (4) at 100%/75%, and HighBitrate Ultra (19). Check the
   enhancement status: an active mode has a GPU time when available; idle,
   unsupported or bypassed modes are not an active VSR comparison. Successful
   neural upscaling bypasses VSR and is now identified in that status.
4. Choose the result that preserves the scene best, then increase RCAS gradually
   if needed. Strong sharpening can exaggerate compression edges and halos;
   sharpening strength alone does not establish recovered detail. Re-enable
   Neural Rendering separately to assess its effect.

VSR cannot increase the game's actual draw distance or prevent engine LOD changes.
If objects visibly appear as the camera approaches them, compare with the PS5's
direct display and the game's graphics modes. If objects remain present but look
soft or blocky, compare the stream and processing settings above. A requested
bitrate is not proof of the encoder's delivered bitrate or clean input. No
gameplay image-quality improvement is claimed without a controlled comparison.

## Recorded local GPU checks (2026-12-01)

A standalone native Vulkan/NGX probe matching this application's `Reserved16`,
RGBA8 and `VSR.QualityLevel` protocol ran on an RTX 5070 with driver 616.92 and
the actually loaded `nvngx_vsr.dll` 1.8.3.0. In separate fresh processes, 4 and
19 each returned NGX success for three synthetic 640x360 to 1280x720 frames.
Their outputs were stable and different. This confirms raw NGX acceptance on
that configuration, not the identity of NVIDIA's named model or full chiaki-ng
streaming behavior. It does not establish support on DLL 1.8.2 or other systems.

A separate synthetic 1920x1080 benchmark used GPU timestamps around NGX commands,
excluding upload/readback, submission, decoding and display. Each case used a
fresh process, 10 warmup frames and 60 measured frames; all evaluations and
timestamp queries succeeded.

| Output | Quality 4 median / p95 | Quality 19 median / p95 |
|---|---|---|
| 2560x1440 | 6.16 / 6.49 ms | 9.81 / 10.05 ms |
| 3840x2160 | 5.79 / 6.32 ms | 8.97 / 9.79 ms |

These are short measurements of a repeated synthetic pattern. GPU clocks,
background load and run order were not controlled; the lower 4K numbers must
not be interpreted as a resolution scaling result. They do not measure real
gameplay quality, stream latency, frame rate, frame pacing or long-term stability.

## Windows / RTX 5070 verification checklist

These steps cover full application and streaming verification. The standalone
checks above do not complete this checklist.

1. Build this branch with `CHIAKI_ENABLE_NGX=ON` using the Windows x86_64 (VC)
   workflow or the existing Windows build instructions. Record the commit,
   Windows version, GPU/driver, SDK source and the loaded `nvngx_vsr.dll` path
   and file version. Restart after changing DLLs because discovery is cached.
2. First verify **Upscale Ultra (4)** on an SDR stream with the Vulkan renderer.
   Make the output larger than the input (for example 1080p to 1440p/4K), and
   turn off DLSS Neural Rendering upscaling so VSR can run. Capture the VSR
   initialization/evaluation logs and the enhancement status/GPU time.
3. With an older or missing DLL, verify that 19 is disabled in both menus.
   With the extended-mode gate satisfied, select **HighBitrate Ultra
   (experimental)** in Settings → Video and in the in-stream Enhancement panel.
   Check that both show the same mode, that it survives restart, and that
   toggling VSR off/on restores it. Verify that existing modes still work.
4. Compare 4 and 19 using the same high-bitrate scene, input/output resolution,
   codec and other enhancements. Save frame captures, logs, GPU times and
   frame pacing observations. Check for errors, unchanged output, visual
   regressions and loss of responsiveness. On rejection, confirm fallback and
   that switching back to 4 still works.
5. Report separately whether the request was sent, NGX accepted it, and there
   is model-specific evidence of HighBitrate Ultra. Menu presence, persisted
   value 19, or an "active" status alone proves none of the model behavior.
   Without model-specific evidence, report **HighBitrate Ultra model identity
   unverified**, even when raw NGX acceptance has been demonstrated.
