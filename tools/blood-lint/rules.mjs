// Repository-owned anti-slop rules for Blood Split.
// These rules are intentionally source-level. Type-aware checks remain in `blood lint`.

export const CUSTOM_RULES = [
  "no_typographic_dash",
  "no_shape_in_symbol_names",
  "no_debug_output_in_product",
  "require_overflow_wrap_reason",
  "no_scratch_blood_files",
];

export const TEXT_EXTENSIONS = new Set([
  ".blood",
  ".md",
  ".mjs",
  ".js",
  ".json",
  ".jsonc",
  ".sh",
  ".yaml",
  ".yml",
  ".py",
  ".toml",
  ".svg",
  ".css",
  ".txt",
  ".c",
  ".h",
]);

const SKIP_DIRS = new Set([
  "node_modules",
  ".git",
  ".blood",
  ".deps",
  ".wrangler-home",
  ".idea",
  "dist",
  "target",
  ".runs",
  "__pycache__",
  "vendor",
]);

const SKIP_FILES = new Set(["package-lock.json", ".env", ".envrc"]);
const FORBIDDEN_SYMBOL_TERMS = ["shape", "slop"];

const SCRATCH_BLOOD_PARTS = /(?:^|[._-])(?:tmp|temp|scratch|wip|draft|orig|bak)(?:[._-]|$)/i;
const BACKUP_BLOOD_SUFFIX = /\.(?:orig|bak|rej|save)\.blood$/i;

export function shouldSkipDir(name) {
  return SKIP_DIRS.has(name);
}

// Blood package discovery compiles every non-test `.blood` file in a package, so a scratch file
// left beside product sources gets treated as product code. Flag obvious temporary names even
// though .gitignore hides them from status.
export function isScratchBloodFile(relativePath) {
  const base = relativePath.replaceAll("\\", "/").split("/").pop() ?? "";
  if (!base.endsWith(".blood")) return false;
  return SCRATCH_BLOOD_PARTS.test(base) || BACKUP_BLOOD_SUFFIX.test(base);
}

export function scratchBloodFinding(relativePath) {
  const file = relativePath.replaceAll("\\", "/");
  if (!isScratchBloodFile(file)) return null;
  return {
    source: "anti-slop",
    rule: "no_scratch_blood_files",
    severity: "error",
    file,
    line: 1,
    column: 1,
    message:
      "scratch or temporary Blood file would be auto-discovered by package tooling; move temporary benchmarks outside the package tree (for example /tmp/opencode) or delete the file",
    suggestion:
      "Keep throwaway .blood files outside app/ and vendor/ (for example under /tmp/opencode), and copy only reviewed code back into the package.",
  };
}

export function shouldScanFile(name) {
  const segments = name.replaceAll("\\", "/").split("/");
  if (segments.some((part) => SKIP_DIRS.has(part))) return false;
  const base = segments[segments.length - 1] ?? name;
  if (SKIP_FILES.has(base)) return false;
  if (base.startsWith(".env.") && base !== ".env.example") return false;
  return [...TEXT_EXTENSIONS].some((ext) => base.endsWith(ext));
}

function lineStarts(text) {
  const starts = [0];
  for (let i = 0; i < text.length; i += 1) {
    if (text[i] === "\n") starts.push(i + 1);
  }
  return starts;
}

function positionAt(starts, index) {
  let lo = 0;
  let hi = starts.length - 1;
  while (lo <= hi) {
    const mid = (lo + hi) >> 1;
    if (starts[mid] <= index) lo = mid + 1;
    else hi = mid - 1;
  }
  const lineIndex = Math.max(hi, 0);
  return { line: lineIndex + 1, column: index - starts[lineIndex] + 1 };
}

function makeFinding(rule, file, starts, index, message) {
  const { line, column } = positionAt(starts, Math.max(index, 0));
  return { source: "anti-slop", rule, severity: "error", file, line, column, message };
}

function isBloodFile(file) {
  return file.endsWith(".blood");
}

function isTestFile(file) {
  const base = file.split("/").pop() ?? file;
  return base.endsWith("_tests.blood") || base === "tests.blood";
}

function stripLineComment(line) {
  const at = line.indexOf("//");
  return at >= 0 ? line.slice(0, at) : line;
}

function findRuleMatches(text, regex) {
  const matches = [];
  let match = regex.exec(text);
  while (match !== null) {
    matches.push(match);
    if (match[0].length === 0) regex.lastIndex += 1;
    match = regex.exec(text);
  }
  return matches;
}

function scanTypographicDashes(text, file, starts) {
  const out = [];
  const re = /[\u2013\u2014]/g;
  for (const match of findRuleMatches(text, re)) {
    const name = match[0] === "\u2014" ? "em dash" : "en dash";
    out.push(
      makeFinding(
        "no_typographic_dash",
        file,
        starts,
        match.index,
        `replace the ${name} with ASCII punctuation`,
      ),
    );
  }
  return out;
}

function scanSymbolNames(text, file, starts) {
  if (!isBloodFile(file)) return [];
  const out = [];
  const seen = new Set();
  const re = /\b(?:fn|struct|enum|trait|type|service|layer)\s+([A-Za-z_][A-Za-z0-9_]*)/g;
  let offset = 0;
  for (const line of text.split("\n")) {
    const code = stripLineComment(line);
    re.lastIndex = 0;
    for (const match of findRuleMatches(code, re)) {
      const name = match[1];
      const lower = name.toLowerCase();
      const term = FORBIDDEN_SYMBOL_TERMS.find((item) => lower.includes(item));
      if (!term) continue;
      const key = `${offset + match.index}:${name}`;
      if (seen.has(key)) continue;
      seen.add(key);
      out.push(
        makeFinding(
          "no_shape_in_symbol_names",
          file,
          starts,
          offset + match.index,
          `rename symbol "${name}" for its domain role; "${term}" names structure, not ownership`,
        ),
      );
    }
    offset += line.length + 1;
  }
  return out;
}

function scanDebugOutput(text, file, starts) {
  if (!isBloodFile(file) || isTestFile(file)) return [];
  const out = [];
  const re = /\b(?:dbg\s*\(|std\.os\.(?:print|eprint)\s*\()/g;
  let offset = 0;
  for (const line of text.split("\n")) {
    const code = stripLineComment(line);
    re.lastIndex = 0;
    for (const match of findRuleMatches(code, re)) {
      out.push(
        makeFinding(
          "no_debug_output_in_product",
          file,
          starts,
          offset + match.index,
          "do not leave ad-hoc debug output in product code; use the structured output boundary",
        ),
      );
    }
    offset += line.length + 1;
  }
  return out;
}

function scanOverflowWrapReasons(text, file, starts) {
  if (!isBloodFile(file)) return [];
  const out = [];
  const lines = text.split("\n");
  let offset = 0;
  for (let i = 0; i < lines.length; i += 1) {
    const at = lines[i].indexOf("@overflow(wrap)");
    if (at >= 0) {
      const context = [lines[i - 2] ?? "", lines[i - 1] ?? "", lines[i]].join("\n");
      if (!/\/\/\s*reason\s*:/i.test(context)) {
        out.push(
          makeFinding(
            "require_overflow_wrap_reason",
            file,
            starts,
            offset + at,
            "add a `// Reason: ...` comment before `@overflow(wrap)` explaining why wrapping arithmetic is intended",
          ),
        );
      }
    }
    offset += lines[i].length + 1;
  }
  return out;
}

export function scanText(relativePath, text) {
  const file = relativePath.replaceAll("\\", "/");
  const starts = lineStarts(text);
  return [
    ...scanTypographicDashes(text, file, starts),
    ...scanSymbolNames(text, file, starts),
    ...scanDebugOutput(text, file, starts),
    ...scanOverflowWrapReasons(text, file, starts),
  ];
}
