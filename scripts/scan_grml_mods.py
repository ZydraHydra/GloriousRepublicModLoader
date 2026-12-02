#!/usr/bin/env python3
"""Scan Steam Workshop (App 784150) for mods proclaiming GRML support.

Queries IPublishedFileService/QueryFiles/v1/ using STEAM_WEB_API_KEY, updates
config/grml_mods.json (preserving curated fields like status/in_collection),
and renders COMPATIBLE_MODS.md.

Usage:
    python scripts/scan_grml_mods.py
    python scripts/scan_grml_mods.py --render-only
    python scripts/scan_grml_mods.py --dry-run
    python scripts/scan_grml_mods.py --output-new /tmp/new_mods.json
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
import urllib.error
import urllib.parse
import urllib.request
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_REGISTRY = REPO_ROOT / "config" / "grml_mods.json"
DEFAULT_MARKDOWN = REPO_ROOT / "COMPATIBLE_MODS.md"

QUERY_FILES_URL = "https://api.steampowered.com/IPublishedFileService/QueryFiles/v1/"
PLAYER_SUMMARIES_URL = "https://api.steampowered.com/ISteamUser/GetPlayerSummaries/v2/"

SEARCH_TERMS = [
    "GRML",
    "Glorious Republic Mod Loader",
    "grml.json",
    "GrmlPluginInit",
]

KEYWORD_PATTERNS: list[tuple[str, re.Pattern[str]]] = [
    ("keyword:GRML", re.compile(r"\bGRML\b", re.IGNORECASE)),
    ("keyword:Glorious Republic Mod Loader", re.compile(r"Glorious\s+Republic\s+Mod\s+Loader", re.IGNORECASE)),
    ("keyword:grml.json", re.compile(r"grml\.json", re.IGNORECASE)),
    ("keyword:GrmlPluginInit", re.compile(r"GrmlPluginInit", re.IGNORECASE)),
]


def http_get_json(url: str, params: dict[str, Any], timeout: int = 30) -> dict[str, Any]:
    """Perform a GET request and decode JSON response."""
    query = urllib.parse.urlencode(params)
    req = urllib.request.Request(
        f"{url}?{query}",
        headers={"User-Agent": "GRML-Workshop-Scanner/1.0"},
    )
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8"))


def query_workshop_by_text(
    api_key: str,
    app_id: str,
    search_text: str,
    max_pages: int = 10,
) -> list[dict[str, Any]]:
    """Paginate through IPublishedFileService/QueryFiles/v1/ for a search term."""
    results: list[dict[str, Any]] = []
    cursor = "*"

    for _ in range(max_pages):
        params = {
            "key": api_key,
            "query_type": 1,  # k_PublishedFileQueryType_RankedByPublicationDate
            "appid": app_id,
            "search_text": search_text,
            "numperpage": 100,
            "cursor": cursor,
            "return_tags": 1,
            "return_children": 1,
            "return_metadata": 1,
        }
        payload = http_get_json(QUERY_FILES_URL, params)
        response = payload.get("response", {})
        details = response.get("publishedfiledetails", [])
        if not details:
            break

        results.extend(details)
        next_cursor = response.get("next_cursor", "")
        if not next_cursor or next_cursor == cursor or len(details) < 100:
            break
        cursor = next_cursor

    return results


def fetch_author_names(api_key: str, steam_ids: list[str]) -> dict[str, str]:
    """Resolve 64-bit SteamIDs to persona names in batches of 100."""
    names: dict[str, str] = {}
    unique_ids = sorted({sid for sid in steam_ids if sid})
    for i in range(0, len(unique_ids), 100):
        batch = unique_ids[i : i + 100]
        try:
            payload = http_get_json(
                PLAYER_SUMMARIES_URL,
                {"key": api_key, "steamids": ",".join(batch)},
            )
            players = payload.get("response", {}).get("players", [])
            for player in players:
                sid = str(player.get("steamid", ""))
                pname = str(player.get("personaname", ""))
                if sid and pname:
                    names[sid] = pname
        except (urllib.error.URLError, TimeoutError, json.JSONDecodeError) as exc:
            print(f"Warning: Could not resolve author names: {exc}", file=sys.stderr)
    return names


def evaluate_match(item: dict[str, Any], grml_workshop_id: str) -> tuple[bool, list[str]]:
    """Return (requires_grml, match_reasons) for a Steam Workshop item."""
    reasons: list[str] = []
    requires_grml = False

    children = item.get("children") or []
    for child in children:
        if str(child.get("publishedfileid", "")) == grml_workshop_id:
            requires_grml = True
            reasons.append("required_item")
            break

    tags = [str(t.get("tag", "")) for t in (item.get("tags") or []) if t.get("tag")]
    searchable_parts = [
        str(item.get("title", "")),
        str(item.get("short_description", "")),
        str(item.get("file_description", "")),
        " ".join(tags),
    ]
    haystack = "\n".join(searchable_parts)

    for label, pattern in KEYWORD_PATTERNS:
        if pattern.search(haystack):
            reasons.append(label)

    return requires_grml, reasons


def truncate_text(text: str, max_len: int = 160) -> str:
    """Collapse whitespace and truncate text for markdown/JSON summaries."""
    cleaned = re.sub(r"\s+", " ", text or "").strip()
    if len(cleaned) <= max_len:
        return cleaned
    return cleaned[: max_len - 1].rstrip() + "…"


def escape_md_cell(text: str) -> str:
    """Escape pipe characters and newlines for Markdown table cells."""
    return re.sub(r"\s+", " ", text or "").replace("|", "\\|").strip()


def format_utc_date(unix_ts: int) -> str:
    """Format a Unix timestamp as YYYY-MM-DD, or '-' if missing."""
    if not unix_ts:
        return "-"
    return datetime.fromtimestamp(unix_ts, tz=timezone.utc).strftime("%Y-%m-%d")


def render_markdown(registry: dict[str, Any]) -> str:
    """Render COMPATIBLE_MODS.md from the registry dictionary."""
    grml_id = registry.get("grml_workshop_id", "3846999477")
    collection_url = str(registry.get("collection_url", "")).strip()
    last_scanned = str(registry.get("last_scanned_utc", "")).strip() or "Not scanned yet"
    mods: list[dict[str, Any]] = registry.get("mods", [])

    verified = [m for m in mods if m.get("status") == "verified"]
    pending = [m for m in mods if m.get("status") == "pending"]

    verified.sort(key=lambda m: (-int(m.get("subscriptions", 0)), m.get("title", "").lower()))
    pending.sort(key=lambda m: (-int(m.get("time_updated", 0)), m.get("title", "").lower()))

    lines: list[str] = [
        "# GRML-Compatible Workshop Mods",
        "",
        "Community and first-party **Workers & Resources: Soviet Republic** mods that proclaim support for **Glorious Republic Mod Loader (GRML)**.",
        "",
        f"- **GRML on Steam Workshop:** https://steamcommunity.com/sharedfiles/filedetails/?id={grml_id}",
    ]

    if collection_url:
        lines.append(f"- **Steam Workshop Collection:** {collection_url}")
    else:
        lines.append("- **Steam Workshop Collection:** *(Coming soon — set `collection_url` in `config/grml_mods.json`)*")

    lines.extend([
        f"- **Last Registry Update:** `{last_scanned}`",
        "",
        "> This file is generated automatically from [`config/grml_mods.json`](config/grml_mods.json) by [`scripts/scan_grml_mods.py`](scripts/scan_grml_mods.py).",
        "",
        "---",
        "",
        f"## Verified Mods ({len(verified)})",
        "",
    ])

    if verified:
        lines.extend([
            "| Mod | Author | Support | Requires GRML | Updated | Subscriptions |",
            "| :--- | :--- | :---: | :---: | :---: | ---: |",
        ])
        for mod in verified:
            title = escape_md_cell(mod.get("title", "Untitled"))
            url = mod.get("workshop_url", "")
            author = escape_md_cell(mod.get("author_name") or mod.get("author_steamid") or "Unknown")
            tier = "GRML Native" if mod.get("support_tier") == "native" else "Compatible"
            req = "Yes" if mod.get("requires_grml") else "Mentioned"
            updated = format_utc_date(int(mod.get("time_updated", 0)))
            subs = f"{int(mod.get('subscriptions', 0)):,}"
            lines.append(f"| [{title}]({url}) | {author} | {tier} | {req} | {updated} | {subs} |")
    else:
        lines.append("*No verified mods listed yet.*")

    lines.extend([
        "",
        f"## Newly Discovered / Pending Review ({len(pending)})",
        "",
    ])

    if pending:
        lines.extend([
            "| Mod | Author | Detection | Updated |",
            "| :--- | :--- | :--- | :---: |",
        ])
        for mod in pending:
            title = escape_md_cell(mod.get("title", "Untitled"))
            url = mod.get("workshop_url", "")
            author = escape_md_cell(mod.get("author_name") or mod.get("author_steamid") or "Unknown")
            reasons = escape_md_cell(", ".join(mod.get("match_reasons", [])))
            updated = format_utc_date(int(mod.get("time_updated", 0)))
            lines.append(f"| [{title}]({url}) | {author} | `{reasons}` | {updated} |")
    else:
        lines.append("*No mods pending review.*")

    lines.extend([
        "",
        "---",
        "",
        "## For Mod Authors: How to Get Listed Automatically",
        "",
        "1. Set **Glorious Republic Mod Loader (GRML)** (`3846999477`) as a **Required Item** on your Steam Workshop page, **and/or**",
        "2. Mention `GRML`, `grml.json`, or `Glorious Republic Mod Loader` in your Workshop description.",
        "3. Our daily scanner will detect your mod and open a review issue to add it to the verified list and Steam Collection.",
        "",
    ])

    return "\n".join(lines)


def scan_and_update(
    registry: dict[str, Any],
    api_key: str,
) -> tuple[dict[str, Any], list[dict[str, Any]], bool]:
    """Scan Steam Workshop and merge results into registry.

    Returns (updated_registry, newly_discovered_mods, changed).
    """
    app_id = str(registry.get("app_id", "784150"))
    grml_id = str(registry.get("grml_workshop_id", "3846999477"))
    now_utc = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M:%S UTC")

    raw_by_id: dict[str, dict[str, Any]] = {}
    for term in SEARCH_TERMS:
        items = query_workshop_by_text(api_key, app_id, term)
        for item in items:
            fid = str(item.get("publishedfileid", ""))
            if fid and fid != grml_id:
                raw_by_id[fid] = item

    matched_items: list[tuple[dict[str, Any], bool, list[str]]] = []
    for item in raw_by_id.values():
        requires_grml, reasons = evaluate_match(item, grml_id)
        if reasons:
            matched_items.append((item, requires_grml, reasons))

    author_ids = [str(item.get("creator", "")) for item, _, _ in matched_items]
    author_names = fetch_author_names(api_key, author_ids)

    existing_by_id: dict[str, dict[str, Any]] = {
        str(m["publishedfileid"]): m for m in registry.get("mods", []) if m.get("publishedfileid")
    }
    previous_snapshot = json.dumps(existing_by_id, sort_keys=True)

    newly_discovered: list[dict[str, Any]] = []
    for item, requires_grml, reasons in matched_items:
        fid = str(item["publishedfileid"])
        creator_id = str(item.get("creator", ""))
        tags = [str(t.get("tag", "")) for t in (item.get("tags") or []) if t.get("tag")]
        prev = existing_by_id.get(fid, {})

        entry: dict[str, Any] = {
            "publishedfileid": fid,
            "title": str(item.get("title", "")).strip(),
            "author_steamid": creator_id,
            "author_name": author_names.get(creator_id) or prev.get("author_name", ""),
            "workshop_url": f"https://steamcommunity.com/sharedfiles/filedetails/?id={fid}",
            "preview_url": str(item.get("preview_url", "")),
            "short_description": truncate_text(
                str(item.get("short_description") or item.get("file_description") or "")
            ),
            "match_reasons": sorted(set(reasons)),
            "requires_grml": requires_grml,
            "support_tier": prev.get("support_tier", "compatible"),
            "status": prev.get("status", "pending"),
            "in_collection": bool(prev.get("in_collection", False)),
            "tags": sorted(set(tags)),
            "time_created": int(item.get("time_created", 0) or 0),
            "time_updated": int(item.get("time_updated", 0) or 0),
            "subscriptions": int(item.get("subscriptions", 0) or 0),
            "first_seen_utc": prev.get("first_seen_utc") or now_utc,
        }
        if "notes" in prev:
            entry["notes"] = prev["notes"]

        if fid not in existing_by_id:
            newly_discovered.append(entry)
        existing_by_id[fid] = entry

    new_snapshot = json.dumps(existing_by_id, sort_keys=True)
    changed = new_snapshot != previous_snapshot

    updated_mods = sorted(
        existing_by_id.values(),
        key=lambda m: (
            0 if m.get("status") == "verified" else (1 if m.get("status") == "pending" else 2),
            int(m.get("publishedfileid", 0)),
        ),
    )

    updated_registry = dict(registry)
    updated_registry["mods"] = updated_mods
    if changed or not updated_registry.get("last_scanned_utc"):
        updated_registry["last_scanned_utc"] = now_utc

    return updated_registry, newly_discovered, changed


def sort_mods(mods: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """Sort mods by review status (verified, pending, ignored) then Workshop ID."""
    return sorted(
        mods,
        key=lambda m: (
            0 if m.get("status") == "verified" else (1 if m.get("status") == "pending" else 2),
            int(m.get("publishedfileid", 0)),
        ),
    )


def update_mod_status(
    registry: dict[str, Any],
    publishedfileid: str,
    status: str,
    in_collection: bool | None = None,
    support_tier: str | None = None,
) -> bool:
    """Update status (and optionally in_collection/support_tier) for a tracked mod. Returns True if found."""
    for mod in registry.get("mods", []):
        if str(mod.get("publishedfileid", "")) == publishedfileid:
            mod["status"] = status
            if in_collection is not None:
                mod["in_collection"] = in_collection
            if support_tier is not None:
                mod["support_tier"] = support_tier
            registry["mods"] = sort_mods(registry["mods"])
            return True
    return False


def main() -> int:
    parser = argparse.ArgumentParser(description="Scan Steam Workshop for GRML-compatible mods.")
    parser.add_argument("--registry", type=Path, default=DEFAULT_REGISTRY, help="Path to grml_mods.json")
    parser.add_argument("--markdown", type=Path, default=DEFAULT_MARKDOWN, help="Path to COMPATIBLE_MODS.md")
    parser.add_argument("--render-only", action="store_true", help="Only regenerate markdown from existing JSON")
    parser.add_argument(
        "--set-status",
        nargs=2,
        metavar=("WORKSHOP_ID", "STATUS"),
        help="Update a tracked mod's status (verified|pending|ignored) and re-render markdown",
    )
    parser.add_argument(
        "--in-collection",
        choices=("true", "false"),
        default=None,
        help="Optional in_collection flag to set alongside --set-status",
    )
    parser.add_argument(
        "--support-tier",
        choices=("native", "compatible"),
        default=None,
        help="Optional support_tier flag (native|compatible) to set alongside --set-status",
    )
    parser.add_argument("--output-new", type=Path, default=None, help="Write newly discovered mods to JSON file")
    parser.add_argument("--dry-run", action="store_true", help="Do not write registry or markdown files")
    args = parser.parse_args()

    if not args.registry.exists():
        print(f"Error: Registry file not found: {args.registry}", file=sys.stderr)
        return 1

    registry = json.loads(args.registry.read_text(encoding="utf-8"))
    newly_discovered: list[dict[str, Any]] = []
    write_registry = False

    if args.set_status:
        fid, new_status = args.set_status
        if new_status not in ("verified", "pending", "ignored"):
            print(f"Error: Invalid status '{new_status}'. Must be verified, pending, or ignored.", file=sys.stderr)
            return 1
        in_coll = None if args.in_collection is None else (args.in_collection == "true")
        if not update_mod_status(registry, fid, new_status, in_coll, args.support_tier):
            print(f"Error: Workshop ID {fid} not found in {args.registry}.", file=sys.stderr)
            return 1
        write_registry = True
        print(
            f"Updated {fid}: status={new_status}"
            + (f", in_collection={in_coll}" if in_coll is not None else "")
            + (f", support_tier={args.support_tier}" if args.support_tier is not None else "")
        )
    elif not args.render_only:
        api_key = os.environ.get("STEAM_WEB_API_KEY", "").strip()
        if not api_key:
            print("Error: STEAM_WEB_API_KEY environment variable is not set.", file=sys.stderr)
            return 1

        registry, newly_discovered, changed = scan_and_update(registry, api_key)
        write_registry = True
        print(f"Scan complete: {len(registry['mods'])} tracked mod(s), {len(newly_discovered)} new, changed={changed}.")

    markdown_text = render_markdown(registry)

    if args.output_new is not None:
        args.output_new.parent.mkdir(parents=True, exist_ok=True)
        args.output_new.write_text(json.dumps(newly_discovered, indent=2) + "\n", encoding="utf-8")

    if args.dry_run:
        print("Dry-run: skipping file writes.")
        return 0

    if write_registry:
        args.registry.write_text(json.dumps(registry, indent=2) + "\n", encoding="utf-8")

    args.markdown.write_text(markdown_text, encoding="utf-8")
    print(f"Rendered {args.markdown}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
