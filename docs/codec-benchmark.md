# Codec migration benchmark

Comparison of the old native codec bridge (`OpenH264`, `libde265`, `x264`, `x265`,
`fdk-aac`) and the pure-Blood smear libraries now vendored under `vendor/`.

## Environment

- Linux x86-64, Intel Core i7-13700H (20 logical CPUs), 62 GiB RAM
- Blood 0.0.28, release builds
- Fixtures: `docs/demo.mp4` (1920x1080 H.264, 30 fps) and a 1920x1080 H.265/HEVC
  30 fps 3 s clip made from it
- Quality measured with `ffmpeg -lavfi ssim`; FFmpeg was used only to create the
  benchmark clips and measure quality, never by Blood Split

## End-to-end split (probe, decode, re-encode, copy AAC, mux)

| Workload | Old bridge | Pure Blood | Result |
| --- | ---: | ---: | --- |
| H.264 1080p, 0-2 s (60 frames) | 1402 ms, 791,526 bytes | 1174 ms, 650,494 bytes | 1.2x faster, 18% smaller |
| H.265 1080p, 0-3 s (90 frames) | 1618 ms, 444,128 bytes | 812 ms, 357,381 bytes | 2.0x faster, 20% smaller |

Both outputs contain the same 60/90 video frames and copied AAC audio. The pure-Blood
outputs use the same frame counts and playable `avc1`/`hvc1` tracks; H.265 re-encode
preserves the source bit depth and uses an edit list for B-frame reordering.

## Quality (SSIM All, same clip and frame count)

| Encode | Old bridge | Pure Blood | Notes |
| --- | ---: | ---: | --- |
| H.264 1080p, 60 frames | 0.996275 | 0.995853 | visually equivalent; 18% smaller |
| H.265 1080p, 90 frames | 0.996882 | 0.998566 | better and 20% smaller |
| H.265 640x360, 180 frames | 0.972183 | 0.993031 | much better; pure-Blood measured at q26, app uses q22 |

## Raw decode throughput

`bbh264 decode` of the 1080p demo (870 frames) completes in 0.43 s with the
default 20-thread pool (about 2,023 fps); single-threaded it takes 3.09 s. The old
`media_next_frame` path through OpenH264, including RGBA output, took 27.5 s for
the same 870 frames (about 31 fps). HEVC Main 10 decode of a 1080p 90-frame clip
takes 0.20 s single-threaded.

## Conclusion

The pure-Blood path is faster end-to-end, produces smaller files, matches or improves
compressed quality, removes all five external codec libraries, and adds support for
10-bit HEVC (Main 10), open-GOP/phone video, HDR colour metadata and source rotation metadata. The
migration therefore keeps the pure-Blood codecs for all video, audio and container
work; only the native UI/tray host remains.
