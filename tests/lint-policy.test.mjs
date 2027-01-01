import assert from "node:assert/strict";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import {
  compareDebt,
  evaluate,
  loadPolicy,
  toolchainVersion,
  validateDebt,
  validatePolicy,
} from "../tools/blood-lint/engine.mjs";
import { CUSTOM_RULES, scanText } from "../tools/blood-lint/rules.mjs";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const TODAY = "2027-01-01";

function clone(value) {
  return JSON.parse(JSON.stringify(value));
}

function finding(rule, line = 1, severity = "warning") {
  return {
    source: "blood",
    rule,
    severity,
    file: "sample.blood",
    line,
    column: 1,
    message: "sample",
  };
}

test("lint policy is valid and tied to the canonical Blood toolchain", () => {
  const policy = loadPolicy(ROOT);
  const result = validatePolicy(ROOT, policy, { customRules: CUSTOM_RULES, today: TODAY });
  assert.deepEqual(result.errors, []);
  assert.equal(result.ok, true);
  assert.equal(result.version, toolchainVersion(ROOT, policy.toolchain_manifest));
});

test("blocking correctness and custom anti-slop findings fail the gate", () => {
  const policy = loadPolicy(ROOT);
  const blocking = evaluate([finding("unused_local")], policy, { customRules: CUSTOM_RULES });
  assert.equal(blocking.ok, false);
  assert.equal(blocking.blocking.length, 1);
  const custom = evaluate(
    [{ ...finding(CUSTOM_RULES[0], 1, "error"), source: "anti-slop" }],
    policy,
    { customRules: CUSTOM_RULES },
  );
  assert.equal(custom.ok, false);
  assert.equal(custom.blocking.length, 1);
});

test("advisory findings report without failing unless strict advisory is requested", () => {
  const policy = loadPolicy(ROOT);
  const advisory = evaluate([finding("needless_clone")], policy, { customRules: CUSTOM_RULES });
  assert.equal(advisory.ok, true);
  assert.equal(advisory.advisory.length, 1);
  const strict = evaluate([finding("needless_clone")], policy, {
    customRules: CUSTOM_RULES,
    strictAdvisory: true,
  });
  assert.equal(strict.ok, false);
});

test("custom anti-slop scan flags vague symbol names and product debug output", () => {
  const findings = scanText("sample.blood", "fn sample_shape() -> bool { true }\nfn log() { dbg(1) }\n");
  assert.ok(findings.some((item) => item.rule === "no_shape_in_symbol_names"));
  assert.ok(findings.some((item) => item.rule === "no_debug_output_in_product"));
});

test("policy validation rejects missing justification and stale review metadata", () => {
  const policy = loadPolicy(ROOT);
  const missing = clone(policy);
  missing.advisory.needless_clone.reason = "";
  const missingResult = validatePolicy(ROOT, missing, { customRules: CUSTOM_RULES, today: TODAY });
  assert.ok(missingResult.errors.some((error) => error.includes("missing reason")));

  const staleVersion = clone(policy);
  staleVersion.review.reviewed_for_version = "0.0.29";
  const versionResult = validatePolicy(ROOT, staleVersion, { customRules: CUSTOM_RULES, today: TODAY });
  assert.ok(versionResult.errors.some((error) => error.includes("stale")));

  const staleDate = clone(policy);
  staleDate.review.review_by = "2026-01-01";
  const dateResult = validatePolicy(ROOT, staleDate, { customRules: CUSTOM_RULES, today: TODAY });
  assert.ok(dateResult.errors.some((error) => error.includes("stale")));

  const reserved = clone(policy);
  reserved.advisory.dead_code = clone(policy.advisory.needless_clone);
  const reservedResult = validatePolicy(ROOT, reserved, { customRules: CUSTOM_RULES, today: TODAY });
  assert.ok(reservedResult.errors.some((error) => error.includes("reserved blocking rule")));
});

test("waivers require max_count and fail when findings exceed it", () => {
  const policy = loadPolicy(ROOT);
  const waived = clone(policy);
  waived.waivers = {
    ...(waived.waivers ?? {}),
    silent_catch: {
      reason: "test waiver",
      owner: "test",
      priority: "P1",
      fix: "fix the catch arm",
      scope: "test scope",
      max_count: 1,
      review_each_upgrade: true,
    },
  };
  const within = evaluate([finding("silent_catch")], waived, { customRules: CUSTOM_RULES });
  assert.equal(within.ok, true);
  assert.equal(within.waived.length, 1);
  const over = evaluate([finding("silent_catch", 1), finding("silent_catch", 2)], waived, {
    customRules: CUSTOM_RULES,
  });
  assert.equal(over.ok, false);
  assert.equal(over.waiverFailures.length, 1);

  const missingMax = clone(waived);
  delete missingMax.waivers.silent_catch.max_count;
  const invalid = validatePolicy(ROOT, missingMax, { customRules: CUSTOM_RULES, today: TODAY });
  assert.ok(invalid.errors.some((error) => error.includes("max_count")));
});

test("debt baseline detects growth and accepts improvements", () => {
  const debt = {
    schema: 1,
    generated_for_version: "0.0.30",
    rules: {
      needless_clone: {
        count: 1,
        lane: "advisory",
        severities: ["advice"],
        owner: "test",
        priority: "P2",
        fix: "remove the clone",
      },
    },
  };
  const same = compareDebt([finding("needless_clone", 1, "advice")], debt);
  assert.equal(same.ok, true);
  const grown = compareDebt(
    [finding("needless_clone", 1, "advice"), finding("needless_clone", 2, "advice")],
    debt,
  );
  assert.equal(grown.ok, false);
  assert.equal(grown.regressions[0].rule, "needless_clone");
  const improved = compareDebt([], debt);
  assert.equal(improved.ok, true);
  assert.equal(improved.improvements.length, 1);

  const stale = validateDebt({ ...debt, generated_for_version: "0.0.29" }, { version: "0.0.30" });
  assert.ok(stale.errors.some((error) => error.includes("stale")));
});
