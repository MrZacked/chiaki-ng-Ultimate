# Temporal stream correctness and quality experiments

This patch preserves the user's selected NR/FG/VSR/sharpening settings. Its
production changes correct receiver timing, keyframe acceptance and ownership
of generated output textures. The investigated image-processing changes did
not establish a reliable overall improvement and are excluded.

## Receiver timing and keyframe recovery

The receiver previously counted consecutive FEC failures more than once, missed
entirely absent frame indices, and could report negative loss across 16-bit
frame-number wrap. Each failed received frame now contributes one missing
picture; entirely absent indices are counted once against the previous admitted
frame with serial arithmetic. Duplicate/old packets and rejected profiles do
not create extra losses. Startup still begins with the first observed picture,
without inventing a missing prefix.

That count feeds the decoder's synthetic timestamps. In the CPU fixture, two
missing frame periods previously produced a 16,667 us difference between
decoded pictures instead of the correct 50,001 us. Callback rejection is kept
separate: FFmpeg submission already consumes that packet's synthetic period,
so it is not counted again as an absent network frame.

When waiting for a requested keyframe, the receiver now clears its waiting
state only after the video callback accepts the parsed I packet. A rejected
submission keeps dependent P pictures suppressed. Those intentionally skipped
P pictures also contribute their time periods to the next callback. A manual
wait followed by two skipped pictures and an accepted keyframe now advances
the real decoder timestamp by three periods, rather than one.

Callback acceptance is not a guarantee that FFmpeg has already returned an
undamaged decoded I picture. This patch adds no keyframe requests, retries,
reference-substitution changes, packet-loss feedback changes or congestion
policy changes. The optional IDR-on-FEC setting remains unchanged.

The dedicated native receiver suite compiles the production receiver and uses
real assembly, bitstream parsing, FEC and FFmpeg CPU decoding. Only outgoing
network/event boundaries are replaced. All 17 cases pass with decoding enabled;
the optional build without FFmpeg exercises the applicable receiver controls.
The cases include normal ordered traffic, wrap, gaps, consecutive failures,
partial assembly, malformed metadata, callback rejection, keyframe waiting and
actual decoded timestamp checks. They run without a console, socket or app.

## Generated output lifetime

Generated `pl_frame` values borrow textures owned by `FrameGen`. Three render
transitions could retain those values after their owner changed:

- Enabling NR could select an old Vulkan FG output, then destroy that backend
  before rendering the selected texture.
- A session stop/reset could select pending outputs before consuming the
  session reset.
- A pipelined output-size change could reallocate frame sets while old outputs
  were still being presented.

Backend migration now precedes output selection. A small output-queue helper
retires pending and ready references before session/reset boundaries and
preserves the existing presentation order during ordinary playback. Pipelined
processing reuses only the last successful allocation dimensions; a resize
leaves the new source taken until old outputs drain, then uses normal processing.
The current FG allocation is SDR RGBA8, and HDR is rejected before allocation.

Extracted original production blocks reproduce all three failures with tracked
texture lifetimes. The corrected helper passes the existing 20,000-frame handoff
race and new backend/session/resize controls. Another 1,000 ordinary selection
combinations match the original behavior. Exact corrected transition/selection
blocks also compile with real Qt atomics/mutexes and libplacebo frame types;
this boundary check is not a substitute for the full GUI CI build.

## Preserved appearance and rejected candidates

The measured appearance baseline is NR CC, one pass, intensity 0.50, local
structure 1.15 and local tone 0.50; DLSS FG 2x with Flow HQ/cleanup2; VSR Ultra4
at strength100; HQ Advanced Spatial with fine-texture preservation and RCAS90.
For 1920x1080 to 2560x1440, NR stays at stream resolution because its upscale
threshold is 1.4x. VSR then scales to 1440p, followed by D3D12 FG and final
rendering. This VSR path does not use asynchronous FG pipelining.

**Selective NR resets/skips after a damaged picture: rejected.** The external
full-chain RTX5070 experiment deliberately damages one picture and supplies
identical clean input thereafter. Clean repeats and untriggered candidates are
byte-identical. Some static generated frames improve, but moving vegetation
regresses. For pan8, generated RGB error over the first three clean pictures
is 2.155 code values in the damaged baseline versus 2.517 with NR skip/FG reset
and 2.581 with NR/FG reset. The candidate is not a reliable ghosting correction.

**Flow motion supplied to D3D12 FG: not established as an upgrade.** The existing
D3D12 path supplies zero motion to FG; Flow supports generated-frame cleanup.
An external variant tests both normalized motion signs, with NR input unchanged,
against analytic intermediate pictures and a matching processed-look reference.
Real frames remain byte-identical. Tested changes are tiny or mixed: pan8's
full-frame analytic PSNR changes by approximately -0.00013 dB or +0.00055 dB.
Neither static nor the half-pixel pan changes. No motion-input change is shipped
on this evidence, and estimated video motion is not represented as engine data.

**NVIDIA hardware optical flow: not integrated.** A CUDA probe initializes on
the RTX5070 and correctly recovers a known translation in a nonrepeating control.
However, repetitive vegetation produces large correspondence aliases, including
incorrect vectors at low reported cost. API success and a confidence value do
not establish suitable motion guidance for these inputs. This result rejects
the tested grid4/slow configuration; it does not characterize every possible
optical-flow implementation.

## Practical limits

These fixes address demonstrated correctness failures and preserve more accurate
recovery timing. They do not establish removal of continuous clean-stream
shimmer, forest blur, ghosting or game object pop-in. In Direct Mapping, the loss
count contributes dropped-picture accounting; correcting it alone does not
change normally displayed pixels. Texture lifetime fixes concern transitions,
not an additional steady-state image filter.

GPU experiments use known synthetic inputs and local licensed runtimes. They
do not measure the frequency of actual network failures, the console encoder,
live presentation latency or the user's perceived gameplay improvement. No
live Chiaki/PS5 session or matched HDMI comparison was performed. Exact original
detail absent from the encoded stream cannot be reliably reconstructed.

The driver, model DLLs, VSR strength and native settings are unchanged. A newer
driver is a separate compatibility/performance comparison, not evidence that
these image artifacts will disappear.

## Primary references

- [FFmpeg send/receive decoding contract](https://ffmpeg.org/doxygen/7.1/group__lavc__decoding.html)
- [NVIDIA DLSS5 engine motion and temporal-state description](https://research.nvidia.com/labs/adlr/DLSS5/)
- [NVIDIA FG resource requirements](https://github.com/NVIDIA-RTX/Streamline/blob/main/docs/ProgrammingGuideDLSS_G.md)
- [NVIDIA optical-flow programming guide](https://docs.nvidia.com/video-technologies/optical-flow-sdk/nvofa-programming-guide/index.html)
