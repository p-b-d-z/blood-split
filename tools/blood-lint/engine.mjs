// Shared Blood lint policy and debt engine.
// Keeps blocking correctness, visible waivers, advisory findings and debt baselines separate.
import { readFileSync, writeFileSync } from "node:fs";
import path from "node:path";

export const RESERVED_BLOCKING_RULES = new Set(["check_error", "dead_code"]);

// Rule codes from the pinned Blood 0.0.30 linter. A new toolchain upgrade must
// review this policy (see validatePolicy), so an unknown rule is a typo until
// the upgrade review explicitly classifies it.
export const KNOWN_BUILTIN_RULES = new Set([
  "bool_param_flag",
  "unused_local",
  "shadowed_param",
  "redundant_self_copy",
  "empty_catch_swallow",
  "todo_left_in_prod",
  "unused_closure_param",
  "silent_catch",
  "assertless_test",
  "conditional_assert",
  "sleep_in_test",
  "unwired_export",
  "clone_in_loop",
  "needless_clone",
  "is_and_fallthrough",
  "duplicate_match_arm",
  "feature_other",
  "ambient_libc",
  "unmarked_copy",
  "dead_provide_arena",
  "unsafe_text_push_byte",
  "wildcard_enum_match",
  "checked_arith_in_wrap_helper",
  "loop_transient_buffer",
  "discarded_allocating_call",
  "unused_needs",
  "large_copy_struct",
  "unused_pure_result",
  "unchecked_hash_mul",
  "redundant_overflow_wrap",
  "silent_try_discard",
  "remove_front_in_loop",
  "swappable_str_params",
  "redundant_is_before_match",
  "banned_knob_name",
  "error_other_variant",
  "multi_letter_generic",
  "endian_suffix_missing",
  "retired_std_alias",
  "clone_then_clear",
  "silent_vec_append",
  "needless_get_cloned",
  "blocking_sleep_in_task",
  "irrefutable_let_assert",
  "eager_front_compact",
  "lex_stutter_error",
  "lex_stutter_type",
  "lex_banned_suffix",
  "lex_of_prefix",
  "lex_make_constructor",
  "reverse_pop_drain",
  "while_push_grow",
  "map_double_probe",
  "manual_for_else",
  "indexed_for_mut",
  "unused_fails",
  "ui_paired_open_end",
  "ui_hoisted_style",
  "ui_empty_button_box",
  "derive_output_concat",
  "bare_interp_access",
  "diverging_binary_operand",
  "cache_key_sort_in_hash",
  "cache_key_domain_literal",
  "cache_key_duplicate_domain",
  "cache_key_raw_blake3",
  "cache_key_push_str_in_hash",
  "cache_key_zero_hash_in_hash",
  "cache_key_truncated_digest",
  "cache_key_silent_some_pack",
  "too_many_params",
  "result_str_return",
  "enum_none_variant",
  "retired_codename_prefix",
  "forwarding_twin",
  "str_to_bytes_forwarder",
  "trivial_alias",
  "trivial_is_predicate",
  "default_boilerplate",
  "into_param_order",
  "lex_try_parse",
  "shared_core_fan_in",
  "omitted_default_field",
  "multi_namespace_file",
  "mixed_namespace_dir",
]);

const PRIORITIES = new Set(["P0", "P1", "P2", "P3"]);
const DATE_RE = /^\d{4}-\d{2}-\d{2}$/;
const TOOLCHAIN_RE = /^\s*toolchain:\s*"([^"]*)"/m;

export function readJson(file) {
  return JSON.parse(readFileSync(file, "utf8"));
}

export function loadPolicy(root) {
  return readJson(path.join(root, "tools", "blood-lint", "policy.json"));
}

export function loadDebt(root) {
  return readJson(path.join(root, "tools", "blood-lint", "debt.json"));
}

export function toolchainVersion(root, manifestRel) {
  const manifest = path.join(root, manifestRel);
  let text;
  try {
    text = readFileSync(manifest, "utf8");
  } catch (error) {
    throw new Error(`cannot read toolchain manifest ${manifestRel}: ${error.message}`);
  }
  const match = TOOLCHAIN_RE.exec(text);
  if (!match) throw new Error(`${manifestRel} has no toolchain: "X.Y.Z" pin`);
  return match[1];
}

export function normalizeReport(report, workspace = ".") {
  const prefix = workspace === "." ? "" : `${workspace}/`;
  const findings = [];
  const diagnostics = Array.isArray(report.diagnostics)
    ? report.diagnostics
    : typeof report.diagnostics === "string" && report.diagnostics.length > 0
      ? [report.diagnostics]
      : [];
  for (const diagnostic of diagnostics) {
    findings.push({
      source: "blood",
      rule: "check_error",
      severity: "error",
      file: null,
      line: null,
      column: null,
      message: String(diagnostic),
      suggestion: null,
      def_name: null,
    });
  }
  if (report.ok === false && findings.length === 0) {
    findings.push({
      source: "blood",
      rule: "check_error",
      severity: "error",
      file: null,
      line: null,
      column: null,
      message: `blood check failed${report.stage ? ` at stage ${report.stage}` : ""}`,
      suggestion: null,
      def_name: null,
    });
  }
  for (const finding of report.findings ?? []) {
    const span = finding.span ?? null;
    findings.push({
      source: "blood",
      rule: finding.rule,
      severity: finding.severity,
      file: span?.file ? `${prefix}${span.file}` : null,
      line: span?.line ?? null,
      column: span?.col ?? null,
      message: finding.message,
      suggestion: finding.suggestion ?? null,
      def_name: finding.def_name ?? null,
    });
  }
  for (const dead of report.dead?.dead ?? []) {
    const kind = dead.kind ?? "definition";
    const lines = Number.isInteger(dead.lines) ? dead.lines : 0;
    findings.push({
      source: "blood",
      rule: "dead_code",
      severity: "error",
      file: dead.file ? `${prefix}${dead.file}` : null,
      line: dead.line ?? null,
      column: null,
      message: `unused ${kind} ${dead.name} (${lines} line${lines === 1 ? "" : "s"})`,
      suggestion: "Remove the dead definition or declare an explicit external entry point.",
      def_name: dead.name,
    });
  }
  return findings;
}

function isPlainObject(value) {
  return Boolean(value) && typeof value === "object" && !Array.isArray(value);
}

function nonEmpty(value) {
  return typeof value === "string" && value.trim().length > 0;
}

function sortKeysDeep(value) {
  if (Array.isArray(value)) return value.map(sortKeysDeep);
  if (!isPlainObject(value)) return value;
  const out = {};
  for (const key of Object.keys(value).sort()) out[key] = sortKeysDeep(value[key]);
  return out;
}

function sameJson(a, b) {
  return JSON.stringify(sortKeysDeep(a)) === JSON.stringify(sortKeysDeep(b));
}

function validateEntry(kind, rule, entry, currentVersion, today) {
  const errors = [];
  if (RESERVED_BLOCKING_RULES.has(rule)) {
    errors.push(`${kind}.${rule}: reserved blocking rule cannot be configured`);
  }
  if (!KNOWN_BUILTIN_RULES.has(rule)) {
    errors.push(`${kind}.${rule}: unknown built-in rule code`);
  }
  if (!isPlainObject(entry)) {
    errors.push(`${kind}.${rule}: entry must be an object with justification metadata`);
    return errors;
  }
  if (!nonEmpty(entry.reason)) errors.push(`${kind}.${rule}: missing reason`);
  if (!nonEmpty(entry.owner)) errors.push(`${kind}.${rule}: missing owner`);
  if (!nonEmpty(entry.fix)) errors.push(`${kind}.${rule}: missing fix guidance`);
  if (!PRIORITIES.has(entry.priority)) {
    errors.push(`${kind}.${rule}: priority must be P0, P1, P2 or P3`);
  }
  const reviewTrigger =
    entry.review_each_upgrade === true ||
    (nonEmpty(entry.review_by_version) && entry.review_by_version.trim().length > 0);
  if (!reviewTrigger) {
    errors.push(`${kind}.${rule}: set review_each_upgrade: true or review_by_version`);
  }
  if (entry.review_by_version !== undefined) {
    if (!nonEmpty(entry.review_by_version)) {
      errors.push(`${kind}.${rule}: review_by_version must be a version string`);
    } else if (currentVersion && entry.review_by_version !== currentVersion) {
      errors.push(
        `${kind}.${rule}: review_by_version ${entry.review_by_version} is stale; current toolchain is ${currentVersion}`,
      );
    }
  }
  if (entry.review_by !== undefined) {
    if (!nonEmpty(entry.review_by) || !DATE_RE.test(entry.review_by)) {
      errors.push(`${kind}.${rule}: review_by must be YYYY-MM-DD`);
    } else if (entry.review_by < today) {
      errors.push(`${kind}.${rule}: review_by ${entry.review_by} is stale (today is ${today})`);
    }
  }
  if (kind === "waiver") {
    if (!Number.isInteger(entry.max_count) || entry.max_count < 0) {
      errors.push(`waiver.${rule}: max_count must be a non-negative integer`);
    }
    if (!nonEmpty(entry.scope)) errors.push(`waiver.${rule}: missing scope`);
  }
  return errors;
}

export function validatePolicy(root, policy, options = {}) {
  const customRules = new Set(options.customRules ?? []);
  const today = options.today ?? new Date().toISOString().slice(0, 10);
  const errors = [];
  if (!isPlainObject(policy)) return { ok: false, errors: ["policy.json must be a JSON object"], version: null };
  if (policy.schema !== 1) errors.push("policy.json: schema must be 1");

  let currentVersion = null;
  if (!nonEmpty(policy.toolchain_manifest)) {
    errors.push("policy.json: toolchain_manifest is required");
  } else {
    try {
      currentVersion = toolchainVersion(root, policy.toolchain_manifest);
    } catch (error) {
      errors.push(error.message);
    }
  }

  const review = policy.review;
  if (!isPlainObject(review)) {
    errors.push("policy.json: review block is required");
  } else {
    if (review.review_each_upgrade !== true) {
      errors.push("review.review_each_upgrade must be true");
    }
    if (!nonEmpty(review.reviewed_for_version)) {
      errors.push("review.reviewed_for_version is required");
    } else if (currentVersion && review.reviewed_for_version !== currentVersion) {
      errors.push(
        `review.reviewed_for_version ${review.reviewed_for_version} is stale; canonical toolchain is ${currentVersion}`,
      );
    }
    if (!nonEmpty(review.review_by) || !DATE_RE.test(review.review_by)) {
      errors.push("review.review_by must be YYYY-MM-DD");
    } else if (review.review_by < today) {
      errors.push(`review.review_by ${review.review_by} is stale (today is ${today})`);
    }
  }

  const advisory = policy.advisory ?? {};
  const waivers = policy.waivers ?? {};
  if (!isPlainObject(advisory)) errors.push("policy.json: advisory must be an object");
  if (!isPlainObject(waivers)) errors.push("policy.json: waivers must be an object");

  if (isPlainObject(advisory)) {
    for (const [rule, entry] of Object.entries(advisory)) {
      if (customRules.has(rule)) {
        errors.push(`advisory.${rule}: custom anti-slop rules are always blocking`);
        continue;
      }
      errors.push(...validateEntry("advisory", rule, entry, currentVersion, today));
    }
  }
  if (isPlainObject(waivers)) {
    for (const [rule, entry] of Object.entries(waivers)) {
      if (customRules.has(rule)) {
        errors.push(`waiver.${rule}: custom anti-slop rules are always blocking`);
        continue;
      }
      if (isPlainObject(advisory) && Object.hasOwn(advisory, rule)) {
        errors.push(`waiver.${rule}: rule is listed as both advisory and waiver`);
      }
      errors.push(...validateEntry("waiver", rule, entry, currentVersion, today));
    }
  }

  const configsToCheck = [
    { rel: "blood-lint.json", base: policy.blood_lint_config ?? {} },
  ];
  if (isPlainObject(policy.extra_blood_lint_configs)) {
    for (const [rel, config] of Object.entries(policy.extra_blood_lint_configs)) {
      configsToCheck.push({ rel, base: isPlainObject(config) ? config : {} });
    }
  } else if (policy.extra_blood_lint_configs !== undefined) {
    errors.push("policy.json: extra_blood_lint_configs must be an object");
  }
  for (const { rel, base } of configsToCheck) {
    const expectedConfig = { ...base, allow: [] };
    try {
      const actualConfig = readJson(path.join(root, rel));
      if (Array.isArray(actualConfig.allow) && actualConfig.allow.length > 0) {
        errors.push(
          `${rel}: flat allow list is retired; classify rules in policy.json advisory or waivers with justification`,
        );
      }
      const normalizedActual = { ...actualConfig, allow: actualConfig.allow ?? [] };
      if (!sameJson(normalizedActual, expectedConfig)) {
        errors.push(
          `${rel} is out of sync with policy.json; expected minimal config with allow: []`,
        );
      }
    } catch (error) {
      errors.push(`${rel}: ${error.message}`);
    }
  }

  return { ok: errors.length === 0, errors, version: currentVersion };
}

export function validateDebt(debt, options = {}) {
  const errors = [];
  if (!isPlainObject(debt)) return { ok: false, errors: ["debt.json must be a JSON object"] };
  if (debt.schema !== 1) errors.push("debt.json: schema must be 1");
  if (!nonEmpty(debt.generated_for_version)) {
    errors.push("debt.json: generated_for_version is required");
  } else if (options.version && debt.generated_for_version !== options.version) {
    errors.push(
      `debt.json generated_for_version ${debt.generated_for_version} is stale; run --update-debt for Blood ${options.version}`,
    );
  }
  if (!isPlainObject(debt.rules)) {
    errors.push("debt.json: rules must be an object");
  } else {
    for (const [rule, entry] of Object.entries(debt.rules)) {
      if (!isPlainObject(entry)) {
        errors.push(`debt.rules.${rule}: entry must be an object`);
        continue;
      }
      if (!Number.isInteger(entry.count) || entry.count < 0) {
        errors.push(`debt.rules.${rule}: count must be a non-negative integer`);
      }
    }
  }
  return { ok: errors.length === 0, errors };
}

export function classifyFindings(findings, policy, customRules = []) {
  const custom = new Set(customRules);
  const advisory = new Set(Object.keys(policy.advisory ?? {}));
  const waivers = new Set(Object.keys(policy.waivers ?? {}));
  return findings.map((finding) => {
    let lane = "blocking";
    if (
      RESERVED_BLOCKING_RULES.has(finding.rule) ||
      finding.source === "anti-slop" ||
      custom.has(finding.rule)
    ) {
      lane = "blocking";
    } else if (waivers.has(finding.rule)) {
      lane = "waived";
    } else if (advisory.has(finding.rule)) {
      lane = "advisory";
    }
    return { ...finding, lane };
  });
}

export function countByRule(findings) {
  const counts = {};
  for (const finding of findings) {
    const entry = (counts[finding.rule] ??= {
      count: 0,
      lane: finding.lane ?? "blocking",
      severities: new Set(),
    });
    entry.count += 1;
    if (finding.severity) entry.severities.add(finding.severity);
  }
  return counts;
}

export function evaluateClassified(classified, policy, options = {}) {
  const blocking = classified.filter((finding) => finding.lane === "blocking");
  const waived = classified.filter((finding) => finding.lane === "waived");
  const advisory = classified.filter((finding) => finding.lane === "advisory");
  const waiverFailures = [];
  for (const [rule, spec] of Object.entries(policy.waivers ?? {})) {
    const count = waived.filter((finding) => finding.rule === rule).length;
    if (count > spec.max_count) {
      waiverFailures.push({
        rule,
        count,
        max_count: spec.max_count,
        message: `waived rule ${rule} has ${count} finding(s), above policy max_count ${spec.max_count}; reduce or re-review the waiver`,
      });
    }
  }
  const strictAdvisory = options.strictAdvisory === true;
  const ok =
    blocking.length === 0 &&
    waiverFailures.length === 0 &&
    (!strictAdvisory || advisory.length === 0);
  return {
    ok,
    blocking,
    waived,
    advisory,
    waiverFailures,
    strictAdvisory,
  };
}

export function evaluate(findings, policy, options = {}) {
  const classified = classifyFindings(findings, policy, options.customRules ?? []);
  return { ...evaluateClassified(classified, policy, options), classified };
}

export function buildDebt(classified, policy, options = {}) {
  const version = options.version ?? "";
  const today = options.today ?? new Date().toISOString().slice(0, 10);
  const counts = countByRule(classified);
  const rules = {};
  const totals = { blocking: 0, waived: 0, advisory: 0, total: 0 };
  for (const rule of Object.keys(counts).sort()) {
    const info = counts[rule];
    const meta =
      info.lane === "advisory"
        ? policy.advisory?.[rule]
        : info.lane === "waived"
          ? policy.waivers?.[rule]
          : null;
    const severities = [...info.severities].sort();
    rules[rule] = {
      count: info.count,
      lane: info.lane,
      severities,
      owner: meta?.owner ?? "unassigned",
      priority: meta?.priority ?? "P2",
      fix: meta?.fix ?? "Fix or classify in tools/blood-lint/policy.json",
      cadence: policy.review?.cadence ?? "Review each Blood toolchain upgrade",
    };
    totals[info.lane] += info.count;
    totals.total += info.count;
  }
  return {
    schema: 1,
    generated_for_version: version,
    generated_at: today,
    totals,
    rules,
  };
}

export function compareDebt(classified, debt) {
  const currentCounts = countByRule(classified);
  const baselineRules = debt.rules ?? {};
  const allRules = [...new Set([...Object.keys(currentCounts), ...Object.keys(baselineRules)])].sort();
  const rows = [];
  const regressions = [];
  const improvements = [];
  let currentTotal = 0;
  let baselineTotal = 0;
  for (const rule of allRules) {
    const current = currentCounts[rule]?.count ?? 0;
    const baseline = baselineRules[rule]?.count ?? 0;
    const delta = current - baseline;
    currentTotal += current;
    baselineTotal += baseline;
    const baselineEntry = baselineRules[rule] ?? {};
    const row = {
      rule,
      current,
      baseline,
      delta,
      lane: currentCounts[rule]?.lane ?? baselineEntry.lane ?? "unassigned",
      severities: currentCounts[rule] ? [...currentCounts[rule].severities].sort() : baselineEntry.severities ?? [],
      owner: baselineEntry.owner ?? "unassigned",
      priority: baselineEntry.priority ?? "P2",
      fix: baselineEntry.fix ?? "",
      cadence: baselineEntry.cadence ?? "",
    };
    rows.push(row);
    if (delta > 0) regressions.push(row);
    if (delta < 0) improvements.push(row);
  }
  const totalDelta = currentTotal - baselineTotal;
  if (totalDelta > 0 && regressions.length === 0) {
    regressions.push({ rule: "(total)", current: currentTotal, baseline: baselineTotal, delta: totalDelta });
  }
  return {
    ok: regressions.length === 0,
    rows,
    regressions,
    improvements,
    currentTotal,
    baselineTotal,
    totalDelta,
  };
}

function compareFindings(a, b) {
  const af = a.file ?? "\uffff";
  const bf = b.file ?? "\uffff";
  if (af !== bf) return af < bf ? -1 : 1;
  const al = a.line ?? Number.MAX_SAFE_INTEGER;
  const bl = b.line ?? Number.MAX_SAFE_INTEGER;
  if (al !== bl) return al - bl;
  const ac = a.column ?? Number.MAX_SAFE_INTEGER;
  const bc = b.column ?? Number.MAX_SAFE_INTEGER;
  if (ac !== bc) return ac - bc;
  if (a.source !== b.source) return a.source < b.source ? -1 : 1;
  return a.rule < b.rule ? -1 : a.rule > b.rule ? 1 : 0;
}

export function formatHumanFinding(finding) {
  const loc = finding.file
    ? `${finding.file}${finding.line ? `:${finding.line}${finding.column ? `:${finding.column}` : ""}` : ""}`
    : "(workspace)";
  const label = finding.def_name ? `${finding.def_name}: ` : "";
  const lane = finding.lane ? `[${finding.lane}] ` : "";
  const text = `${loc}: ${lane}${finding.severity}[${finding.rule}] ${label}${finding.message}`;
  return finding.suggestion ? `${text}\n  help: ${finding.suggestion}` : text;
}

function sortedRuleSummaries(classified, policy, debt) {
  const counts = countByRule(classified);
  const baselineRules = debt?.rules ?? {};
  const summaries = {};
  for (const rule of Object.keys(counts).sort()) {
    const info = counts[rule];
    const meta =
      info.lane === "advisory"
        ? policy.advisory?.[rule]
        : info.lane === "waived"
          ? policy.waivers?.[rule]
          : null;
    const baseline = baselineRules[rule]?.count ?? 0;
    summaries[rule] = {
      count: info.count,
      lane: info.lane,
      severities: [...info.severities].sort(),
      baseline,
      delta: info.count - baseline,
      owner: meta?.owner ?? "unassigned",
      priority: meta?.priority ?? "P2",
      fix: meta?.fix ?? null,
    };
  }
  return summaries;
}

export function runCli(argv, options) {
  const root = options.root;
  const args = argv.slice(2);
  const has = (flag) => args.includes(flag);
  if (has("--help") || has("-h")) {
    options.printHelp?.();
    return 0;
  }
  const knownFlags = new Set([
    "--json",
    "--advisory",
    "--advisory-fail",
    "--debt",
    "--update-debt",
    "--policy",
  ]);
  for (const arg of args) {
    if (arg.startsWith("-") && !knownFlags.has(arg)) {
      console.error(`blood-lint: unknown option ${arg}`);
      return 2;
    }
  }
  const json = has("--json");
  const showAdvisory = has("--advisory");
  const strictAdvisory = has("--advisory-fail");
  const debtMode = has("--debt");
  let updateDebtMode = has("--update-debt");
  const checkPolicyMode = has("--policy");

  let policy;
  try {
    policy = loadPolicy(root);
  } catch (error) {
    console.error(`blood-lint: cannot load tools/blood-lint/policy.json: ${error.message}`);
    return 2;
  }
  const policyCheck = validatePolicy(root, policy, {
    customRules: options.customRules ?? [],
    today: options.today,
  });
  if (!policyCheck.ok) {
    for (const error of policyCheck.errors) console.error(`blood-lint: policy: ${error}`);
    return 2;
  }
  const version = policyCheck.version;
  const today = options.today ?? new Date().toISOString().slice(0, 10);

  let debt = null;
  if (checkPolicyMode) {
    if (!json) {
      console.log(
        `ok: lint policy valid for Blood ${version} (${Object.keys(policy.advisory ?? {}).length} advisory rules, ${Object.keys(policy.waivers ?? {}).length} waivers)`,
      );
    } else {
      console.log(
        JSON.stringify(
          {
            ok: true,
            toolchain: version,
            advisory_rules: Object.keys(policy.advisory ?? {}).sort(),
            waivers: Object.keys(policy.waivers ?? {}).sort(),
          },
          null,
          2,
        ),
      );
    }
    return 0;
  }

  if (!updateDebtMode) {
    try {
      debt = loadDebt(root);
    } catch (error) {
      console.error(`blood-lint: cannot load tools/blood-lint/debt.json: ${error.message}`);
      return 2;
    }
    const debtCheck = validateDebt(debt, { version });
    if (!debtCheck.ok) {
      for (const error of debtCheck.errors) console.error(`blood-lint: debt: ${error}`);
      return 2;
    }
  }

  let gathered;
  try {
    gathered = options.collectFindings();
  } catch (error) {
    console.error(`blood-lint: ${error.message}`);
    return 2;
  }
  if (gathered.fatal) {
    console.error(`blood-lint: ${gathered.fatal}`);
    return 2;
  }
  const findings = [...(gathered.findings ?? [])].sort(compareFindings);
  const classified = classifyFindings(findings, policy, options.customRules ?? []);
  const evaluation = evaluateClassified(classified, policy, { strictAdvisory });

  if (updateDebtMode) {
    const updated = buildDebt(classified, policy, { version, today });
    writeFileSync(
      path.join(root, "tools", "blood-lint", "debt.json"),
      `${JSON.stringify(updated, null, 2)}\n`,
    );
    debt = updated;
    if (!json) {
      console.log(
        `updated tools/blood-lint/debt.json: ${updated.totals.total} finding(s) across ${Object.keys(updated.rules).length} rule(s)`,
      );
    }
    updateDebtMode = false;
  }

  if (debtMode) {
    const comparison = compareDebt(classified, debt);
    if (json) {
      console.log(
        JSON.stringify(
          {
            ok: comparison.ok,
            current_total: comparison.currentTotal,
            baseline_total: comparison.baselineTotal,
            total_delta: comparison.totalDelta,
            regressions: comparison.regressions,
            improvements: comparison.improvements,
            rows: comparison.rows,
          },
          null,
          2,
        ),
      );
    } else {
      console.log(
        `debt report (Blood ${version}): ${comparison.currentTotal} finding(s), baseline ${comparison.baselineTotal} (delta ${comparison.totalDelta >= 0 ? "+" : ""}${comparison.totalDelta})`,
      );
      for (const row of comparison.rows) {
        if (row.current === 0 && row.baseline === 0) continue;
        const delta = row.delta >= 0 ? `+${row.delta}` : `${row.delta}`;
        console.log(
          `  ${row.rule} [${row.lane}] ${row.current}/${row.baseline} (${delta}) ${row.owner} ${row.priority} :: ${row.fix}`,
        );
      }
      for (const row of comparison.regressions) {
        console.log(
          `REGRESSION ${row.rule}: baseline ${row.baseline}, now ${row.current} (+${row.delta})`,
        );
      }
      for (const row of comparison.improvements) {
        console.log(`improved ${row.rule}: baseline ${row.baseline}, now ${row.current} (${row.delta})`);
      }
      console.log(
        comparison.ok
          ? "ok: debt within baseline"
          : "FAIL: lint debt grew beyond baseline; fix findings or run --update-debt after review",
      );
    }
    return comparison.ok ? 0 : 1;
  }

  const summaries = sortedRuleSummaries(classified, policy, debt);
  if (json) {
    const payload = {
      ok: evaluation.ok,
      count: classified.length,
      blocking_count: evaluation.blocking.length,
      waived_count: evaluation.waived.length,
      advisory_count: evaluation.advisory.length,
      waiver_failures: evaluation.waiverFailures,
      counts: summaries,
      findings: classified,
    };
    console.log(JSON.stringify(payload, null, 2));
    return evaluation.ok ? 0 : 1;
  }

  for (const finding of evaluation.blocking) {
    console.log(formatHumanFinding(finding));
  }
  for (const failure of evaluation.waiverFailures) {
    console.log(`FAIL: ${failure.message}`);
  }
  if (evaluation.waived.length > 0) {
    console.log(`waived: ${evaluation.waived.length} existing finding(s) within policy max_count:`);
    for (const [rule, summary] of Object.entries(summaries)) {
      if (summary.lane !== "waived") continue;
      const max = policy.waivers?.[rule]?.max_count ?? 0;
      console.log(`  ${rule}: ${summary.count}/${max}`);
    }
  }
  if (evaluation.advisory.length > 0) {
    console.log(`advisory: ${evaluation.advisory.length} non-blocking finding(s):`);
    for (const [rule, summary] of Object.entries(summaries)) {
      if (summary.lane !== "advisory") continue;
      const delta = summary.delta >= 0 ? `+${summary.delta}` : `${summary.delta}`;
      console.log(
        `  ${rule}: ${summary.count} (baseline ${summary.baseline}, delta ${delta}) [${summary.severities.join(",")}]`,
      );
    }
  }
  if (showAdvisory) {
    for (const finding of evaluation.waived) {
      console.log(formatHumanFinding(finding));
    }
    for (const finding of evaluation.advisory) {
      console.log(formatHumanFinding(finding));
    }
  }
  if (classified.length === 0) {
    console.log("ok: 0 blocking, 0 waived, 0 advisory findings");
  } else if (evaluation.ok) {
    console.log(
      `ok: blocking gate passed (${evaluation.blocking.length} blocking, ${evaluation.waived.length} waived, ${evaluation.advisory.length} advisory)`,
    );
  } else {
    const advisoryNote = evaluation.strictAdvisory && evaluation.advisory.length > 0
      ? `, ${evaluation.advisory.length} advisory under --advisory-fail`
      : "";
    console.log(
      `FAIL: blocking gate failed (${evaluation.blocking.length} blocking, ${evaluation.waiverFailures.length} waiver overage(s)${advisoryNote})`,
    );
  }
  if (debt && debt.generated_for_version === version) {
    const comparison = compareDebt(classified, debt);
    if (comparison.regressions.length > 0 && !evaluation.strictAdvisory) {
      console.log(
        `note: advisory/waived debt differs from baseline (${comparison.totalDelta >= 0 ? "+" : ""}${comparison.totalDelta}); run --debt for details`,
      );
    }
  }
  if (options.debtCommand) {
    // Keep the report command discoverable without cluttering clean output.
    if (evaluation.advisory.length > 0 && !evaluation.ok) {
      console.log(`hint: review debt with ${options.debtCommand}`);
    }
  }
  return evaluation.ok ? 0 : 1;
}
