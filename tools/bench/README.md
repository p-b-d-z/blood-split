# Blood Split benchmarks

`tools/bench/bench.py` drives the real `blood-split` binary on the current X11
display, samples `/proc/<pid>` for RSS/PSS/CPU, and reads optional timing markers
emitted when `BLOOD_SPLIT_BENCH=1` is set. The markers are off by default and add
no output in normal runs.

## Commands

```sh
# Build first
bash scripts/build.sh

# Startup phases and memory, with timing markers
./scripts/bench.sh startup --video clip.mp4 --runs 3 --wait-prefill

# Empty-shell startup baseline (no video)
./scripts/bench.sh startup --empty --runs 3

# Preview/cursor latency: settle, then click timeline fractions
./scripts/bench.sh interact --video clip.mp4 --wait-prefill \
  --sequence 0.50,0.51,0.55,0.25,0.26

# Click shortly after load_done, while startup work is still running
./scripts/bench.sh interact --video clip.mp4 --early-delay-ms 350

# Multi-open memory scaling (raw media open and warm preview decoder)
./scripts/bench.sh multi-open --video clip.mp4 --modes raw,preview \
  --raw-counts 1,2,4,8,16,32,64 --preview-counts 1,2,4,8,16

# Save raw measurements
./scripts/bench.sh all --video clip.mp4 --json /tmp/bench.json
```

The binary accepts a benchmark-only probe used by the memory benchmark:

```sh
./blood-split --bench-open 16 clip.mp4            # 16 open Media handles
./blood-split --bench-open 16 --preview clip.mp4  # plus one warm preview decoder/buffer each
```

`--bench-open` keeps the handles alive until stdin closes, so the driver can read
steady-state `VmRSS` and `Pss` from `/proc`.

## Reading the markers

Startup markers are timestamped with `std.perf.now_ns()` (Linux monotonic clock):

- `main_enter`, `window_open`: process load vs wgpu/UI window creation.
- `media_open_done`: container read/parse time and file metadata.
- `load_done`, `pump_first`: first UI pump turn.
- `thumbs_done`: time spent decoding part IN/OUT thumbnails. Thumbnail decoding is
  cooperative, so active work is summed across pump slices rather than one blocking turn.
- `preview_ready`: preview frame latency; `preview_decode_ns` is summed active decode/upload
  work and excludes settle and idle poll waits.
- `detect_done`: background analysis elapsed vs actual work time.
- `prefill_done`: background filmstrip prefill finished.
- `preview_target` / `preview_ready`: hover/click target changes and the exact
  frame upload; `hit` means the frame was already in the preview cache.

Timeline geometry defaults to the 1180x760 window with a 16:9 clip. If the
layout or window size changes, update the constants at the top of
`tools/bench/bench.py`.

## Notes

- Run only one UI benchmark at a time on a display; concurrent runs distort
  timings and pointer events. On a shared desktop, run UI benchmarks on a nested
  display such as `Xephyr :9 -screen 1400x900 -ac &` with `DISPLAY=:9` so pointer
  tests are isolated.
- Put throwaway benchmark `.blood` files outside the workspace (for example under
  `/tmp/opencode`), not inside `app/` or `vendor/`: Blood package discovery compiles
  every non-test `.blood` file in a package, even when it is gitignored. The lint gate
  rejects scratch names such as `*_tmp.blood`, `*.tmp.blood` and `*.orig.blood`.
- `multi-open` measures the Blood process and codec libraries. Uploaded GPU
  preview textures are additional per-open-file memory; the app's texture slot
  limit is currently 256 images total (see `vendor/ui/linux/wgpu_linux.c`).
- The tool uses only Python's standard library plus system `libX11`/`libXtst`.
