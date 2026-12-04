# Fine texture with frame generation off

**Preserve fine texture** in Video settings, in-stream Enhancement and the RTX
panel's Eye Candy tab skips the High Quality presets' final debanding and grain.
The other preset filters, Neural Rendering, VSR mode/strength, sharpening and
stream request are retained. It is off by default and applies to the three
High Quality presets; Custom keeps its own debanding controls.

Enable it to compare faint grass/road texture and added noise without changing
the entire renderer preset. Disabling it restores HQ's usual debanding. It can
reveal banding in gradients. It does not remove ghosting already in the decoded
video or guarantee that Neural Rendering stops changing textures.

## What was tested

Native libplacebo 7.360.1 tests on an RTX 5070 held the HQ renderer, frame
mixer=None, RCAS90 and the same already-upscaled RGB input fixed. Only final
debanding differed. Eight identical renders per arm gave:

| Frozen procedural ROI | HQ default: consecutive RGB RMS, code values | Grain 0 only | Debanding off |
|---|---:|---:|---:|
| Very faint grass, peak-to-peak 2/255 | 1.074 | 0.580 | 0 |
| Grass, peak-to-peak 8/255 | 0.927 | 0 | 0 |

In the prior paired test the weakest grass signal lost about 11.4% contrast
with HQ debanding; stronger 8/255 and 20/255 textures stayed approximately
unchanged. Removing only grain did not eliminate weak-texture variation:
debanding's sampling also varies between renders. These tests motivate the
specific bypass and its banding trade-off, not a universal quality ranking.
They do not include a live PS5 game or the complete display path.

## Neural Rendering experiments that were not enabled

The original zero-motion NR path, two motion-guidance candidates and exact
duplicate reuse were compared in native offline tests. Current saved NR
controls were held at model CC, one pass, intensity 0.55, local structure 1.15
and local tone 0.5. VSR strength 100 was not changed.

- Known correct motion reduced NR-added temporal variation on an 8-pixel pan.
  Estimated Flow also helped that pan and newly revealed backgrounds, but
  worsened a subtle scene cut. A strict local confidence gate fixed those
  cuts but worsened foliage temporal and spatial errors. Neither candidate
  was integrated into production. The estimator produced zero motion on the
  quarter-pixel pan and could not help that case.
- Reusing the output of an exactly repeated source stopped its variation but
  froze residual error. In a reveal-and-hold control, normal NR error fell
  from 0.671 to 0.540 while reuse remained at 0.671. Reuse was rejected.
- Lower NR intensity reduced source differences on these clean procedural
  inputs, but changes the chosen NR appearance. That is an existing control,
  not a new algorithmic fix, and its default was not changed.

The four frozen control streams covered 248 source frames: static A8/B64,
quarter-pixel pan with duplicates, textured occluder/reveal/hold, and A/B/A
cuts. Source-only controls round-tripped exactly. These diagnostics distinguish
processing-added errors from source changes; they cannot diagnose a user's
game without matched source/output evidence.

## Bitrate: request versus delivered video

The saved PS5 local and remote profiles request 1080p60 HEVC at 100,000 kbps.
A native test of the production launch formatter verified that requests of
2/15/30/50/100 Mbps retain their exact kbps value and HEVC geometry. No hidden
15 Mbps cap or unit-conversion defect was found in that path. This update
does not increase the request or alter congestion feedback.

The current displayed `measured bitrate` is an encoded-frame-size estimate:
payload bytes × 8 × configured FPS / received frames. It is not a timed
network-throughput measurement. For example, thirty 125,000-byte frames yield
a 60 Mbps estimate at configured 60 FPS, whether those frames actually arrived
over one second (30 Mbps payload rate) or two (15 Mbps). FEC/transport overhead
is also outside that number. No new maximum PS5 encoder bitrate was proven.

Sony controls encoding and the source image; the request alone does not force
delivery or restore details lost before decode. Keep resolution, codec, target
size and camera movement fixed when comparing. Upstream's
[configuration guide](https://chiaki-ng.github.io/chiaki-ng/setup/configuration/)
describes the bandwidth/quality trade-off; NVIDIA's
[VSR mode guidance](https://docs.nvidia.com/maxine/vfx/latest/Filters/VideoSuperResolution.html#choosing-a-vsr-mode)
distinguishes compressed-video processing from already-clean high-bitrate input.
Neither client filtering nor raising a request changes game-engine LOD.
