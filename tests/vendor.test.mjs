import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import {
  cpSync,
  existsSync,
  mkdtempSync,
  readFileSync,
  readdirSync,
  rmSync,
  statSync,
  writeFileSync,
} from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const SCRIPT = path.join(ROOT, "scripts", "refresh-vendor.sh");

function runVendor(args, options = {}) {
  return spawnSync("bash", [SCRIPT, ...args], {
    cwd: ROOT,
    encoding: "utf8",
    maxBuffer: 32 * 1024 * 1024,
    ...options,
  });
}

function copyRepoVendorForTest(tempRoot) {
  cpSync(path.join(ROOT, "vendor"), path.join(tempRoot, "vendor"), { recursive: true });
  cpSync(path.join(ROOT, "workspace.blood"), path.join(tempRoot, "workspace.blood"));
  const versionFile = path.join(ROOT, ".blood-version");
  if (existsSync(versionFile)) {
    cpSync(versionFile, path.join(tempRoot, ".blood-version"));
  }
}

function listRelativeFiles(dir, base = dir, out = []) {
  for (const entry of readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) listRelativeFiles(full, base, out);
    else if (entry.isFile()) out.push(path.relative(base, full).replaceAll("\\", "/"));
  }
  return out.sort();
}

function assertTreesEqual(actual, expected) {
  assert.deepEqual(listRelativeFiles(actual), listRelativeFiles(expected));
  for (const rel of listRelativeFiles(expected)) {
    assert.deepEqual(
      readFileSync(path.join(actual, rel)),
      readFileSync(path.join(expected, rel)),
      `file differs: ${rel}`,
    );
  }
}

function uiPatchFiles() {
  const dir = path.join(ROOT, "vendor", "patches", "blood-ui");
  return readdirSync(dir)
    .filter((name) => name.endsWith(".patch"))
    .sort()
    .map((name) => path.join(dir, name));
}

test("vendored packages are listed in manifest and current tree passes check", () => {
  const manifest = JSON.parse(readFileSync(path.join(ROOT, "vendor", "manifest.json"), "utf8"));
  const names = manifest.packages.map((pkg) => pkg.name).sort();
  const dirs = readdirSync(path.join(ROOT, "vendor"), { withFileTypes: true })
    .filter((entry) => entry.isDirectory() && entry.name !== "patches")
    .map((entry) => entry.name)
    .sort();
  assert.deepEqual(names, dirs);
  for (const pkg of manifest.packages) {
    assert.ok(existsSync(path.join(ROOT, pkg.vendor_path)), `missing ${pkg.vendor_path}`);
    for (const patch of pkg.patches) {
      assert.ok(existsSync(path.join(ROOT, patch)), `missing patch ${patch}`);
    }
  }

  const result = runVendor(["--check"]);
  assert.equal(
    result.status,
    0,
    `refresh-vendor.sh --check failed:\n${result.stdout}${result.stderr}`,
  );
  assert.match(result.stdout, /ok: first-party vendor tree matches/);
});

test("drift in a temporary vendor copy is detected", (t) => {
  const tempRoot = mkdtempSync(path.join(os.tmpdir(), "blood-split-vendor-drift-"));
  t.after(() => rmSync(tempRoot, { recursive: true, force: true }));
  copyRepoVendorForTest(tempRoot);

  const baseline = runVendor(["--root", tempRoot, "--check"]);
  assert.equal(baseline.status, 0, `${baseline.stdout}${baseline.stderr}`);

  const button = path.join(tempRoot, "vendor", "ui", "kit", "button.blood");
  writeFileSync(button, readFileSync(button, "utf8") + "\n// local drift\n");
  const firstParty = runVendor(["--root", tempRoot, "--check"]);
  assert.notEqual(firstParty.status, 0, "first-party drift must fail --check");
  assert.match(firstParty.stderr, /vendor\/ui differs from Blood/);
  assert.match(firstParty.stderr, /local drift/);

  writeFileSync(button, readFileSync(button, "utf8").replace("\n// local drift\n", ""));
  const mp4 = path.join(tempRoot, "vendor", "mp4", "package.blood");
  writeFileSync(mp4, readFileSync(mp4, "utf8") + "\n// third-party drift\n");
  const thirdParty = runVendor(["--root", tempRoot, "--check"]);
  assert.notEqual(thirdParty.status, 0, "third-party drift must fail --check");
  assert.match(thirdParty.stderr, /third-party vendor file content changed/);
  assert.match(thirdParty.stderr, /vendor\/mp4\/package\.blood/);
});

test("blood-ui patches apply cleanly with patch -p1 and git apply", (t) => {
  const tempRoot = mkdtempSync(path.join(os.tmpdir(), "blood-split-vendor-patch-"));
  t.after(() => rmSync(tempRoot, { recursive: true, force: true }));
  const patches = uiPatchFiles();
  assert.ok(patches.length > 0, "expected explicit blood-ui patch files");

  const clean = path.join(tempRoot, "clean");
  const viaPatch = path.join(tempRoot, "via-patch");
  const viaGit = path.join(tempRoot, "via-git");
  cpSync(path.join(ROOT, "vendor", "ui"), clean, { recursive: true });
  // Reverse-applying every patch reconstructs the clean upstream pkg/ui tree.
  for (const patch of [...patches].reverse()) {
    const result = spawnSync(
      "patch",
      ["-R", "-p1", "--batch", "--fuzz=0", "--silent", "--no-backup-if-mismatch", "-d", clean],
      { input: readFileSync(patch, "utf8"), encoding: "utf8" },
    );
    assert.equal(result.status, 0, `reverse patch failed for ${patch}:\n${result.stdout}${result.stderr}`);
  }
  cpSync(clean, viaPatch, { recursive: true });
  cpSync(clean, viaGit, { recursive: true });

  for (const patch of patches) {
    const byPatch = spawnSync(
      "patch",
      ["-p1", "--batch", "--forward", "--fuzz=0", "--silent", "--no-backup-if-mismatch", "-d", viaPatch],
      { input: readFileSync(patch, "utf8"), encoding: "utf8" },
    );
    assert.equal(byPatch.status, 0, `patch -p1 failed for ${patch}:\n${byPatch.stdout}${byPatch.stderr}`);

    const byGit = spawnSync("git", ["apply", patch], {
      cwd: viaGit,
      encoding: "utf8",
    });
    assert.equal(byGit.status, 0, `git apply failed for ${patch}:\n${byGit.stdout}${byGit.stderr}`);
  }

  assertTreesEqual(viaPatch, path.join(ROOT, "vendor", "ui"));
  assertTreesEqual(viaGit, path.join(ROOT, "vendor", "ui"));
  assert.ok(statSync(path.join(viaPatch, "package.blood")).isFile());
});
