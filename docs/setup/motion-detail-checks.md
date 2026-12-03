# Motion detail: fixes and offline checks

These changes reduce two specific forms of processing error. They do not
increase game-engine draw distance, reconstruct objects absent from the stream,
or establish the cause of any particular game's pop-in or forest blur.
VSR Upscale Ultra (4) at strength 100 and existing user preferences are unchanged.

## Generated-frame cleanup

The detail pass used a current-frame motion vector at an intermediate pixel as
though it necessarily described the same surface. At occlusion boundaries,
that assumption can replace a correct generated edge with wrongly positioned
endpoint texture. The pass now requires nonzero motion and agreement between
the vector at the generated position and at its estimated current-frame sample:
within 0.5 pixels or 10% of vector length, whichever is larger. Otherwise it
preserves the backend pixel. This is a conservative confidence gate, not a
complete occlusion detector or a recovered depth field.

There is no extra pass, allocation or frame of buffering. Eligible detail
pixels require one additional nearest motion-texture lookup. Static HUD cleanup
and the endpoint selection for accepted detail samples retain their existing
behavior. No frame-time improvement is claimed.

Build and run the vendor-independent regression tool on a Vulkan compute device:

```sh
cmake --build build --config Release --target chiaki-fgfixuptest
./build/gui/chiaki-fgfixuptest
```

On Windows use `build\gui\chiaki-fgfixuptest.exe` (or the generator's `Release`
subdirectory). The portable Windows package includes the tool. It does not
connect to a console or need an NVIDIA model. It is excluded from default builds
and CTest because a CI machine may lack Vulkan compute support; device/setup
failure returns 2, a failed regression returns 1, and success returns 0.

Local checks on an RTX 5070 with libplacebo 7.360.1:

| Check | Before | After |
|---|---|---|
| Exact moving object over textured background: 5 signed/vertical/diagonal motions, times 0.25/0.5/0.75 | All 15 cases altered correct pixels | All 15 preserve every RGBA byte |
| Consistent moving surface with a controlled source artifact and generated smear | Corrected interior retained | Same corrected interior |
| Static textured HUD and invalidation | Repair and clear work | Same behavior |
| Stationary, NULL motion and nearer-current scene-cut controls | Correct output preserved | Correct output preserved |

The fractional times use integral translations, not subpixel motion. A separate
640x360 native component A/B with known current-coordinate motion measured
446 and 1,762 damaged pixels for 8/32-pixel motion before the fix, and zero after.
Its valid-motion, static-HUD, NULL-motion and scene-cut controls were byte-identical
between versions. These are synthetic cleanup tests, not a DLSS model ranking
or proof of improved gameplay in every scene.

## Neural history at session boundaries

Direct Mapping's existing session reset invalidated Frame Generation and the
mapped source frame but left the persistent Neural Rendering instance's temporal
history intact. That render-thread reset now also calls `resetHistory()` before
mapping a new source. Normal continuous-frame history is preserved.

Two procedural A8/B4 sequences used the unchanged production NeuralRender/Dx12Fg
classes with the locally available NVIDIA NR runtime 310.9.16.0, model CC,
one pass and monotonic source signatures. Each ran in three fresh processes:
continuous history, one reset before B, and fresh B only. Without reset all
eight B outputs differed from their fresh-process counterparts; with the boundary
reset all eight matched every RGBA byte. This tests the public reset behavior;
full application disconnect/reconnect verification still requires a live session.
It does not justify resetting history every frame or on every camera movement.

## Other processing trade-offs

A controlled native HQ-renderer A/B kept RCAS and all other settings fixed.
Default debanding attenuated one very low-contrast procedural grass signal by
11.4%; stronger 8/255 and 20/255 textures stayed approximately unchanged.
Its default grain also varied between identical input renders. This is a
banding/noise trade-off, not evidence for disabling debanding universally.
To compare later, use one fixed **Custom** renderer configuration and toggle
only Deband; changing the entire preset also changes other filters.

Neural Rendering can restyle texture and introduces temporal state. Keep the
same VSR 4/100, stream, output size and other filters when comparing NR on/off.
The offline evidence does not establish a universally best combination, so
this update does not change NR, FG, sharpening or debanding preferences.

NVIDIA's [DLSS-G integration guide](https://github.com/NVIDIA-RTX/Streamline/blob/main/docs/ProgrammingGuideDLSS_G.md)
requires depth and dense game motion, and recommends HUD-separated inputs.
Remote Play video lacks those engine resources. NVIDIA's
[VSR mode guidance](https://docs.nvidia.com/maxine/vfx/latest/Filters/VideoSuperResolution.html#choosing-a-vsr-mode)
distinguishes compressed-video upscaling from clean high-bitrate processing;
mode 19 is not a universal upgrade to mode 4. A requested stream bitrate also
does not prove the bitrate actually delivered by the console.
