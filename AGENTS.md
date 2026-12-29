This is a Blood package (`package.blood` + `.blood` files).
Run `blood guide` for syntax/laws, `blood guide std` for typed stdlib signatures, and `blood guide list` for all topics.
Run `blood check` and `blood test` after edits (both auto-sync disk).
Use `npm run blood:lint` for the dead-code and anti-slop gate (`tools/blood-lint/` + `blood-lint.json`), and `./scripts/verify.sh` or `npm run check` for full verification.

When validating UI, prefer Zephyr through `npm run ui -- <args>` (`scripts/zephyr.sh`, which also honors `ZEPHYR=/path/to/zephyr`). Use an isolated Zephyr display/session for screenshots, clicks, and input. Do not drive the user's live desktop with XTest, `xdotool`, pointer warps, or global keyboard/mouse injection. If Zephyr is unavailable, use headless tests or ask before interacting with the live desktop.
