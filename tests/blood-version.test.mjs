import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { cp, mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");

function fill(template, version, sha256 = "") {
  return template.replaceAll("{version}", version).replaceAll("{sha256}", sha256);
}

async function makeFixture(t) {
  const config = JSON.parse(await readFile(path.join(ROOT, "scripts/blood-version.json"), "utf8"));
  const dir = await mkdtemp(path.join(os.tmpdir(), "blood-version-test-"));
  t.after(() => rm(dir, { recursive: true, force: true }));
  const copy = async (rel) => {
    const target = path.join(dir, rel);
    await mkdir(path.dirname(target), { recursive: true });
    await cp(path.join(ROOT, rel), target);
  };
  for (const rel of [
    "scripts/blood-version.sh",
    "scripts/blood_version.py",
    "scripts/blood-version.json",
    "scripts/blood-checksums.txt",
  ]) {
    await copy(rel);
  }
  const lockPaths = (config.locks ?? []).map((lock) => (typeof lock === "string" ? lock : lock.path));
  const files = new Set([
    config.canonical,
    ...(config.manifests ?? []),
    ...lockPaths,
    ...(config.docker ?? []).map((entry) => entry.file),
    ...(config.rules ?? []).map((rule) => rule.file),
  ]);
  for (const rel of files) await copy(rel);
  const run = (...args) =>
    spawnSync("bash", [path.join(dir, "scripts/blood-version.sh"), ...args], { cwd: dir, encoding: "utf8" });
  return { dir, config, run };
}

async function canonicalVersion(fixture) {
  const show = fixture.run("show");
  assert.equal(show.status, 0, show.stderr);
  const version = show.stdout.trim();
  assert.match(version, /^\d+\.\d+\.\d+$/);
  return version;
}

test("blood-version show and check pass at the canonical version", async (t) => {
  const fixture = await makeFixture(t);
  const version = await canonicalVersion(fixture);
  const check = fixture.run("check");
  assert.equal(check.status, 0, check.stderr);
  assert.match(check.stdout, new RegExp(`ok: Blood ${version.replaceAll(".", "\\.")} references in sync`));
});

test("blood-version check detects drift, sync repairs it, and historical mentions stay intact", async (t) => {
  const fixture = await makeFixture(t);
  const version = await canonicalVersion(fixture);
  const rule = fixture.config.rules[0];
  const expected = fill(rule.template, version);
  const file = path.join(fixture.dir, rule.file);
  const original = await readFile(file, "utf8");
  assert.ok(original.includes(expected), `fixture ${rule.file} should contain the managed reference`);
  const historical = "<!-- historical Blood 0.0.26 mention -->\n";
  const drifted = original.replace(expected, expected.replaceAll(version, "9.9.9")) + historical;
  await writeFile(file, drifted);

  const failed = fixture.run("check");
  assert.notEqual(failed.status, 0, "check must fail when a managed reference drifts");
  const output = `${failed.stdout}${failed.stderr}`;
  assert.ok(output.includes(rule.file), output);
  assert.ok(output.includes("9.9.9"), output);

  const synced = fixture.run("sync");
  assert.equal(synced.status, 0, synced.stderr);
  const repaired = await readFile(file, "utf8");
  assert.ok(repaired.includes(expected), "sync restores the canonical reference");
  assert.ok(repaired.includes(historical), "historical mention is left untouched");
  assert.ok(!repaired.includes("9.9.9"), "drifted version is gone");
  assert.equal(fixture.run("check").status, 0, "check passes after sync");
});

test("blood-version check detects Docker checksum and version drift", async (t) => {
  const fixture = await makeFixture(t);
  if (!fixture.config.docker?.length) return;
  const version = await canonicalVersion(fixture);
  const docker = fixture.config.docker[0];
  const checksumText = await readFile(path.join(fixture.dir, fixture.config.checksums), "utf8");
  let expectedSha = null;
  for (const line of checksumText.split(/\r?\n/)) {
    if (!line || line.startsWith("#")) continue;
    const [entryVersion, platform, digest] = line.trim().split(/\s+/);
    if (entryVersion === version && platform === docker.platform) expectedSha = digest;
  }
  assert.ok(expectedSha, `checksum fixture must pin ${version} ${docker.platform}`);
  const shaTemplate = docker.templates.find((template) => template.includes("{sha256}"));
  assert.ok(shaTemplate, "docker config should include a {sha256} template");
  const file = path.join(fixture.dir, docker.file);
  const original = await readFile(file, "utf8");
  const expected = fill(shaTemplate, version, expectedSha);
  assert.ok(original.includes(expected), `fixture ${docker.file} should contain the pinned checksum`);
  await writeFile(file, original.replace(expected, fill(shaTemplate, version, "0".repeat(64))));

  const failed = fixture.run("check");
  assert.notEqual(failed.status, 0, "check must fail when the Docker checksum drifts");
  const output = `${failed.stdout}${failed.stderr}`;
  assert.ok(output.includes(docker.file), output);
  assert.ok(output.includes(expectedSha), output);

  const synced = fixture.run("sync");
  assert.equal(synced.status, 0, synced.stderr);
  const repaired = await readFile(file, "utf8");
  assert.ok(repaired.includes(expected), "sync restores the pinned checksum from the checksum file");
  assert.equal(fixture.run("check").status, 0, "check passes after sync");
});

test("blood-version check detects stale package.lock Blood refs without faking hashes", async (t) => {
  const fixture = await makeFixture(t);
  const version = await canonicalVersion(fixture);
  const ref = `refs/tags/v${version}`;
  for (const lock of fixture.config.locks ?? []) {
    const rel = typeof lock === "string" ? lock : lock.path;
    const file = path.join(fixture.dir, rel);
    const original = await readFile(file, "utf8");
    if (!original.includes("https://github.com/anomalyco/blood.git") || !original.includes(ref)) continue;
    await writeFile(file, original.replaceAll(ref, "refs/tags/v9.9.9"));
    const failed = fixture.run("check");
    assert.notEqual(failed.status, 0, "check must fail on stale lock refs");
    const output = `${failed.stdout}${failed.stderr}`;
    assert.ok(output.includes(rel), output);
    assert.ok(output.includes("refs/tags/v9.9.9"), output);
    assert.ok(output.includes(ref), output);
    await writeFile(file, original);
    assert.equal(fixture.run("check").status, 0, "restoring the lock ref restores check");
    return;
  }
  assert.fail("fixture has no lock file with Blood refs to test");
});
