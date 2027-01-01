# Vendored packages

`vendor/` is a maintained, pinned artifact, not a scratch copy. Blood Split vendors two groups of
pure-Blood packages:

1. **First-party Blood packages** copied from Blood `v0.0.30`
   (`c28f09053cb2fdabfd3bd6ee6aa8222ad3614309`): `abi`, `color`, `gpu`, `motion`, `ui`, `ui_app`,
   `ui_authority`, `ui_doc`, `ui_handoff`, `ui_render_plan`, `ui_tokens`.
2. **Third-party smear media packages** under the smear MIT license: `aac`, `h264`, `h264enc`,
   `hevc`, `hevcenc`, `mp4`, plus `SMEAR-LICENSE.txt` and `SMEAR-THIRD-PARTY-NOTICES.md`.

Machine-readable inventory: [`manifest.json`](manifest.json). Explicit local patches:
[`patches/`](patches/). Third-party content hashes: [`third-party.sha256`](third-party.sha256).

## First-party packages (Blood v0.0.30)

Source: <https://github.com/anomalyco/blood.git>, tag `v0.0.30`, commit
`c28f09053cb2fdabfd3bd6ee6aa8222ad3614309`. License: MIT (`vendor/BLOOD-LICENSE.txt`).

Files are copied from `pkg/<name>` with tests omitted (`*_tests.blood`, `*_test.blood`, and
`pkg/abi/export_tests`). `pkg/ui` also omits the separate packages/directories `android`, `app`,
`authority`, `desktop`, `doc`, `examples`, `handoff`, `render_plan`, `terminal`, `tokens`, and
`web`; the split UI packages are vendored separately below.

| Package | Vendor path | Patch status | Direct app / workspace use |
| --- | --- | --- | --- |
| `abi` | `vendor/abi` | unpatched | dependency of `ui` |
| `color` | `vendor/color` | unpatched | dependency of `ui` and `ui.render_plan` |
| `gpu` | `vendor/gpu` | unpatched | dependency of `ui` and `ui.render_plan` |
| `motion` | `vendor/motion` | unpatched | `app/ui.blood` (`motion.GLIDE`); dependency of `ui` |
| `ui` | `vendor/ui` | patched (7 patches) | `app/fonts.blood`, `app/icons.blood`, `app/logic.blood`, `app/main.blood`, `app/model.blood`, `app/ui.blood`; `app/package.blood` |
| `ui_app` | `vendor/ui_app` | unpatched | workspace member only; no current app import (`ui.app` namespace) |
| `ui_authority` | `vendor/ui_authority` | unpatched | dependency of `ui` (`ui.authority`) |
| `ui_doc` | `vendor/ui_doc` | unpatched | dependency of `ui` (`ui.doc`) |
| `ui_handoff` | `vendor/ui_handoff` | unpatched | dependency of `ui` (`ui.handoff`) |
| `ui_render_plan` | `vendor/ui_render_plan` | unpatched | dependency of `ui` (`ui.render_plan`) |
| `ui_tokens` | `vendor/ui_tokens` | unpatched | `app/main.blood` (`ui.tokens.Theme.Dark`), `app/package.blood`; dependency of `ui` and `ui.app` |

`app/package.blood` directly depends on `ui`, `ui.tokens`, `motion`, and the six smear packages;
the remaining first-party packages are transitive workspace dependencies of the patched `ui`
package.

### `vendor/ui` local patches

Patches are unified diffs rooted at the clean `pkg/ui` directory (`a/...`, `b/...`). Apply them in
lexical order with `patch -p1` or `git apply` from a clean `pkg/ui` tree:

- `patches/blood-ui/01-package-test-deps.patch`: removes `test_deps` from `package.blood` because
  tests are not vendored.
- `patches/blood-ui/02-xdnd-file-drops.patch`: X11 XDND v5 `text/uri-list` file drops
  (`linux/shell_linux.h`, `linux/x11_linux.c`, `linux/shell_linux.c`) plus host ABI and helpers
  (`host/abi.blood` `take_drop`, `window/shell.blood` `ui.take_dropped_path`,
  `ui.upload_image_at`, `ui.release_image_at`, `Window.take_drop_path`).
- `patches/blood-ui/03-font-face-rebinding.patch`: allows Linux `Window.font` to rebind built-in
  face slots `0..6` (`linux/text_linux.c`, `linux/wgpu_linux.c`, doc update in
  `window/shell.blood`).
- `patches/blood-ui/04-run-with-pump.patch`: adds `ui.run_with_pump`, a host-measured event loop
  with per-turn hook and wait callback, and explicit `ui.engine` qualification of host-step
  helpers in `window/run.blood`.
- `patches/blood-ui/05-button-semibold.patch`: button labels use `FACE_SEMIBOLD` instead of
  `FACE_MEDIUM` (`kit/button.blood`).
- `patches/blood-ui/06-selection-ink.patch`: optional `Style.selection_ink` override
  (`style.blood`, `slab/field.blood`).
- `patches/blood-ui/07-icon-arrow.patch`: registers `arrow.up.right.square` in `ui_icons.h`.

`vendor/ui` also includes upstream `AGENTS.md`, `README.md`, and test C helpers exactly as shipped
by Blood v0.0.30; only the patches above differ from upstream.

## Third-party smear packages

Source: <https://github.com/alecharmon/smear> (MIT). Existing attribution is preserved in
`SMEAR-LICENSE.txt` (Copyright (c) 2026 smear contributors) and
`SMEAR-THIRD-PARTY-NOTICES.md` (Opus/RFC 6716, WebP/RFC 6386, Unicode, AV1/AOM notices; the
vendored files are the pure-Blood media codecs, not RFC or patent licenses themselves). Codec patent
licensing is separate from copyright as noted in `README.md`.

The vendor snapshot's source files matched a local smear checkout at commit
`0f0729894727d9a28d2c81bdee081d8c59e1f8c5` when vendored. The upstream README/notices do not pin
a tag or commit, so this is recorded as a **vendored snapshot** with an observed commit; explicitly
pin an upstream tag/commit on the next smear update.

| Package | Vendor path | Local changes | App use |
| --- | --- | --- | --- |
| `aac` | `vendor/aac` | `package-manifest.patch`; adds `raw.blood` (`aac.RawPlayer`) via `raw-player.patch` | `app/media.blood` (`aac.RawPlayer`) |
| `h264` | `vendor/h264` | `package-manifest.patch` | `app/pure.blood` (`h264.Video`, `Crew`, `Units`, `Options`, `Bad`, `Frame`) |
| `h264enc` | `vendor/h264enc` | `package-manifest.patch`; defensive bounds check in `final/film.blood` via `film-bounds.patch` | `app/pure.blood` (`h264enc.Studio`, `Film`, `Shape`, `Aim`, `Bad`, `Colour`, `DELAY`, `Still`, `film_box`) |
| `hevc` | `vendor/hevc` | `package-manifest.patch`; adds `Units.of_parts` via `units-of-parts.patch` | `app/pure.blood` (`hevc.Video`, `Crew`, `Units`, `Options`, `Bad`, `Frame`) |
| `hevcenc` | `vendor/hevcenc` | `package-manifest.patch` | `app/pure.blood` (`hevcenc.Crew`, `Encoder`, `Shape`, `Options`, `Bad`, `Colour`, `MOST_WAITING`, `setup_box`) |
| `mp4` | `vendor/mp4` | `package-manifest.patch` | `app/pure.blood` (`mp4.Movie`, `Part`, `VIDEO`, `TIME_LIMIT`, `count`, `Bad`) and codec package dependencies |

Local third-party changes are documented as patches under `patches/smear-media/<package>/` and
are applied relative to the clean package directory (`libs/<package>` in smear). Every file in the
six third-party package directories plus `SMEAR-LICENSE.txt` and `SMEAR-THIRD-PARTY-NOTICES.md`
is pinned by SHA-256 in `third-party.sha256`. `app/mp4.blood` is Blood Split's own container writer
and does not import the vendored `mp4` namespace in `app/media.blood`.

## Refresh and verification

`scripts/refresh-vendor.sh` is the single maintenance entry point:

```sh
./scripts/refresh-vendor.sh --check                    # non-mutating verification
./scripts/refresh-vendor.sh --check --source /path/to/blood
./scripts/refresh-vendor.sh --source /path/to/blood    # refresh first-party packages + patches
```

- The version is read from `.blood-version` when present, otherwise from the `toolchain` pin in
  `workspace.blood` (currently `0.0.30`). The manifest tag must match the pin.
- With no `--source`/`BLOOD_SOURCE`, the script uses a cached Blood source checkout in
  `$BLOOD_VENDOR_CACHE` (default `${XDG_CACHE_HOME:-$HOME/.cache}/blood-split/vendor`), downloading
  `https://github.com/anomalyco/blood/archive/refs/tags/v<version>.tar.gz` into the cache only
  when necessary. `BLOOD_OFFLINE=1` refuses downloads and reports how to supply a source or cache
  tarball.
- `--check` builds the expected first-party tree in a temporary directory from upstream source
  plus `patches/blood-<package>/*.patch`, then diffs every package against `vendor/` and fails
  with an actionable diff. It also checks `third-party.sha256` for modified, missing, or extra
  third-party files.
- Refresh mode verifies third-party integrity first, rebuilds each first-party package from the
  source tree and explicit patches, and leaves unchanged packages untouched. It never rewrites
  third-party files or patches automatically.

`--check` runs in `scripts/verify.sh` and `npm run vendor:check` (part of `npm run check`).

To update the smear snapshot intentionally: check out the desired smear commit, copy the wanted
package source files, apply or update the explicit patches in `patches/smear-media/<package>/`,
update `manifest.json`, and regenerate `third-party.sha256` with sorted `sha256sum` entries for
`vendor/{aac,h264,h264enc,hevc,hevcenc,mp4}` plus the two SMEAR notice files. Do not hand-edit
`third-party.sha256` without recording the upstream pin.

## Why the UI stack stays vendored

The full UI stack remains vendored rather than switching unpatched packages (`motion`, `abi`,
`color`, `gpu`, `ui_tokens`, `ui_authority`, `ui_doc`, `ui_handoff`, `ui_render_plan`, `ui_app`)
to `.Blood` dependencies:

- `vendor/ui` is patched and its `package.blood` depends on the sibling packages by name. Keeping
  them as workspace members resolves every UI dependency locally at the exact same `v0.0.30` pin
  with no grants, package-lock churn, cache state, or network fetch needed for build/test.
- Switching only some transitive packages to `.Blood` would split one pinned dependency graph
  between workspace members and compiler-tag fetches, require updating `ui/package.blood` (which
  would add a local patch beyond the documented UI changes), and still leave `ui` itself vendored
  and patched. It would not remove the need to maintain `vendor/ui` or its patches.
- `ui_app` is currently an unused workspace member; it is documented as such in `manifest.json`.
  It can be removed later if no multi-window runner is needed, but it is unpatched and harmless
  to keep while the rest of the UI stack remains a pinned workspace unit.
- The third-party smear packages are pure Blood code and cannot come from Blood's official `.Blood`
  release; they remain vendored with hashed inventory.
