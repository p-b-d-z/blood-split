# Blood lint and anti-slop gate

`node tools/blood-lint/cli.mjs` (also `npm run blood:lint` / `npm run lint`) is the repository lint gate.

It runs:

1. Built-in `blood lint --dead --json blood_split` over the owned application package. Dead definitions (`report.dead.dead`) are reported as `dead_code` errors with file and line locations.
2. Source-level anti-slop rules from `rules.mjs` over repository-owned text files. Vendored packages under `vendor/`, local dependency caches under `.deps/`, and `node_modules` are not owned source and are skipped.

Blood 0.0.26 emits lint JSON schema version 1 (`findings` plus `dead.dead`). When a check fails, the same JSON carries blocking `diagnostics`; the wrapper normalizes each diagnostic to a `check_error` finding so compiler failures cannot pass the lint gate.

`blood-lint.json` configures Blood's built-in linter:

```json
{
  "lexicon": true,
  "allow": ["needless_clone", "clone_in_loop", "swappable_str_params", "redundant_self_copy"]
}
```

`lexicon` turns on the Blood naming rules in project paths. The allow list keeps the advice-only clone/borrow style rules from being reported as project findings.

## Custom rules

- `no_typographic_dash`: reject en and em dashes in owned text. Use ASCII hyphens or punctuation.
- `no_shape_in_symbol_names`: reject `shape` and `slop` in declared Blood symbol names.
- `no_debug_output_in_product`: reject `dbg(...)` and `std.os.print/eprint(...)` outside `*_tests.blood`.
- `require_overflow_wrap_reason`: every `@overflow(wrap)` needs a nearby `// Reason: ...` comment.

Source rules are deliberately token/line-level. Semantic type, ownership, effect, dead-code, and naming checks stay in the pinned Blood compiler's `blood lint`. The wrapper enables its `--dead` analysis and turns dead definitions into blocking findings.

## Commands

```sh
npm run blood:lint
npm run blood:lint -- --json
npm run test:lint-rules
```
