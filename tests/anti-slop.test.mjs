import assert from "node:assert/strict";
import test from "node:test";
import { normalizeReport } from "../tools/blood-lint/cli.mjs";
import { scanText, shouldScanFile } from "../tools/blood-lint/rules.mjs";

function rulesFor(file, text) {
  return scanText(file, text).map((finding) => finding.rule);
}

test("anti-slop scans owned text formats only", () => {
  assert.equal(shouldScanFile("app/ui.blood"), true);
  assert.equal(shouldScanFile("README.md"), true);
  assert.equal(shouldScanFile("package-lock.json"), false);
  assert.equal(shouldScanFile("node_modules/pkg/index.mjs"), false);
  assert.equal(shouldScanFile("vendor/ui/ui.blood"), false);
  assert.equal(shouldScanFile(".deps/sysroot/usr/include/example.h"), false);
});

test("no_typographic_dash rejects em and en dashes anywhere in owned text", () => {
  const findings = scanText("docs/example.md", "One thing \u2014 another thing.\n12\u201314 days.\n");
  assert.deepEqual(
    findings.map((finding) => finding.rule),
    ["no_typographic_dash", "no_typographic_dash"],
  );
  assert.equal(findings[0].line, 1);
  assert.equal(findings[1].line, 2);
  assert.deepEqual(rulesFor("docs/example.md", "Plain - hyphen.\n"), []);
});

test("no_shape_in_symbol_names rejects vague shape and slop symbol names", () => {
  assert.deepEqual(
    rulesFor("app/control.blood", "fn strict_checkin_shape() -> bool { true }\n"),
    ["no_shape_in_symbol_names"],
  );
  assert.deepEqual(
    rulesFor("app/ui.blood", "struct SlopRow { value: u64 }\n"),
    ["no_shape_in_symbol_names"],
  );
  assert.deepEqual(
    rulesFor("app/ui.blood", 'let copy = "the shape of the graph"\n'),
    [],
  );
});

test("no_debug_output_in_product blocks dbg and raw OS printing outside tests", () => {
  assert.deepEqual(
    rulesFor("app/ui.blood", "fn inspect(x: u64) { dbg(x) }\n"),
    ["no_debug_output_in_product"],
  );
  assert.deepEqual(
    rulesFor("app/ui.blood", 'fn inspect() { std.os.print("debug") }\n'),
    ["no_debug_output_in_product"],
  );
  assert.deepEqual(
    rulesFor("app/ui_tests.blood", "fn inspect(x: u64) { dbg(x) }\n"),
    [],
  );
});

test("require_overflow_wrap_reason demands an explicit reason comment", () => {
  assert.deepEqual(
    rulesFor("app/model.blood", "@overflow(wrap)\nfn checksum(a: u64) -> u64 { a + 1 }\n"),
    ["require_overflow_wrap_reason"],
  );
  assert.deepEqual(
    rulesFor(
      "app/model.blood",
      "// Reason: wrapping hash arithmetic is the specified checksum step.\n@overflow(wrap)\nfn checksum(a: u64) -> u64 { a + 1 }\n",
    ),
    [],
  );
});

test("normalizeReport accepts Blood schema v1 findings and dead-code lists", () => {
  const findings = normalizeReport({
    schema_version: 1,
    count: 1,
    findings: [
      {
        rule: "unmarked_copy",
        severity: "advice",
        def_name: "p.sample",
        span: { file: "p/a.blood", line: 3, col: 1 },
        message: "missing derive",
        suggestion: "add @derive(Copy)",
      },
    ],
    dead: {
      dead: [{ name: "p.unused", kind: "fn", file: "p/a.blood", line: 9, lines: 4 }],
    },
  });
  assert.deepEqual(
    findings.map((finding) => [finding.rule, finding.severity, finding.file, finding.line]),
    [
      ["unmarked_copy", "advice", "p/a.blood", 3],
      ["dead_code", "error", "p/a.blood", 9],
    ],
  );
});

test("normalizeReport surfaces compiler diagnostics from failed Blood lint runs", () => {
  const findings = normalizeReport({
    ok: false,
    stage: "check",
    diagnostics: ["[access] rejected view_escapes at app/ui.blood:1:1"],
  });
  assert.equal(findings.length, 1);
  assert.equal(findings[0].rule, "check_error");
  assert.equal(findings[0].severity, "error");
  assert.match(findings[0].message, /view_escapes/);
});
