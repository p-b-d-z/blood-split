# Blood Split

[![Written in Blood](https://shieldcn.dev/badge/written%20in-Blood-DC1F3A.svg?logo=blood&logoColor=fff&variant=branded)](https://blood-lang.org)

A native Linux video splitter written in Blood. Open or drop a video, scrub the timeline,
preview the first and last frame of every part, and cut it with macros or detected cuts.

[![Blood Split demo film](docs/demo.gif)](docs/demo.mp4)

*29-second demo film written and rendered with [Bloodshot](https://github.com/anomalyco/bloodshot).
[Watch the full 1080p MP4 with sound](docs/demo.mp4) ([poster](docs/demo-poster.png)). Source:
[`marketing/blood_split_demo/`](marketing/blood_split_demo/main.blood).*

Blood Split is **pure-Blood media software**: container parsing/muxing (AVI, MP4/MOV, Matroska),
MJPEG, H.264 and H.265/HEVC (8-bit and Main 10) decode/encode, AAC-LC, thumbnails,
scene/pause detection, cut planning, scheduling and the entire UI are implemented in Blood.
**No FFmpeg libraries, headers, or `ffmpeg`/`ffprobe` executables are linked or invoked, and no
external codec shared libraries are used.** The H.264/H.265/AAC/MP4 codec engines are the
MIT-licensed pure-Blood [smear](https://github.com/alecharmon/smear) libraries vendored under
`vendor/`. The only native host code left is the Linux window/tray glue (`host_icons.c` and the
vendored UI host); the media pipeline itself has no C or FFI codec shim.

![Blood Split with two parts](docs/screenshot-split.png)

## Supported media

| Container | Video | Audio | Handling |
| --- | --- | --- | --- |
| **MP4 / MOV / M4V** (ISO BMFF, progressive) | H.264, H.265/HEVC 8-bit and Main 10 | AAC-LC (or none) | Pure-Blood parser/muxer and codecs; rotation metadata honored |
| **MKV** (Matroska/EBML) | H.264, H.265/HEVC | AAC-LC (or none) | Pure-Blood parser/muxer and codecs |
| **AVI** (RIFF/OpenDML) | MJPEG | PCM s16le (or none) | Pure Blood incl. JPEG through Blood's `image` package |

- **Probing** reads the container directly in Blood: MP4 sample tables (`stsd`/`stts`/`ctts`/
  `stsc`/`stsz`/`stco`/`stss`/`avcC`/`hvcC`/`esds`), Matroska EBML tracks/clusters/blocks
  (including lacing), and AVI RIFF chunks. Sample timestamps are normalized to a zero-based
  presentation timeline.
- **Decoding** uses the pure-Blood `vendor/h264` and `vendor/hevc` decoders (H.264 4:2:0
  8/10-bit, HEVC Main/Main 10), including B-frame reordering, open-GOP RASL handling and MP4
  edit lists; MJPEG uses Blood's pure `image` JPEG decoder. `avcC`/`hvcC` are converted to
  Annex B and length-prefixed samples back/forth in pure Blood (`app/codec_config.blood`).
- **Encoding** uses the pure-Blood `vendor/h264enc` (High profile, B-frames and edit lists) and
  `vendor/hevcenc` (Main/Main 10, 10-bit preserved from 10-bit HEVC sources) encoders, producing
  standard `avc1`/`hvc1` MP4/MOV or Matroska tracks. ffmpeg/VLC/QuickTime decode the generated
  files with standard profiles.
- **Audio** is copied packet-for-packet for AAC sources (no generation loss); PCM audio in AVI
  is copied/trimmed in Blood. AAC waveform decoding uses the pure-Blood `vendor/aac` decoder.
- **Phone video** handles modern Pixel/iPhone recordings: 10-bit HEVC (Main 10), `hvc1`/`hev1`,
  `avc1`/`avc3`, B-frames, edit lists and source rotation metadata. Portrait recordings from a
  phone's `tkhd` matrix are oriented in previews, thumbnails and frame export; stream copy keeps
  the rotation matrix and re-encode rotates the pixels (preserving 10-bit HEVC samples and
  `colr` BT.2020/HLG colour metadata).
- MP4/MOV files with unsupported codecs (VP9/AV1/Opus/MP3 etc.) or fragmented MP4 are rejected
  with a clear error. Matroska files are accepted when they contain H.264/H.265 + AAC.

## What it does

- **Open a file** with the in-app browser (`Open video` button / `Ctrl+O`), by **dragging it onto
  the window** (X11 XDND, including XWayland), or by passing a path: `./blood-split movie.mp4`.
  The browser opens at the source folder (or Home) with clickable path breadcrumbs, back/forward
  history, `Alt+Up`, a live search field (just start typing while the dialog is open), file sizes
  and modified dates, a clickable `Name` / `Size` / `Modified` header that sorts folders first and
  toggles ascending/descending order, video selection, and `Esc` to close / `Enter` to confirm. Opening another file while the current one
  has unsaved edits shows a **Discard unsaved work?** dialog (`Keep editing` / `Discard & open`)
  before replacing cuts, inserted videos, metadata, and settings.
- **Timeline** with a centered part-number header row, proportional part blocks, a switchable
  waveform (peak per-clip motion activity by default, or decoded audio peaks; same rose shade)
  inside each part window, playhead, cut boundaries, recommendation ticks, and a hover cursor
  marker. Click or drag anywhere on the track to move the playhead. A preview frame sits to the
  left of the timeline and follows the cursor while hovering (or the playhead otherwise), with a
  timestamp badge and a background-prefilled filmstrip cache for instant response.
- **Start/end frame previews** for every part (`IN` / `OUT` thumbnails), decoded in-process,
  aspect-preserved and letterboxed, cached per timestamp; they load progressively in small
  batches.
- **Add Cut(s) menu**: a scissors button in the toolbar opens `Add cut here`, `In half`,
  `In thirds`, `Every Ns` (default 10 s), `Scene cuts (n)`, `Pause cuts (n)` and
  `Clear all cuts`. The macros apply only to the active section under the playhead and merge
  with existing cuts instead of replacing them; `Clear all cuts` remains the explicit reset.
  Next to it, **Export Frame** (camera icon) opens a format menu (**PNG**, **JPG**, **WebP**,
  **BMP**) and saves the full-resolution frame at the playhead into the output folder, with the
  containing section's rotation applied to the exported image.
  A gear button next to it slides open a collapsible **Settings drawer** with
  live `Min part` (1-30 s, default 5 s), `Scene threshold` (0.10-0.70, default 0.30),
  `Min pause` (0.2-3.0 s, default 0.5 s), `Interval` (2-60 s, default 10 s) and a two-position
  `Waveform` slider (`Activity` by default or `Audio`). Both waveforms are computed in the
  background; the selected mode finishes first and the other follows after the visible waveform
  is complete. After any edit an **Undo** button with an undo icon appears between **Export Frame**
  and the gear (also `Ctrl+Z`), stepping back through cuts, metadata, rotation, visibility,
  inserted clips and settings.
- **Parts list and Actions menu**: each output section has a numbered card with `IN` / `OUT`
  thumbnails, start/end times, duration, an optional metadata summary and an orientation note
  after rotation. Its `Actions` menu has `Edit metadata…`, `Prepend Video`, `Append Video`,
  `Halve`, `Merge up`, `Merge down` and `Collapse all`, with a separated **Rotate** row at the
  bottom (counter-clockwise / clockwise quarter-turn arrows and `180°`); cut boundaries are also
  removable `Cut … ×` chips. Rotation applies to that output part only, preview thumbnails and
  the timeline preview show the rotated orientation, quarter turns accumulate modulo 360 degrees,
  and rotation is carried across cut edits; quarter turns swap the exported width and height,
  and rotated parts are re-encoded (stream copy cannot rotate coded frames). `Prepend Video` /
  `Append Video` open the in-app browser titled `Prepend Video` / `Append Video` and insert a
  whole video file directly above or below that section as its own numbered export part, with
  its own container family and metadata. Inserted clips show a `CLIP` card with filename and
  duration and have an `Actions` menu with `Edit metadata…`, `Prepend Video`, `Append Video`,
  `Remove video` and the same separated `Rotate` row at the bottom. Each part or inserted clip
  also has an eye button next to `Actions` to hide/show it: hidden parts dim their card and
  timeline block, stay editable, and are skipped by export, so only the shown parts are written
  (their existing part numbers are kept). Visibility follows a section across cut edits and
  inserted clips, and the split button counts only shown parts.
- **Per-section metadata**: `Edit metadata…` opens a dialog for the selected part or inserted
  clip with eleven editable fields: `Title`, `Artist`, `Album`, `Description`, `Comment`, `Date`,
  `Genre`, `Copyright`, `File name`, `Latitude` and `Longitude`. Source tags are read from
  MP4/MOV (`udta/meta/ilst`, QuickTime `©xyz` and `com.apple.quicktime.location.ISO6709` keys)
  and Matroska (`Tags` / `SimpleTag`) files; new sections inherit the source metadata, inserted
  clips inherit their own file's metadata, and saved tags follow a section when cuts are adjusted.
  ISO 6709 location strings such as `+46.4138-94.8137/` are parsed into separate latitude and
  longitude fields in the dialog and formatted back into the compact ISO string when written.
  `File name` overrides the default `<stem>_partNN` output name (keeping the container's
  extension and stripping any directory part), and tags are written into each exported part:
  MP4/MOV `udta/meta/ilst` plus `©xyz`, Matroska `Tags`, or AVI `LIST INFO` chunks. Location is
  included only while **Preserve location** is enabled in Advanced Settings (on by default).
  The card summary shows the saved title (or custom filename / field count). `Clear fields`
  resets the draft, `Cancel` or `Esc` closes without changes, and `Save metadata` applies the
  edits.
- **Automatic recommendations**: on load Blood Split decodes the video in the background and
  runs Blood's own scene and pause detectors, finishing with scene and pause count badges. Rose
  ticks along the upper timeline edge mark pause cuts and amber ticks along the lower edge mark
  scene cuts. Reasonable minimums are enforced: a candidate cut is kept only when it leaves at
  least *Min part* seconds on both sides and the pause lasts at least *Min pause*. The Settings
  drawer sliders tune *Min part*, *Scene threshold*, *Min pause* and *Interval* live, updating
  recommendation counts, ticks and menus immediately.
- **Export panel**: output folder summary with a **Choose output folder** modal (folders-only
  browser with search, breadcrumbs, back/forward history and `Choose folder`; defaults to
  `<name>_parts/` next to the source), a collapsed **Transitions** row, and a collapsed
  **Advanced Settings** row containing **Stream copy**, **Preserve timestamps** and
  **Preserve location** switches.
  The settings body
  scrolls when the expanded rows exceed the panel height, while the split/progress footer
  stays pinned inside the card. While splitting, a live
  progress bar, `Cutting part N of M…` label and a cancel (`×`) icon button replace the split
  button; when done the panel shows `Saved N file(s)` beside a pop-out icon button that opens the output folder
  (`xdg-open`), and the split button again; cancelling shows `Split canceled. No files were written.`
  - **Re-encode** (default): frame-accurate cuts. H.264/H.265 sources are decoded to planar
    YUV and re-encoded in Blood with the same codec (HEVC Main 10 stays 10-bit; H.264 uses the
    pure-Blood High-profile encoder with B-frames and an MP4 edit list); AAC is copied as access
    units. AVI/MJPEG sources stay pure Blood and are re-encoded as JPEG + PCM AVI. Output container
    follows the source family: `.mp4` for MP4/MOV/M4V, `.mkv` for Matroska, `.avi` for AVI.
  - **Preserve timestamps**: carries each part's source file modification timestamp onto
    its exported file after saving (source sections use the main video's date, inserted clips
    use their own file's date). Linux controls modification and access times; birth/creation
    time is assigned by the filesystem and cannot be changed.
  - **Preserve location**: on by default. Parses source recording coordinates (ISO 6709, e.g.
    `+46.4138-94.8137/`) into latitude/longitude metadata and formats them back into MP4/MOV
    `©xyz` user-data atoms or Matroska `RECORDING_LOCATION` tags on export. Turn it off to strip
    GPS/location metadata from every exported part; AVI files have no standard location tag and
    do not carry coordinates.
  - **Stream copy**: copies original video/audio packets and rewrites headers/tables, carrying a
    phone recording's rotation matrix into the output track. AVI/MJPEG
    cuts are exact because every frame is a keyframe. H.264/H.265 stream copy is
    keyframe-aligned: each part starts at a sync sample (the cut snaps forward to the next
    keyframe, or to the last available keyframe if the cut is in the final GOP), so parts form
    a gap-free, non-overlapping partition of the source. Audio packets are copied on the same
    boundary.
  - **Transitions**: a collapsed **Transitions** row (off by default, summary `None`) expands
    to two chips, **Fade in** and **Fade out**, a **Fade direction** row with four arrow
    buttons (**Left** default, **Right**, **Top**, **Bottom**) choosing the source edge that
    leads the transition (fade in reveals from it, fade out retreats toward it), a
    **Duration** slider (0.1-3.0 s, default 0.5 s), and three fade-pattern
    buttons with live swatches: **Gradient** (default), **Checkered**, and **Bars** (alternating
    vertical bars). Fades apply to the beginning and end of every exported part (including
    inserted clips) during re-encode: the frame blends from/to black from the chosen source
    edge through the chosen pattern, and when both fades are on their duration is capped at
    half the part so they never overlap. Active parts mark `fade IN` / `fade OUT`, and the
    timeline draws subtle fade wedges at each part edge. Stream copy cannot alter frames, so
    transitions are marked `Off in Stream copy` and the section explains that Re-encode is
    required.
- **Safety**: the source file is never modified. Stale default `<stem>_part*` files from an
  earlier split in the output folder are removed before a new split (custom-named outputs are
  left alone), and cancelling a split aborts the job and removes partial and already-finished
  outputs so no partial set is left behind.
- **Minimal, native UI**: `pkg/ui` widgets (`ui.kit` buttons, sliders, switch,
  spinner, badges, fields) and `pkg/ui` canvas strokes, styled with a claret/arterial palette;
  the settings drawer uses the vendored `motion` spring. All text uses the bundled **Blood Mono**
  typeface (Light/Regular/Medium/SemiBold/Bold), and app icons are native meshes generated from
  **Blood Icons** artwork (liquid-filled vessels and dipped strokes), registered as app faces and
  vector meshes rather than web assets.

## Screens

All screenshots are 1180×760 captures of the current build.

| Empty state | Open dialog |
| --- | --- |
| ![Empty state](docs/screenshot-empty.png) | ![Open video dialog](docs/screenshot-open.png) |

| Settings drawer closed | Settings drawer open |
| --- | --- |
| ![Settings closed](docs/screenshot-settings-closed.png) | ![Settings open](docs/screenshot-settings-open.png) |

| Add Cut(s) menu | Part Actions menu |
| --- | --- |
| ![Add Cut menu](docs/screenshot-add-menu.png) | ![Part actions menu](docs/screenshot-actions-prepend-append.png) |

| Edit metadata (source tags prefilled) | Edit metadata (per-part edits) |
| --- | --- |
| ![Edit metadata dialog](docs/screenshot-metadata.png) | ![Edit metadata fields](docs/screenshot-metadata-edited.png) |

| Prepend Video | Append Video |
| --- | --- |
| ![Prepend video dialog](docs/screenshot-prepend-video.png) | ![Append video dialog](docs/screenshot-append-video.png) |

| Inserted videos | Inserted clip Actions menu |
| --- | --- |
| ![Inserted videos](docs/screenshot-inserted-videos.png) | ![Inserted clip actions](docs/screenshot-inserted-clip-actions.png) |

| Discard unsaved work | Choose output folder |
| --- | --- |
| ![Discard confirmation](docs/screenshot-discard-confirm.png) | ![Output folder picker](docs/screenshot-folder.png) |

| Transitions off (default) | Fade in + out |
| --- | --- |
| ![Transitions off](docs/screenshot-transitions-off.png) | ![Fade in and out](docs/screenshot-transitions-fades.png) |

| Checkered | Alternating bars |
| --- | --- |
| ![Checkered fade](docs/screenshot-transitions-checkered.png) | ![Bars fade](docs/screenshot-transitions-bars.png) |

| Stream copy (fades off, clear hint) | Splitting progress |
| --- | --- |
| ![Stream copy with transitions note](docs/screenshot-stream-copy.png) | ![Split progress and cancel](docs/screenshot-splitting.png) |

## Detection and preview pipeline (in Blood)

- **Analysis scan** - sequential pure-Blood decode (MJPEG via `image`, H.264/H.265 via `app/pure.blood`),
  with decoded 4:2:0 frames scaled and converted to 128×72 RGBA in Blood, 24 frames or
  ~9 ms per UI turn. Blood converts each frame to luma (`(77R + 150G + 29B) >> 8`) and compares
  it with the previous frame in one pass, producing both a mean absolute difference and the
  fraction of pixels changed by more than 4 luma levels. The analysis decoder closes at EOF.
- **Scene score** - `score = min(1, 2 × MAD / 255)`. Hard cuts score around 0.5-0.8 while
  motion stays below ~0.1. Hits ≥ 0.08 are stored with their score; the *Scene threshold*
  slider (0.10-0.70, default 0.30) filters them at apply time.
- **Pause / repeat-frame detection** - a frame is a hold when at most 0.25% of the 128×72
  pixels changed by more than 4 luma levels. Consecutive holds form a pause `[start, end]`; a
  hold open at EOF closes at the clip duration. Pause candidates are freeze midpoints lasting
  at least *Min pause* (default 0.5 s).
- **Minimums** - candidate cuts from scenes, pauses or fixed intervals are walked left to
  right; a cut is accepted only if it is at least *Min part* after the previous accepted cut
  and at least *Min part* before the end.
- **Thumbnails** - random-access grabs find the first frame with `pts >= t` for `IN` and the
  last frame with `pts < t` for `OUT`; for H.264/H.265 the grab decodes from the preceding
  keyframe in cooperative slices, preserving display-order PTS and asking the codec shim to
  filter to the target frame and scale directly from I420. Blood letterboxes the fitted frame
  onto the card colour and caches uploaded images by `(milliseconds, mode)`. The thumbnail
  decoder closes once the queue drains.
- **Hover preview** - the frame under the timeline cursor is snapped to the source frame grid,
  decoded through a persistent H.264/H.265 preview session that steps forward in GOP order and
  resets to a keyframe on backward jumps, and cached separately with nearest-frame fallback
  while a background filmstrip prefetches the clip after an idle delay. The codec shim skips
  non-target frames and scales the target directly from I420, preview decoding polls without
  the idle wait, and background thumbnail/analysis work pauses while the cursor or exact
  preview work is active, so scrubbing never blocks on a frame decode.
- **Metadata** - MP4/MOV `udta/meta/ilst` boxes (title `©nam`, artist `©ART`, album `©alb`,
  description `desc`, comment `©cmt`, date `©day`, genre `©gen`, copyright `cprt`; each inside a
  `data` atom), QuickTime `©xyz` location atoms and `com.apple.quicktime.location.ISO6709` keys,
  plus Matroska `Tags` / `SimpleTag` names (`TITLE`, `ARTIST`, `ALBUM`, `DESCRIPTION`, `COMMENT`,
  `DATE_RELEASED`, `GENRE`, `COPYRIGHT`, `RECORDING_LOCATION`, with `LOCATION` accepted as an
  alias), are parsed in pure Blood (`app/mp4.blood`, `app/mkv.blood`). Cut edits map each old
  section to its new range by start or midpoint so section metadata follows edits; new sections
  inherit the source tags and inserted clips keep their own file's tags. Outputs write the
  per-part metadata through `mp4_write_with_meta` (`udta/meta/ilst` and `©xyz`),
  `mkv_write_with_meta` (`Tags` / `SimpleTag`), and AVI `LIST INFO` (`INAM`, `IART`, `IPRD`,
  `ISBJ`, `ICMT`, `ICRD`, `IGNR`, `ICOP`). Location is written only while `preserve_location`
  is enabled (default true). A non-empty `File name` selects the output basename in the chosen
  folder; the extension still follows the part's container.
- **Splitting** - jobs are stepped from the UI loop (~14 ms of work per turn, then input is
  polled again) so progress updates and the cancel icon button stay responsive. Jobs write the output
  file only when muxing succeeds; cancelling closes codec handles and removes any finished
  parts.

The only external program the app ever launches is `xdg-open` for the output-folder pop-out button.

## Build and dependencies

Requirements:

- Blood 0.0.30 (`~/.blood/bin/blood`; installed with
  `curl -fsSL https://blood-lang.org/install.sh | sh`).
- Clang 19+ (C23), a Vulkan driver, `wgpu-native` v29, and development packages for Wayland,
  XCB, xkbcommon, FreeType, HarfBuzz, Fontconfig and D-Bus (same as Blood's native `ui`
  package plus the tray host).
- **No codec development packages or external codec libraries are needed.** H.264, HEVC,
  AAC and MP4 support live in vendored pure-Blood packages under `vendor/` (from the
  MIT-licensed smear project); `scripts/blood-clang` only adds the UI/wgpu include and
  library paths.

Build from the repository root:

```sh
bash scripts/blood.sh build blood_split.main -o blood-split
./blood-split                    # or ./blood-split movie.mp4
```

The root `blood-split` binary is intentionally tracked in git; `.gitignore` ignores only
older/misnamed outputs, build/bench temp files, and scratch `.blood` files.

`scripts/blood.sh` resolves Blood from `BLOOD`, `PATH`, `~/.blood/bin/blood`, then
`~/.blood/default/blood` (a symlink to the active toolchain), and resolves Clang from
`BLOOD_CC`, `scripts/blood-clang`, `PATH`, then `~/.local/llvm-18`. The workspace pins
Blood `0.0.30`. `scripts/build.sh` builds through that wrapper. `scripts/blood-version.sh`
(`show`, `check`, `sync`) reports, verifies or updates all current-version references from
the `workspace.blood` toolchain pin; `sync` refreshes `package.lock` via official
`blood pkg update`.

Desktop icon and tray integration:

```sh
./scripts/install-desktop.sh       # after building ./blood-split
```

This installs the generated hicolor PNG/SVG icon set and a `blood-split.desktop` launcher under
`~/.local/share` (or `$XDG_DATA_HOME`), and sets a GVfs `metadata::custom-icon` on the executable
when `gio` is available. The running window sets X11 `_NET_WM_ICON` from the same embedded icon,
and a StatusNotifierItem tray icon (Show Blood Split / Quit) is registered on the session bus.
A bare ELF binary has no portable embedded file-manager icon, so the launcher and icon-theme
files are what desktop panels and file managers use; install them to get the droplet icon in
Activities, the dock and file manager launchers.

Checks, tests and evidence:

```sh
./scripts/verify.sh             # static scan + vendor check + lint + check + test + build + ldd checks
npm run vendor:check            # verify vendored packages against pinned upstream + patches/inventory
./scripts/refresh-vendor.sh --source /path/to/blood   # refresh first-party vendor packages + patches
npm run blood:lint              # blocking correctness/dead-code/anti-slop gate + advisory summary
npm run blood:lint:debt         # debt report; fails if counts grow beyond tools/blood-lint/debt.json
npm run blood:lint:update-debt  # refresh debt.json after a reviewed cleanup
npm run lint                    # alias for blood:lint
npm run test:lint-rules         # anti-slop linter unit tests
npm run test:lint-policy        # lint policy, waiver and debt baseline tests
npm run test:vendor             # vendor patch/check drift tests
npm run blood:check             # bash scripts/blood.sh check blood_split
npm run blood:test              # bash scripts/blood.sh test blood_split
npm run check                   # version/vendor/lint/debt checks + tests + check + test + build
```

`blood-lint.json` is generated minimal config from `tools/blood-lint/policy.json`: it enables the
built-in Blood lexicon rules and keeps `allow` empty. `tools/blood-lint/` runs
`blood lint --dead --json blood_split` and source-level anti-slop checks over owned files
(no typographic dashes, vague `shape`/`slop` symbols, debug printing in product code, or
unexplained `@overflow(wrap)`). Vendored packages under `vendor/` and local caches are
excluded from the source rules. Blocking correctness, dead code and custom anti-slop rules fail
the gate; style/API-shape rules listed in `policy.json` report in the advisory lane with counts
and debt deltas without failing by default (current baseline: 19 advisory findings across
`bool_param_flag`, `enum_none_variant`, `forwarding_twin`, `too_many_params`). There are no
waivers today. Review `policy.json` entries and the review date on every Blood toolchain upgrade,
do not add flat `allow` entries, and see [`tools/blood-lint/README.md`](tools/blood-lint/README.md)
and [`docs/LINT_DEBT.md`](docs/LINT_DEBT.md) for the policy model and scheduled debt pass.
The lint gate also scans the whole workspace for scratch `.blood` files (`*_tmp.blood`,
`*.tmp.blood`, `*.orig.blood`, and similar names): Blood package discovery compiles every
non-test `.blood` file in a package, so a temporary benchmark left in `app/` or `vendor/`
would be treated as product code. Keep throwaway benchmarks outside the workspace (for
example under `/tmp/opencode`) and copy only reviewed code back into the package.

Tests cover:
- pure cut planning/formatting, metadata field editing/filename override, inserted clip
  ordering, fade planning/blending, undo snapshots, and luma-diff scene/hold classification;
- the pure-Blood AVI/MJPEG/PCM pipeline (probe, decode, grabs, copy + re-encode split);
- the pure-Blood MP4 parser/writer and Matroska parser/writer on H.264/H.265 + AAC fixtures,
  including metadata tag round-trips;
- the full media layer on MP4/MKV: probe, decode with B-frame reordering, thumbnails, stream
  copy and re-encode splits for H.264 and H.265 with AAC, plus per-part metadata written to
  AVI, MP4 and MKV outputs;
- pure-Blood codec coverage: H.264/HEVC decode (including HEVC Main 10 phone video with
  re-encode preserving 10-bit), pure-Blood AAC waveform decode, and source rotation metadata
  (preview/thumbnail orientation, copied rotation matrix and pixel-rotating re-encode).

Fixtures live in `app/testdata/`: `sample.avi` (MJPEG/PCM), `sample_h264.mp4`,
`sample_h265.mp4`, `sample_h264.mkv`, `sample_h265.mkv` (640×360, 30 fps, 6 s, keyframe every
second, AAC mono), `sample_h265_10bit.mp4` (640×360 Main 10, 2 s) and `sample_rotated.mp4`
(320×180 H.264 with a 90° `tkhd` rotation matrix).

No-FFmpeg and no-external-codec confirmation:

```sh
ldd ./blood-split | grep -E 'libav|libsw|openh264|x264|x265|de265|fdk-aac'    # no matches
env -i HOME="$HOME" DISPLAY=:1 XAUTHORITY="$XAUTHORITY" PATH=/tmp/empty-dir ./blood-split movie.mp4
```

With `PATH` pointing at an empty directory (no `ffmpeg`/`ffprobe`), the app loads, analyzes,
previews and splits MP4/MKV/AVI using only Blood code.

## Using it

1. Drop a video anywhere on the window, click the folder / **Open video** button (`Ctrl+O`), or
   start the binary with a path. While the dialog is open, just start typing to filter the
   current folder; navigation uses back/forward history, `Alt+Up` and clickable path breadcrumbs
   (folder changes clear the filter). Click `Name`, `Size` or `Modified` in the list header to sort
   the current folder, and click the active header again to reverse the order. `Esc` closes the
   file dialog.
2. Watch the detection badge progress; when finished it shows scene and pause counts and places
   recommendation ticks on the timeline.
3. Open **Add Cut(s)** to pick a macro for the active section or **Add cut here** at the playhead, drag on the timeline
   to scrub, click a `Cut … ×` chip to remove that boundary, or use a part's **Actions** menu to
   edit metadata, rotate the part (counter-clockwise / clockwise quarter-turn arrows or
   `180°`), prepend/append another video, halve, merge with a neighbor, or collapse all parts.
   The `PARTS` list shows each part's start (`IN`)
   and end (`OUT`) frame plus times and metadata summary, and inserted videos show their filename
   and duration. Click the eye button next to a part's `Actions` button to hide or show it;
   hidden parts dim on their card and timeline block and are skipped when exporting.
4. Open the gear **Settings** drawer next to **Add Cut(s)** to tune **Min part**, **Scene
   threshold**, **Min pause**, **Interval**, or the **Waveform** mode (`Activity` / `Audio`);
   recommendation counts and ticks update immediately.
5. Pick the output folder (click the output folder path), expand **Advanced
   Settings** to toggle **Stream copy**, **Preserve timestamps** or **Preserve location**,
   optionally expand **Transitions** to add fade in/out
   with a direction, duration and pattern, then press **Split into N parts**. Progress and a cancel (`×`)
   icon button replace the button while the job runs; when done, the pop-out button
   beside `Saved N file(s)` opens the results in the file manager. Part cards update with any saved
   metadata title or custom file name.
6. To change tags or the output filename for one part, open its **Actions** menu and choose
   **Edit metadata…**, edit the fields, and press **Save metadata**. Repeat for other parts or
   inserted clips.

## Demo film

The video at the top is a 29-second, 1920×1080 @ 30 fps Bloodshot film written in Blood and
rendered with the Bloodshot 0.0.23 toolchain, including its original 120 BPM score:

- `docs/demo.mp4` - full H.264/AAC demo film (1080p, 8.2 MB).
- `docs/demo.gif` - inline 800×450 animated preview used in this README.
- `docs/demo-poster.png` - 1080p poster frame.
- `marketing/blood_split_demo/` - film source (`main.blood`) plus bundled Blood Mono faces and
  rounded UI screenshot assets. To rebuild it, copy the folder into a Bloodshot checkout under
  `src/examples/studies/blood_split_demo`, then from that checkout run:

```sh
./scripts/bloodshot build blood_split_demo
./scripts/bloodshot verify blood_split_demo
./scripts/bloodshot render blood_split_demo target/blood_split_demo.mp4 \
  --fps 30 --size 1920x1080 --scale 2 --shutter-samples 1 --shutter-deg 0 --crf 18
```

`verify` reports `CLEAN (870 frames, 0 findings)`. The demo film is separate from the app binary:
Bloodshot uses its own renderer and FFmpeg encoder tooling, while Blood Split itself remains
FFmpeg-free.

## Layout

```
app/
  main.blood          entry point, Blood-side detectors, split job pump, loading, thumbnails
  logic.blood         message handler for macros/cuts/sliders/dialog, metadata modal + file browser
  ui.blood            all draw code: timeline canvas, part cards, export panel, modals, metadata
  media.blood         media dispatcher: AVI/MP4/MKV open, decode, grabs, split jobs, tags muxing
  mp4.blood           pure-Blood MP4 (ISO BMFF) parser/writer incl. udta/meta/ilst tags
  mkv.blood           pure-Blood Matroska/EBML parser/writer incl. Tags/SimpleTag metadata
  codec_config.blood  pure-Blood avcC/hvcC/Annex B/length-prefixed bitstream helpers
  pure.blood          pure-Blood codec layer: H.264/HEVC decode, encode, YUV/RGBA, audio
  model.blood         state types, palette, metadata model, cut/fade/insert planning, formatting
  fonts.blood         finds and binds the bundled Blood Mono faces
  icons.blood         native Blood Icons triangle-mesh renderer
  icon_art.blood      generated Blood Icons meshes (tools/gen-icons.mjs)
  bench.blood         optional benchmark tracing and --bench-open memory probe
  tests               model_tests.blood, media_tests.blood, mp4_tests.blood, mkv_tests.blood,
                      optimization_tests.blood
  testdata/           AVI MJPEG/PCM + H.264/H.265 MP4/MKV fixtures
assets/fonts/         bundled Blood Mono static faces + MIT license
assets/licenses/      Blood Icons MIT license and Lucide/Feather notices
assets/icons/hicolor/ generated Blood Split app icon (PNG sizes + scalable SVG)
marketing/blood_split_demo/  Bloodshot demo film source + assets (rendered to docs/demo.mp4)
tools/gen-icons.mjs   regenerates app/icon_art.blood from Blood Icons art rows
tools/gen-app-icon.py generates assets/icons/hicolor and app/host_icons_data.h
app/host_icons.blood  Blood FFI declarations for the Linux desktop icon and tray host
app/host_icons.c      X11 _NET_WM_ICON and StatusNotifierItem tray icon
scripts/blood.sh         Blood toolchain wrapper (BLOOD, BLOOD_CC, PATH and ~/.blood discovery)
scripts/blood-clang      clang wrapper adding wgpu/UI include/lib/RPATH paths
scripts/build.sh         blood build
scripts/install-desktop.sh  install icon theme files, .desktop launcher and custom binary icon
scripts/verify.sh        scan + vendor/lint/check/test/build + ldd/RPATH/literal checks
scripts/refresh-vendor.sh  refresh or --check first-party vendored packages from pinned Blood + patches
tools/blood-lint/        Blood dead-code + repository anti-slop + scratch-file lint runner
tests/anti-slop.test.mjs linter unit tests (including scratch .blood file guard)
tests/lint-policy.test.mjs lint policy, waiver and debt baseline tests
docs/LINT_DEBT.md        lint debt inventory, priorities, cadence and upgrade review plan
tests/vendor.test.mjs    vendor manifest, drift-detection and patch-apply tests
blood-lint.json          generated minimal Blood built-in linter config (lexicon, allow: [])
tools/blood-lint/policy.json justified advisory/waiver policy metadata
tools/blood-lint/debt.json   per-rule debt baseline and ownership inventory
vendor/                  first-party packages copied from Blood v0.0.30 (ui, motion, tokens, ...)
                         plus pure-Blood media libraries from smear (mp4, h264, h264enc, hevc,
                         hevcenc, aac) under the smear MIT license
vendor/VENDOR.md         vendored package inventory, patch layout, refresh workflow and rationale
vendor/manifest.json     machine-readable vendored package manifest (origin, pin, license, patches, use)
vendor/patches/          explicit local patches (blood-ui/*.patch, smear-media/*/*.patch)
vendor/third-party.sha256  SHA-256 inventory for third-party smear packages and notices
docs/                    screenshots + demo.mp4 / demo.gif / demo-poster.png + codec-benchmark.md
```

### Vendored `ui` changes

The `ui` package under `vendor/` is Blood v0.0.30 `pkg/ui` with small documented patches; the
patches live in `vendor/patches/blood-ui/*.patch` and the full package inventory, refresh workflow
and patch layout are documented in [`vendor/VENDOR.md`](vendor/VENDOR.md) and
[`vendor/manifest.json`](vendor/manifest.json). The vendored `motion` package is used unpatched
for the settings drawer spring:

- `linux/shell_linux.h`, `linux/x11_linux.c`, `linux/shell_linux.c`, `host/abi.blood`,
  `window/shell.blood`: X11 **XDND v5 file drops** (`text/uri-list` → `Window.take_drop_path`,
  plus host-handle helpers `ui.take_dropped_path`, `ui.upload_image_at`, `ui.release_image_at`).
- `linux/shell_linux.c`: prefer X11/XWayland when `DISPLAY` is set so file drops work on
  Wayland desktops with XWayland (`BLOOD_UI_WAYLAND=1` forces native Wayland; file drops there
  are not implemented).
- `window/run.blood`: `ui.run_with_pump`, a standard host-measured event loop with a per-turn
  hook so the app can pump decode/encode jobs and upload thumbnails through the window's host
  handle while keeping native text measurement; accepts a per-turn wait callback so active
  preview/thumbnail/analysis work can poll without the 16 ms idle sleep; returns `ui.Cmds`
  effects from `on` so `cmds.focus` and other commands run between frames.
- `linux/text_linux.c`, `linux/wgpu_linux.c`, `window/shell.blood`: Linux `Window.font` may also
  rebind built-in face slots `0..6` (not only `FACE_USER`+), so the app can install Blood Mono
  over the regular/medium/semibold/bold/mono slots and have `ui.kit` widgets inherit it.
- `kit/button.blood`: button labels use `FACE_SEMIBOLD` instead of `FACE_MEDIUM` so button text
  stands out more clearly from regular UI text.
- `style.blood`, `slab/field.blood`: optional `Style.selection_ink` override so text-field
  selection matches the app's accent palette instead of the engine's default highlight blue.
- `ui_icons.h`: registers the `arrow.up.right.square` symbol (`↗`) used by the Open folder button.

Vendored first-party packages keep their upstream `package.blood` unchanged except that `ui`'s
`test_deps` are removed (tests are not vendored). Third-party smear packages carry their local
`package.blood` adaptations and source patches explicitly under `vendor/patches/smear-media/`.
`./scripts/refresh-vendor.sh --check` verifies first-party packages against pinned Blood source
plus the patch files and checks third-party packages against `vendor/third-party.sha256`; it runs
in `./scripts/verify.sh` and `npm run check`.

### Fonts, icons and licenses

- **Blood Mono** (`assets/fonts/`, MIT): static Light/Regular/Medium/SemiBold/Bold instances
  generated from the upstream variable font by decocereus (https://bloodcode.dev/mono/). Keep
  `assets/fonts/LICENSE-Blood-Mono.txt` with copies (also copied for the demo film under
  `marketing/blood_split_demo/assets/fonts/`).
- **Blood Icons** (`app/icon_art.blood`, MIT; derived from Lucide, ISC/MIT): selected icon rows
  from decocereus's Blood Icons (https://bloodcode.dev/icons/) are flattened, clipped and
  triangulated offline by `tools/gen-icons.mjs`. Keep `assets/licenses/BLOOD-ICONS-LICENSE.txt`
  and `assets/licenses/BLOOD-ICONS-NOTICE.txt` with copies.

### Vendored media libraries and licenses

Blood Split no longer links FFmpeg or any external codec library. The pure-Blood media engines
under `vendor/` come from the MIT-licensed [smear](https://github.com/alecharmon/smear)
project:

- `vendor/mp4` - ISO BMFF / MP4 / MOV parser, sample tables, edit lists and writer helpers
- `vendor/h264`, `vendor/h264enc` - H.264 decoder and high-profile encoder
- `vendor/hevc`, `vendor/hevcenc` - HEVC Main / Main 10 decoder and encoder
- `vendor/aac` - AAC-LC decoder (waveform/audio validation) and encoder building blocks

Keep `vendor/SMEAR-LICENSE.txt` and `vendor/SMEAR-THIRD-PARTY-NOTICES.md` with copies. The smear
snapshot is pinned by hashes in `vendor/third-party.sha256`; its local package-manifest and source
changes are recorded in `vendor/patches/smear-media/` and described in
[`vendor/VENDOR.md`](vendor/VENDOR.md) and [`vendor/manifest.json`](vendor/manifest.json).
`vendor/h264enc/final/film.blood` carries one defensive bounds check in lookahead motion tracing
to avoid out-of-range reads on strongly changing frames. As with any H.264/HEVC implementation,
codec patent licensing is separate from copyright; review it before redistributing binaries.

The old external-codec path and the pure-Blood replacement were measured on the same clips;
see [`docs/codec-benchmark.md`](docs/codec-benchmark.md).
