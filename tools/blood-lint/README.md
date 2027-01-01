# Blood lint policy and anti-slop gate

`node tools/blood-lint/cli.mjs` (also `npm run blood:lint`) is the Blood Split lint gate.

## Blocking vs advisory

- Blocking gate: compiler/check diagnostics (`check_error`), dead code (`dead_code`), custom anti-slop rules, and built-in Blood rules not classified advisory or waived. Any blocking finding exits nonzero.
- Advisory lane: style, API-shape and performance advice listed in `tools/blood-lint/policy.json`. These findings report separately with counts and debt deltas and exit zero by default; `--advisory` prints individual details and `--advisory-fail` promotes them to blocking when explicitly requested.
- Flat `blood-lint.json` `allow` lists are retired (the key stays `[]`). Findings cannot be silently hidden by an allow list; tolerated existing findings stay visible in the waiver lane with `max_count` and review metadata.

## Waiver lane

No waiver entries are active in this repository. If existing correctness debt ever needs to be tolerated temporarily, add a `waivers` entry with reason, owner, priority, scope, `max_count`, and review trigger; do not use `blood-lint.json` `allow`.

## Policy file

JSON has no comments, so all suppression and advisory justification lives in `tools/blood-lint/policy.json`. Every advisory or waiver entry requires `reason`, `owner`, `priority` (P0-P3), `fix`, and a review trigger (`review_each_upgrade: true`, optional `review_by_version`, optional `review_by` date). Waivers additionally require `scope` and `max_count`. The top-level `review.reviewed_for_version` must match the canonical toolchain pin in `workspace.blood` and `review.review_by` must not be in the past. Policy validation also checks that `blood-lint.json` exactly matches `blood_lint_config` from `policy.json` with `allow: []`, and rejects reserved blocking rules, unknown rule codes, missing reasons and stale review metadata.

`blood-lint.json` is the generated minimal config from `policy.json` (`allow` is always `[]`); advisory rules stay enabled in Blood output so the wrapper can report them with counts and baseline deltas instead of hiding them.

## Debt baseline and report

`tools/blood-lint/debt.json` records the current per-rule counts, lane, severity, owner, priority, recommended fix and review cadence. Current baseline: 19 advisory findings (0 blocking, 0 waived, 19 advisory). See `docs/LINT_DEBT.md` for the prioritized debt pass plan.

```sh
npm run blood:lint                  # blocking gate + advisory summary (exit 0 when blocking lane is clean)
npm run blood:lint -- --json        # machine-readable findings, counts and policy lanes
npm run blood:lint -- --advisory    # also print individual waived and advisory findings
npm run blood:lint:debt                    # debt report; fails when any rule or total grows beyond baseline
npm run blood:lint:update-debt                  # refresh debt.json after a reviewed cleanup
npm run blood:lint -- --policy      # validate policy.json, blood-lint.json sync and review metadata
```

`--debt` has a ratchet: new or growing findings fail until fixed or until the baseline is explicitly refreshed after review. `--update-debt` rewrites `debt.json` for the current canonical Blood version.

## Upgrade review step

On every Blood toolchain bump: review every advisory and waiver entry (reason still true, `max_count` still needed, priority/fix still useful), update `review.reviewed_for_version` and `review.review_by`, run `scripts/blood-version.sh check`, fix or reclassify findings, then refresh `debt.json` only after that review and run ./scripts/verify.sh or npm run check. Do not carry allow entries indefinitely. See `docs/LINT_DEBT.md` for the scheduled debt pass.

## Built-in lint details

The wrapper runs built-in `blood lint --dead --json` over the `blood_split` package plus the repository source-level anti-slop rules. Dead definitions are blocking `dead_code` findings with file and line locations; test-only definitions classified by Blood are not failed as dead code.

Blood 0.0.30 emits lint JSON schema version 1 (`findings` plus `dead.dead`). When a check fails, the same JSON carries blocking `diagnostics`; the wrapper normalizes each diagnostic to a `check_error` finding so compiler failures cannot pass the lint gate.

## Custom rules

- `no_typographic_dash`: reject en and em dashes in owned text. Use ASCII hyphens or punctuation.
- `no_shape_in_symbol_names`: reject `shape` and `slop` in declared Blood symbol names.
- `no_debug_output_in_product`: reject `dbg(...)` and `std.os.print/eprint(...)` outside `*_tests.blood`.
- `require_overflow_wrap_reason`: every `@overflow(wrap)` needs a nearby `// Reason: ...` comment.
- `no_scratch_blood_files`: reject scratch/temporary `.blood` files such as `*_tmp.blood`, `*.tmp.blood` and `*.orig.blood` anywhere in the workspace (including `vendor/`). Blood package discovery would compile them as package code; keep throwaway benchmarks outside the package tree, for example under `/tmp/opencode`.

Custom source rules are token/line-level and always blocking. Semantic type, ownership, effect, dead-code and naming checks stay in the pinned Blood compiler's `blood lint`. The wrapper enables its `--dead` analysis and turns dead definitions into blocking findings.

## Validation gate

./scripts/verify.sh or npm run check runs the lint gate, debt baseline report, lint policy tests and the repository's existing anti-slop, version, vendor and Blood check/test/build gates.
