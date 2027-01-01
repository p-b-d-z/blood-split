#!/usr/bin/env python3
"""Manage the canonical Blood toolchain version and dependent references.

Canonical source of truth: the `toolchain: "X.Y.Z"` pin in the repo manifest
(`workspace.blood`, or `package.blood` for standalone packages). This matches
official Blood 0.0.30 conventions (`blood toolchain use X.Y.Z`; `.blood-version`
is retired).

All other current-version references are declared explicitly in
`scripts/blood-version.json` as literal text templates with `{version}` and
`{sha256}` placeholders. Historical mentions stay untouched.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

VERSION_RE = re.compile(r"^\d+\.\d+\.\d+$")
TOOLCHAIN_RE = re.compile(r'(?m)^(\s*toolchain:\s*")([^"]*)(")')
PLACEHOLDER_RE = re.compile(r"(\{version\}|\{sha256\})")
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
LOCK_BLOCK_RE = re.compile(r"LockedDep\s*\{(?P<body>.*?)\n\s*\}", re.S)
LOCK_URL_RE = re.compile(r'url:\s*"([^"]+)"')
LOCK_REF_RE = re.compile(r'ref:\s*"([^"]+)"')
LOCK_NAME_RE = re.compile(r'name:\s*"([^"]+)"')
BLOOD_URL_RE = re.compile(r"^https://github\.com/anomalyco/blood(?:\.git)?$")


class ConfigError(Exception):
    pass


def read_exact(path: Path) -> str:
    with path.open("r", encoding="utf-8", newline="") as handle:
        return handle.read()


def write_exact(path: Path, text: str) -> None:
    with path.open("w", encoding="utf-8", newline="") as handle:
        handle.write(text)


def load_config(root: Path) -> dict:
    path = root / "scripts" / "blood-version.json"
    if not path.is_file():
        raise ConfigError(f"missing {path}")
    try:
        config = json.loads(path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        raise ConfigError(f"{path}: invalid JSON: {exc}") from exc
    if config.get("schema") != 1:
        raise ConfigError(f"{path}: expected schema: 1")
    if not isinstance(config.get("canonical"), str):
        raise ConfigError(f"{path}: canonical manifest path is required")
    return config


def manifest_toolchain(path: Path) -> tuple[str, int, re.Match | None]:
    if not path.is_file():
        raise ConfigError(f"manifest not found: {path}")
    text = read_exact(path)
    matches = list(TOOLCHAIN_RE.finditer(text))
    if len(matches) != 1:
        raise ConfigError(f"{path}: expected exactly one `toolchain: \"X.Y.Z\"` pin, found {len(matches)}")
    match = matches[0]
    version = match.group(2)
    if not VERSION_RE.match(version):
        raise ConfigError(f"{path}: invalid toolchain version {version!r} (expected X.Y.Z without a leading v)")
    line = text.count("\n", 0, match.start()) + 1
    return version, line, match


def canonical_version(root: Path, config: dict) -> str:
    version, _line, _match = manifest_toolchain(root / config["canonical"])
    return version


def lock_entries(config: dict) -> list[dict]:
    out = []
    for item in config.get("locks", []):
        if isinstance(item, str):
            out.append({"path": item, "dir": str(Path(item).parent) if Path(item).parent != Path(".") else "."})
        elif isinstance(item, dict) and isinstance(item.get("path"), str):
            default_dir = str(Path(item["path"]).parent)
            out.append({"path": item["path"], "dir": item.get("dir", default_dir)})
        else:
            raise ConfigError(f"invalid lock entry: {item!r}")
    return out


def load_checksums(root: Path, config: dict) -> dict[tuple[str, str], str]:
    rel = config.get("checksums")
    if not rel:
        if config.get("docker"):
            raise ConfigError("docker checks are configured but no checksums file is declared")
        return {}
    path = root / rel
    if not path.is_file():
        raise ConfigError(f"missing checksum file: {rel}")
    checksums: dict[tuple[str, str], str] = {}
    for lineno, raw in enumerate(read_exact(path).splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        if len(parts) != 3:
            raise ConfigError(f"{rel}:{lineno}: expected `<version> <platform> <sha256>`")
        version, platform, digest = parts
        if not VERSION_RE.match(version):
            raise ConfigError(f"{rel}:{lineno}: invalid version {version!r}")
        if not SHA256_RE.match(digest):
            raise ConfigError(f"{rel}:{lineno}: invalid sha256 {digest!r}")
        key = (version, platform)
        if key in checksums and checksums[key] != digest:
            raise ConfigError(f"{rel}:{lineno}: conflicting checksum for {version} {platform}")
        checksums[key] = digest
    return checksums


def compile_template(template: str) -> tuple[re.Pattern[str], list[str]]:
    parts = PLACEHOLDER_RE.split(template)
    pieces: list[str] = []
    kinds: list[str] = []
    for index, part in enumerate(parts):
        if index % 2 == 0:
            pieces.append(re.escape(part))
        elif part == "{version}":
            kinds.append("version")
            pieces.append(r"(\d+\.\d+\.\d+)")
        elif part == "{sha256}":
            kinds.append("sha256")
            pieces.append(r"([0-9a-fA-F]{64})")
        else:
            raise ConfigError(f"unknown placeholder {part!r} in template {template!r}")
    return re.compile("".join(pieces), re.MULTILINE), kinds


def fill_template(template: str, values: dict[str, str]) -> str:
    def_replacements = {"{version}": values.get("version", ""), "{sha256}": values.get("sha256", "")}
    out = template
    for marker, value in def_replacements.items():
        if marker in out:
            if not value:
                raise ConfigError(f"template {template!r} needs {marker} but no value is available")
            out = out.replace(marker, value)
    return out


def template_issues(
    root: Path,
    rel: str,
    template: str,
    values: dict[str, str],
    source: str,
    count: int | None = None,
) -> tuple[list[str], str | None]:
    path = root / rel
    if not path.is_file():
        return [f"{rel}: file referenced by {source} does not exist"], None
    text = read_exact(path)
    pattern, kinds = compile_template(template)
    matches = list(pattern.finditer(text))
    expected_text = fill_template(template, values)
    issues: list[str] = []
    if not matches:
        issues.append(f"{rel}: missing reference for {source} template {template!r} (expected {expected_text!r})")
        return issues, text
    if count is not None and len(matches) != count:
        issues.append(f"{rel}: expected {count} match(es) for {source} template {template!r}, found {len(matches)}")
    for match in matches:
        line = text.count("\n", 0, match.start()) + 1
        for index, kind in enumerate(kinds, 1):
            found = match.group(index)
            expected = values[kind]
            if kind == "sha256":
                same = found.lower() == expected.lower()
            else:
                same = found == expected
            if not same:
                issues.append(
                    f"{rel}:{line}: found {match.group(0)!r}, expected {expected_text!r} ({source})"
                )
                break
    return issues, text


def collect_check_issues(root: Path, config: dict, version: str) -> tuple[list[str], dict[str, int]]:
    issues: list[str] = []
    counts = {"manifests": 0, "locks": 0, "docker": 0, "rules": 0}

    manifests = list(config.get("manifests", []))
    if config["canonical"] not in manifests:
        manifests.insert(0, config["canonical"])
    for rel in manifests:
        path = root / rel
        counts["manifests"] += 1
        try:
            found, line, _match = manifest_toolchain(path)
        except ConfigError as exc:
            issues.append(str(exc))
            continue
        if found != version:
            issues.append(f"{rel}:{line}: toolchain pin is {found}, expected {version}")

    checksums: dict[tuple[str, str], str] = {}
    if config.get("docker"):
        try:
            checksums = load_checksums(root, config)
        except ConfigError as exc:
            issues.append(str(exc))
            checksums = {}

    for entry in config.get("docker", []):
        rel = entry.get("file")
        platform = entry.get("platform")
        templates = entry.get("templates")
        if not isinstance(rel, str) or not isinstance(platform, str) or not isinstance(templates, list) or not templates:
            raise ConfigError(f"invalid docker entry: {entry!r}")
        joined = "".join(templates)
        if "{version}" not in joined or "{sha256}" not in joined:
            raise ConfigError(f"docker entry for {rel} must include both {{version}} and {{sha256}} templates")
        counts["docker"] += 1
        expected_sha = checksums.get((version, platform))
        if expected_sha is None:
            issues.append(
                f"{config.get('checksums', 'checksum file')}: missing checksum for Blood {version} "
                f"platform {platform}; add the official release SHA256SUMS.txt entry (do not guess)"
            )
            continue
        values = {"version": version, "sha256": expected_sha}
        for template in templates:
            if not isinstance(template, str):
                raise ConfigError(f"invalid docker template in {entry!r}")
            found_issues, _text = template_issues(root, rel, template, values, f"docker {rel}")
            issues.extend(found_issues)

    for rule in config.get("rules", []):
        rel = rule.get("file")
        template = rule.get("template")
        if not isinstance(rel, str) or not isinstance(template, str):
            raise ConfigError(f"invalid rule entry: {rule!r}")
        if "{version}" not in template:
            raise ConfigError(f"rule for {rel} must contain {{version}}")
        if "{sha256}" in template:
            raise ConfigError(f"rule for {rel} must not contain {{sha256}}; use a docker entry")
        if not isinstance(rule.get("reason", ""), str):
            raise ConfigError(f"invalid reason in rule for {rel}")
        counts["rules"] += 1
        found_issues, _text = template_issues(
            root,
            rel,
            template,
            {"version": version},
            rule.get("reason") or f"rule in {rel}",
            rule.get("count"),
        )
        issues.extend(found_issues)

    expected_ref = f"refs/tags/v{version}"
    for lock in lock_entries(config):
        rel = lock["path"]
        path = root / rel
        if not path.is_file():
            issues.append(f"{rel}: lock file does not exist")
            continue
        text = read_exact(path)
        blood_refs = 0
        for block in LOCK_BLOCK_RE.finditer(text):
            body = block.group("body")
            url_match = LOCK_URL_RE.search(body)
            if not url_match or not BLOOD_URL_RE.match(url_match.group(1)):
                continue
            ref_match = LOCK_REF_RE.search(body)
            if not ref_match:
                continue
            blood_refs += 1
            ref = ref_match.group(1)
            if ref != expected_ref:
                name_match = LOCK_NAME_RE.search(body)
                name = name_match.group(1) if name_match else "?"
                line = text.count("\n", 0, block.start()) + 1 + body[: ref_match.start()].count("\n")
                issues.append(
                    f"{rel}:{line}: Blood dependency {name!r} ref is {ref}, expected {expected_ref}"
                )
        counts["locks"] += 1
        _ = blood_refs

    return issues, counts


def cmd_show(root: Path, config: dict, as_json: bool) -> int:
    version = canonical_version(root, config)
    if not as_json:
        print(version)
        return 0
    payload = {
        "version": version,
        "canonical": config["canonical"],
        "manifests": config.get("manifests", []),
        "locks": [entry["path"] for entry in lock_entries(config)],
        "docker": config.get("docker", []),
        "checksums": config.get("checksums"),
        "rules": len(config.get("rules", [])),
        "historical": config.get("historical", []),
    }
    print(json.dumps(payload, indent=2))
    return 0


def cmd_check(root: Path, config: dict) -> int:
    version = canonical_version(root, config)
    issues, counts = collect_check_issues(root, config, version)
    if issues:
        print(
            f"Blood version check failed (canonical {version} from {config['canonical']}):",
            file=sys.stderr,
        )
        for issue in issues:
            print(f"  drift: {issue}", file=sys.stderr)
        print("  hint: run scripts/blood-version.sh sync after reviewing the diff", file=sys.stderr)
        return 1
    print(
        f"ok: Blood {version} references in sync "
        f"(manifests={counts['manifests']}, locks={counts['locks']}, "
        f"docker={counts['docker']}, rules={counts['rules']})"
    )
    return 0


def apply_ops(root: Path, ops_by_file: dict[str, list[dict]], dry_run: bool) -> list[str]:
    rendered: dict[str, str] = {}
    changed: list[str] = []
    original: dict[str, str] = {}
    for rel, ops in ops_by_file.items():
        path = root / rel
        if not path.is_file():
            raise ConfigError(f"{rel}: file referenced by version rules does not exist")
        text = read_exact(path)
        original[rel] = text
        current = text
        for op in ops:
            pattern, _kinds = compile_template(op["template"])
            matches = list(pattern.finditer(current))
            if not matches:
                raise ConfigError(
                    f"{rel}: no match for template {op['template']!r}; update scripts/blood-version.json before syncing"
                )
            expected_count = op.get("count")
            if expected_count is not None and len(matches) != expected_count:
                raise ConfigError(
                    f"{rel}: expected {expected_count} match(es) for template {op['template']!r}, found {len(matches)}"
                )
            expected_text = fill_template(op["template"], op["values"])
            new_current = pattern.sub(lambda _match: expected_text, current)
            if new_current != current:
                if op.get("kind") == "manifest":
                    pass
                current = new_current
        rendered[rel] = current
        if current != text:
            changed.append(rel)
    if dry_run:
        for rel in changed:
            print(f"would update: {rel}")
        return changed
    for rel in changed:
        write_exact(root / rel, rendered[rel])
        print(f"updated: {rel}")
    return changed


def update_lock(root: Path, lock: dict, version: str) -> None:
    directory = root / lock["dir"]
    script = root / "scripts" / "blood.sh"
    if script.is_file():
        command = ["bash", str(script), "pkg", "update"]
    else:
        blood = os.environ.get("BLOOD") or shutil.which("blood")
        if not blood:
            candidate = Path.home() / ".blood" / "bin" / "blood"
            if candidate.is_file():
                blood = str(candidate)
        if not blood:
            raise ConfigError(
                "cannot update lock: Blood was not found; set BLOOD or install Blood on PATH"
            )
        command = [blood, "pkg", "update"]
    env = os.environ.copy()
    env["BLOOD_TOOLCHAIN"] = version
    env["BLOOD_TOOLCHAIN_AUTO"] = "0"
    hint = f"(cd {lock['dir']} && BLOOD_TOOLCHAIN={version} BLOOD_TOOLCHAIN_AUTO=0 bash scripts/blood.sh pkg update)"
    print(f"refreshing {lock['path']} via official package command in {lock['dir']} ...")
    result = subprocess.run(command, cwd=directory, env=env)
    if result.returncode != 0:
        raise ConfigError(
            f"official lock refresh failed for {lock['path']} (exit {result.returncode}); run: {hint}"
        )
    issues, _counts = collect_check_issues(root, load_config(root), version)
    lock_issues = [issue for issue in issues if issue.startswith(f"{lock['path']}:")]
    if lock_issues:
        raise ConfigError(
            f"{lock['path']} still has stale Blood refs after pkg update: {lock_issues[0]}; run: {hint}"
        )


def cmd_sync(root: Path, config: dict, dry_run: bool, no_locks: bool) -> int:
    version = canonical_version(root, config)
    checksums: dict[tuple[str, str], str] = {}
    if config.get("docker"):
        checksums = load_checksums(root, config)

    ops_by_file: dict[str, list[dict]] = {}

    manifests = list(config.get("manifests", []))
    if config["canonical"] not in manifests:
        manifests.insert(0, config["canonical"])
    for rel in manifests:
        _found, _line, _match = manifest_toolchain(root / rel)
        ops_by_file.setdefault(rel, []).append(
            {
                "kind": "manifest",
                "template": 'toolchain: "{version}"',
                "values": {"version": version},
            }
        )

    for entry in config.get("docker", []):
        rel = entry["file"]
        platform = entry["platform"]
        expected_sha = checksums.get((version, platform))
        if expected_sha is None:
            raise ConfigError(
                f"{config.get('checksums', 'checksum file')}: missing checksum for Blood {version} "
                f"platform {platform}; add the official release SHA256SUMS.txt entry before syncing"
            )
        values = {"version": version, "sha256": expected_sha}
        for template in entry["templates"]:
            ops_by_file.setdefault(rel, []).append(
                {"kind": "docker", "template": template, "values": values}
            )

    for rule in config.get("rules", []):
        ops_by_file.setdefault(rule["file"], []).append(
            {
                "kind": "rule",
                "template": rule["template"],
                "values": {"version": version},
                "count": rule.get("count"),
            }
        )

    changed = apply_ops(root, ops_by_file, dry_run)

    stale_locks: list[dict] = []
    issues, _counts = collect_check_issues(root, config, version)
    for lock in lock_entries(config):
        prefix = f"{lock['path']}:"
        if any(issue.startswith(prefix) for issue in issues):
            stale_locks.append(lock)

    if stale_locks:
        for lock in stale_locks:
            if dry_run:
                print(
                    f"would refresh lock: {lock['path']} via official `pkg update` "
                    f"(BLOOD_TOOLCHAIN={version})"
                )
            elif no_locks:
                hint = (
                    f"(cd {lock['dir']} && BLOOD_TOOLCHAIN={version} BLOOD_TOOLCHAIN_AUTO=0 "
                    f"bash scripts/blood.sh pkg update)"
                )
                print(
                    f"error: {lock['path']} still has stale Blood refs; --no-locks skipped refresh. Run: {hint}",
                    file=sys.stderr,
                )
                return 1
            else:
                update_lock(root, lock, version)
                changed.append(lock["path"])

    if dry_run:
        if not changed:
            print(f"Blood {version}: already in sync")
        else:
            print(f"Blood {version}: previewed {len(changed)} file(s); rerun without --dry-run to write")
        return 0

    if not changed:
        print(f"Blood {version}: already in sync")
    else:
        print(f"Blood {version}: synced {len(changed)} file(s)")
    return 0


def cmd_set(root: Path, config: dict, version: str) -> int:
    if not VERSION_RE.match(version):
        raise ConfigError(f"invalid version {version!r} (expected X.Y.Z without a leading v)")
    path = root / config["canonical"]
    _found, _line, match = manifest_toolchain(path)
    text = read_exact(path)
    # Re-locate on current text to get exact offsets.
    matches = list(TOOLCHAIN_RE.finditer(text))
    if len(matches) != 1:
        raise ConfigError(f"{path}: expected exactly one toolchain pin")
    match = matches[0]
    new_text = text[: match.start(2)] + version + text[match.end(2) :]
    if new_text != text:
        write_exact(path, new_text)
        print(f"updated canonical {config['canonical']}: Blood {version}")
    else:
        print(f"canonical {config['canonical']} already at Blood {version}")
    print("next: run scripts/blood-version.sh sync, review the diff, then scripts/blood-version.sh check")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="blood-version.sh",
        description="Show, check, sync or set the canonical Blood version references.",
    )
    parser.add_argument("--root", help="repository root (default: parent of scripts/)")
    sub = parser.add_subparsers(dest="command", required=True)

    show = sub.add_parser("show", help="print the canonical version")
    show.add_argument("--json", action="store_true", help="print resolved config and references as JSON")

    sub.add_parser("check", help="verify all configured references match the canonical version")

    sync = sub.add_parser("sync", help="update all configured references from the canonical version")
    sync.add_argument("--dry-run", action="store_true", help="show what would change without writing")
    sync.add_argument("--write", action="store_true", help="accepted for explicitness; sync writes by default")
    sync.add_argument("--no-locks", action="store_true", help="skip refreshing package.lock via official pkg update")

    setp = sub.add_parser("set", help="set the canonical manifest toolchain pin")
    setp.add_argument("version")

    args = parser.parse_args(argv)
    default_root = Path(__file__).resolve().parent.parent
    root = Path(args.root).resolve() if args.root else default_root
    try:
        config = load_config(root)
        if args.command == "show":
            return cmd_show(root, config, args.json)
        if args.command == "check":
            return cmd_check(root, config)
        if args.command == "sync":
            return cmd_sync(root, config, args.dry_run, args.no_locks)
        if args.command == "set":
            return cmd_set(root, config, args.version)
        raise ConfigError(f"unknown command {args.command}")
    except ConfigError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
