#!/usr/bin/env node
// Blood Split lint gate: blocking correctness, visible waivers, advisory report and debt baseline.
import { spawnSync } from "node:child_process";
import { readdirSync, readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { normalizeReport, runCli } from "./engine.mjs";
import {
  CUSTOM_RULES,
  isScratchBloodFile,
  scanText,
  scratchBloodFinding,
  shouldScanFile,
  shouldSkipDir,
} from "./rules.mjs";

export { normalizeReport };

const HERE = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(HERE, "../..");
const BLOOD = path.join(ROOT, "scripts", "blood.sh");

const SCRATCH_SKIP_DIRS = new Set([
  "node_modules",
  ".git",
  ".blood",
  ".deps",
  ".wrangler",
  ".wrangler-home",
  ".idea",
  "dist",
  "target",
  ".runs",
  "__pycache__",
]);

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

function walkBloodFiles(dir, base = dir, out = []) {
  for (const entry of readdirSync(dir, { withFileTypes: true })) {
    if (entry.isDirectory()) {
      if (!SCRATCH_SKIP_DIRS.has(entry.name)) walkBloodFiles(path.join(dir, entry.name), base, out);
    } else if (entry.isFile() && entry.name.endsWith(".blood")) {
      out.push(path.relative(base, path.join(dir, entry.name)).replaceAll("\\", "/"));
    }
  }
  return out;
}

export function scratchFindings(root = ROOT) {
  const findings = [];
  for (const relative of walkBloodFiles(root)) {
    const finding = scratchBloodFinding(relative);
    if (finding) findings.push(finding);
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
    if (isScratchBloodFile(relative)) continue;
    const text = readFileSync(path.join(ROOT, relative), "utf8");
    findings.push(...scanText(relative, text));
  }
  return findings;
}

function collectFindings() {
  const builtin = runBuiltin();
  if (builtin.fatal) return { fatal: builtin.fatal, findings: [] };
  return { findings: [...builtin.findings, ...customFindings(), ...scratchFindings()] };
}

function printHelp() {
  console.log(`usage: node tools/blood-lint/cli.mjs [--json] [--advisory] [--advisory-fail] [--debt] [--update-debt] [--policy]

  Runs:
    - built-in blood lint --dead for the blood_split package, split into blocking correctness and advisory rules by policy.json
    - repository anti-slop rules (always blocking): ${CUSTOM_RULES.join(", ")}
    - workspace scan for scratch/temp .blood files that package discovery would compile
    - policy and debt baseline checks from tools/blood-lint/{policy.json,debt.json}
  `);
}

export function main(argv = process.argv) {
  process.exitCode = runCli(argv, {
      root: ROOT,
      customRules: CUSTOM_RULES,
      collectFindings,
      debtCommand: "npm run blood:lint:debt",
      printHelp,
    });
}

if (process.argv[1] && pathToFileURL(path.resolve(process.argv[1])).href === import.meta.url) {
  main(process.argv);
}
