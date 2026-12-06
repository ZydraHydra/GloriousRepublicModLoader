#!/usr/bin/env python3
"""
Generate a Steam Workshop BBCode changelog from Git commits between tags.

Usage:
  python scripts/generate_steam_changelog.py --out build/steam_changelog.txt
  python scripts/generate_steam_changelog.py --tag v2.1.1 --vdf workshop_build.vdf
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

CATEGORY_ORDER = [
    ("feat", "New Features"),
    ("fix", "Bug Fixes"),
    ("perf", "Performance Improvements"),
    ("refactor", "Internal & Refactoring"),
    ("docs", "Documentation"),
    ("other", "Other Changes"),
]

CONVENTIONAL_RE = re.compile(
    r"^(?P<type>[a-zA-Z]+)(?:\((?P<scope>[^)]+)\))?(?P<breaking>!)?:\s*(?P<desc>.+)$"
)
PR_SUFFIX_RE = re.compile(r"\s*\(#\d+\)\s*$")


def run_git(args: list[str]) -> str:
    res = subprocess.run(
        ["git", *args],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if res.returncode != 0:
        return ""
    return res.stdout.strip()


def resolve_tag_range(explicit_tag: str | None) -> tuple[str, str, str]:
    """Returns (display_version, git_range, prev_tag)."""
    current_ref = explicit_tag or run_git(["describe", "--tags", "--exact-match", "HEAD"])
    if not current_ref:
        current_ref = "HEAD"

    display_version = current_ref if current_ref != "HEAD" else (
        run_git(["describe", "--tags", "--always"]) or "Unreleased"
    )

    parent_ref = f"{current_ref}^" if current_ref != "HEAD" else "HEAD"
    prev_tag = run_git(["describe", "--tags", "--abbrev=0", parent_ref])

    git_range = f"{prev_tag}..{current_ref}" if prev_tag else current_ref
    return display_version, git_range, prev_tag


def collect_commits(git_range: str) -> list[tuple[str, str]]:
    """Returns list of (subject, body) tuples excluding merge commits."""
    raw = run_git(["log", git_range, "--no-merges", "--pretty=format:%s%x1f%b%x1e"])
    if not raw:
        return []

    commits: list[tuple[str, str]] = []
    for record in raw.split("\x1e"):
        record = record.strip()
        if not record:
            continue
        parts = record.split("\x1f", 1)
        subject = parts[0].strip()
        body = parts[1].strip() if len(parts) > 1 else ""
        if subject:
            commits.append((subject, body))
    return commits


def format_steam_bbcode(version: str, prev_tag: str, commits: list[tuple[str, str]]) -> str:
    buckets: dict[str, list[str]] = {key: [] for key, _ in CATEGORY_ORDER}

    for subject, _body in commits:
        # Skip automated release-bump and [skip ci] bot commits
        lower_subj = subject.lower()
        if lower_subj.startswith(("chore(release):", "release ", "bump version")) or "[skip ci]" in lower_subj:
            continue

        m = CONVENTIONAL_RE.match(subject)
        if m:
            ctype = m.group("type").lower()
            scope = (m.group("scope") or "").strip()
            breaking = bool(m.group("breaking"))
            desc = PR_SUFFIX_RE.sub("", m.group("desc")).strip()
            if desc:
                desc = desc[0].upper() + desc[1:]

            if ctype not in buckets:
                ctype = "other"

            prefix = "[b][BREAKING][/b] " if breaking else ""
            if scope:
                line = f"[*] {prefix}[b]{scope}:[/b] {desc}"
            else:
                line = f"[*] {prefix}{desc}"
            buckets[ctype].append(line)
        else:
            clean = PR_SUFFIX_RE.sub("", subject).strip()
            if clean:
                clean = clean[0].upper() + clean[1:]
                buckets["other"].append(f"[*] {clean}")

    lines: list[str] = [f"[h1]Glorious Republic Mod Loader — {version}[/h1]"]
    if prev_tag:
        lines.append(f"Changes since {prev_tag}:")
    lines.append("")

    has_any = False
    for key, title in CATEGORY_ORDER:
        entries = buckets[key]
        if not entries:
            continue
        has_any = True
        lines.append(f"[b]{title}[/b]")
        lines.append("[list]")
        lines.extend(entries)
        lines.append("[/list]")
        lines.append("")

    if not has_any:
        lines.append("[list]")
        lines.append("[*] Maintenance and build updates.")
        lines.append("[/list]")
        lines.append("")

    lines.append(
        "[url=https://github.com/ZydraHydra/GloriousRepublicModLoader/releases]"
        "Full Release Notes & Source on GitHub[/url]"
    )
    return "\n".join(lines).strip() + "\n"


def update_steamcmd_vdf(vdf_path: Path, changenote: str) -> None:
    """Replaces or inserts the \"changenote\" key in a SteamCMD workshop VDF file.

    SteamCMD's workshop_build_item parses KeyValues with UsesEscapeSequences=false:
    newlines inside quotes are preserved verbatim and '\"' cannot be escaped with '\\'.
    """
    sanitized = (
        changenote.replace("\r\n", "\n")
        .replace("\r", "\n")
        .replace('"', "'")
        .strip()
    )
    text = vdf_path.read_text(encoding="utf-8")
    pattern = re.compile(r'("changenote"\s+)"[^"]*"', re.IGNORECASE)
    if pattern.search(text):
        updated = pattern.sub(lambda m: f'{m.group(1)}"{sanitized}"', text, count=1)
    else:
        # Insert before the final closing brace
        idx = text.rfind("}")
        if idx == -1:
            raise ValueError(f"Invalid VDF file (missing closing brace): {vdf_path}")
        updated = text[:idx] + f'\t"changenote"\t\t"{sanitized}"\n' + text[idx:]
    vdf_path.write_text(updated, encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate Steam Workshop BBCode changelog from git log.")
    parser.add_argument("--tag", help="Target git tag (defaults to tag at HEAD or HEAD).")
    parser.add_argument("--out", type=Path, help="Output file path for the generated changelog.")
    parser.add_argument("--vdf", type=Path, help="Optional SteamCMD .vdf file to patch 'changenote' into.")
    args = parser.parse_args()

    version, git_range, prev_tag = resolve_tag_range(args.tag)
    commits = collect_commits(git_range)
    changelog = format_steam_bbcode(version, prev_tag, commits)

    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(changelog, encoding="utf-8")
        print(f"Wrote Steam changelog for {version} ({len(commits)} commits) -> {args.out}")
    else:
        sys.stdout.write(changelog)

    if args.vdf:
        update_steamcmd_vdf(args.vdf, changelog)
        print(f"Updated changenote in {args.vdf}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())