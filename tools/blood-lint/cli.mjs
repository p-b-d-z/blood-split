#!/usr/bin/env node
// Combined Blood lint gate: built-in `blood lint --dead --json` plus source-level anti-slop rules.

import { spawnSync } from "node:child_process";
import { readdirSync, readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { CUSTOM_RULES, scanText, shouldScanFile, shouldSkipDir } from "./rules.mjs";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(HERE, "../..");
const BLOOD = path.join(ROOT, "scripts", "blood.sh");

function walk(dir, base = dir, out = []) {
  for (const entry of readdirSync(dir, { withFileTypes: true })) {
    if (entry.isDirectory()) {
      if (!shouldSkipDir(entry.name)) walk(path.join(dir, entry.name), base, out);
    } else if (entry.isFile() && shouldScanFile(entry.name)) {
      out.push(path.relative(base, path.join(dir, entry.name)).replaceAll("\\", "/"));
    }
  }
  return out;
}

export function normalizeReport(report) {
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
      file: span?.file ?? null,
      line: span?.line ?? null,
      column: span?.col ?? null,
      message: finding.message,
      suggestion: finding.suggestion ?? null,
      def_name: finding.def_name,
    });
  }
  for (const dead of report.dead?.dead ?? []) {
    const kind = dead.kind ?? "definition";
    const lines = Number.isInteger(dead.lines) ? dead.lines : 0;
    findings.push({
      source: "blood",
      rule: "dead_code",
      severity: "error",
      file: dead.file ?? null,
      line: dead.line ?? null,
      column: null,
      message: `unused ${kind} ${dead.name} (${lines} line${lines === 1 ? "" : "s"})`,
      suggestion: "Remove the dead definition or declare an explicit external entry point.",
      def_name: dead.name,
    });
  }
  return findings;
}

function runBuiltin() {
  const args = [BLOOD, "lint", "--dead", "--json", "blood_split"];
  const result = spawnSync("bash", args, {
    cwd: ROOT,
    encoding: "utf8",
    maxBuffer: 64 * 1024 * 1024,
  });
  if (result.error) {
    return { fatal: `cannot run blood lint: ${result.error.message}`, findings: [] };
  }
  const stdout = result.stdout.trim();
  if (!stdout) {
    return {
      fatal: `blood lint produced no JSON (exit ${result.status}): ${result.stderr.trim().slice(0, 400)}`,
      findings: [],
    };
  }
  let report;
  try {
    report = JSON.parse(stdout);
  } catch (error) {
    return {
      fatal: `blood lint returned invalid JSON (exit ${result.status}): ${error.message}`,
      findings: [],
    };
  }
  return { findings: normalizeReport(report) };
}

function customFindings() {
  const findings = [];
  for (const relative of walk(ROOT)) {
    const text = readFileSync(path.join(ROOT, relative), "utf8");
    findings.push(...scanText(relative, text));
  }
  return findings;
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

function formatHuman(finding) {
  const loc = finding.file
    ? `${finding.file}${finding.line ? `:${finding.line}${finding.column ? `:${finding.column}` : ""}` : ""}`
    : "(workspace)";
  const label = finding.def_name ? `${finding.def_name}: ` : "";
  const text = `${loc}: ${finding.severity}[${finding.rule}] ${label}${finding.message}`;
  return finding.suggestion ? `${text}\n  help: ${finding.suggestion}` : text;
}

export function main(argv = process.argv) {
  const json = argv.includes("--json");
  const help = argv.includes("--help") || argv.includes("-h");
  if (help) {
    console.log(`usage: node tools/blood-lint/cli.mjs [--json]

  Runs:
    - built-in blood lint including dead-code analysis for the blood_split package
    - repository anti-slop rules: ${CUSTOM_RULES.join(", ")}
  `);
    process.exit(0);
  }

  const builtin = runBuiltin();
  if (builtin.fatal) {
    console.error(`blood-lint: ${builtin.fatal}`);
    process.exit(2);
  }

  const findings = [...builtin.findings, ...customFindings()].sort(compareFindings);

  if (json) {
    console.log(
      JSON.stringify(
        {
          ok: findings.length === 0,
          count: findings.length,
          findings,
        },
        null,
        2,
      ),
    );
  } else if (findings.length === 0) {
    console.log("ok: 0 lint findings");
  } else {
    for (const finding of findings) console.log(formatHuman(finding));
    const warnings = findings.filter((f) => f.severity === "warning").length;
    const advice = findings.filter((f) => f.severity === "advice").length;
    const errors = findings.filter((f) => f.severity === "error").length;
    console.log(
      `summary: ${findings.length} finding(s) (${errors} error, ${warnings} warning, ${advice} advice)`,
    );
  }

  process.exit(findings.length === 0 ? 0 : 1);
}

if (process.argv[1] && pathToFileURL(path.resolve(process.argv[1])).href === import.meta.url) {
  main(process.argv);
}
