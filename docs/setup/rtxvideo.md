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
| Streaming Medium / Ultra | upscaling plus artifact cleanup tuned for compressed streams, RTX 30 series or newer | 1.8.3 or newer (NVIDIA VFX SDK 1.3+) |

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

This option only passes 19 to the existing Vulkan/NGX VSR path. It does not add
a Video Effects backend. Public documentation reviewed on 2026-12-01 did not
establish that NGX accepts 19 or selects the corresponding model. A successful
NGX evaluation alone could mean the runtime ignored or normalized the value.
The option and overlay therefore remain labelled experimental.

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
API. If NGX rejects 19 or cannot demonstrate the intended model, a separate
Video Effects integration with GPU image interop and model deployment is the
follow-up; it is outside this experimental option.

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
