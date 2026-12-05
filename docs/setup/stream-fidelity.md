# Stream fidelity and packet preservation

These corrections prevent avoidable client-side loss or misclassification of
received video. They do not change the console encoder, VSR model, enhancement
strength, or saved settings. No live console session was used for validation.

## Corrections

- **Decoder recovery metadata follows the picture.** A later malformed or
  rejected packet could overwrite the recovery flag of an earlier picture
  still buffered in FFmpeg. The flag now shares the existing bounded PTS/packet
  size history and is retrieved using the returned picture's PTS. Unknown
  metadata stays unknown; it is not borrowed from the latest input packet.
- **Packet numbers wrap at their declared width.** C integer promotion allowed
  the 16-bit reorder-queue addition to produce 65536. Serial comparisons narrowed
  that value, but equality checks did not, so buffered packets crossing the
  wrap could be discarded. Narrowing the sum before widening it restores the
  queue's sequence-number invariant. The same generic helper retains correct
  32-bit behavior.
- **The video reorder queue retains 512 packets instead of 64.** A valid burst
  can exceed 64 packets while a missing earlier packet is still within the
  existing 16 ms waiting deadline. Early capacity eviction made subsequently
  arriving data unusable. The larger bounded queue preserves more of that data
  for normal delivery and FEC. The data/control queue is unchanged.

Contiguous packets are still dispatched immediately. The 16 ms missing-head
deadline is unchanged. During a genuine gap, retaining packets can mean waiting
longer than the old premature capacity eviction; this is not a guarantee of
unchanged latency under loss or reordering. The queue is a packet budget, not a
frame delay. At the transport's 1500-byte receive bound, its buffered allocation
remains below approximately 1 MiB. The 512-entry bound matches the receiver's
accepted frame-unit limit and provides burst headroom; it does not extend the
GF(256) FEC implementation's separate recovery limits.

## Offline evidence

The decoder regression uses a generated HEVC IDR with both recovery flags,
followed by malformed input or an explicitly rejected packet. All four cases
fail before the metadata correction. The corrected suite passes 12/12 tests,
including existing timing tests and a 48-picture metadata-ring wrap control.
Six additional decoder buffering controls pass. On an RTX 5070, all 48 visible
Y/U/V decoded frames match software decoding byte-for-byte after CUDA readback
and NV12 deinterleaving, without scaling or filtering.

The native reorder suite passes 8/8 tests, including 16/32-bit buffered wrap,
both drop policies, ordered and delayed-head bursts of 144/384/512 packets,
duplicate/old packet rejection, bounded overflow and retained-entry cleanup.

A transport harness uses the production parsed-video queue initialization and
dispatch/timeout functions, real reorder queue, video receiver, frame processor,
bitstream parser and FEC. Socket reception/decryption are bypassed and the clock
is controlled. Its 129,350-byte HEVC picture uses 128 source plus 16 parity units.
Delaying the first 32 units while all 144 arrive within 5.76 ms loses the picture
with the old queue. The corrected queue and sequence arithmetic deliver it
byte-for-byte, including across packet-number wrap. Ordered delivery, a single
late head recoverable by FEC, and genuinely missing packets at the unchanged
deadline are controls; the integrated delivery and deadline controls pass.

## Quality limits

These tests prove preservation of received data in the tested failure modes.
They do not establish how often those modes occur on a particular connection,
or quantify improvement in a game. Correct recovery metadata alone does not
change the pixels of a normally decoded picture.

A separate decoded-HEVC-to-VSR experiment tested explicit EWA Lanczos chroma
reconstruction with antiringing on 192 frames. Colour error improved in all 17
regions, but luma detail and temporal results were mixed. That filter change was
rejected. No general replacement filter has demonstrated reliable improvement
in ghosting, foliage blur and shimmer together.

The client cannot reliably reconstruct detail already removed by the console's
rendering or compression. HDMI equivalence, game draw distance and disappearance
of moving-scene artifacts remain unproven. A matched live comparison is required
to measure the effect on the user's actual stream.

## References

- [UDP ordering and reliability guidance, RFC 8085 §3.3](https://www.rfc-editor.org/rfc/rfc8085.html#section-3.3)
- [FFmpeg send/receive decoding API](https://ffmpeg.org/doxygen/7.1/group__lavc__decoding.html)
- [NVIDIA VSR modes, input requirements and quality limits](https://docs.nvidia.com/maxine/vfx/latest/Filters/VideoSuperResolution.html)
