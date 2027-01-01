# Blood Split lint debt and policy review plan

Generated from `tools/blood-lint/debt.json` for Blood 0.0.30. Report with `npm run blood:lint:debt`; refresh only after review with `npm run blood:lint:update-debt`.

## Current inventory

Total baseline: 19 advisory findings (0 blocking, 0 waived, 19 advisory).

19 advisory API-shape findings: P2 `bool_param_flag` 10, `enum_none_variant` 2, `too_many_params` 1; P3 `forwarding_twin` 6 (owner app-team). Fix in focused refactors when touching those codec/UI helpers; do not mix with behavioral changes. Debt pass cadence is quarterly and each Blood toolchain upgrade; next scheduled pass 2027-03-31, policy review 2027-06-30 or the next toolchain pin review.

## Review cadence and triggers

- Review `tools/blood-lint/policy.json` on every Blood toolchain upgrade. Policy validation fails when `review.reviewed_for_version` does not match the canonical pin, when `review.review_by` is past, or when an advisory/waiver entry lacks justification metadata.
- Run the debt pass at least quarterly and after major feature merges. Keep `npm run blood:lint:debt` in the validation gate as a ratchet so totals cannot grow silently.
- Do not re-enable or expand flat `allow` entries. New existing debt that must wait needs a justified waiver with reason, owner, priority, scope, `max_count` and review trigger; new style findings stay in the advisory lane and appear in the debt delta.
- Next policy review date: 2027-06-30, or immediately after the next Blood pin review. Next scheduled debt pass: see the plan above.
