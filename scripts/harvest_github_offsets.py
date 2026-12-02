#!/usr/bin/env python3
"""Local GitHub WRSR mod offset & AOB signature harvester for GRML.

Uses the local `gh` CLI to discover public Workers & Resources: Soviet Republic
mod repositories, shallow-clones them into gitignored `references/github_mods/`,
extracts AOB signatures, hardcoded RVAs, struct field displacements, and Cheat
Engine `.CT` entries, and optionally verifies/deduplicates them against a local
`SOVIET64.exe` using `scripts/gen_sig.py`.

All cloned repositories and generated reports live under `references/`
(already gitignored).
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import time
import xml.etree.ElementTree as ET
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Set, Tuple

# Ensure sibling scripts/ imports work regardless of CWD
SCRIPTS_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPTS_DIR.parent
if str(SCRIPTS_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPTS_DIR))

import gen_sig  # noqa: E402


DEFAULT_REFS_MODS_DIR = REPO_ROOT / "references" / "github_mods"
DEFAULT_OUTPUT_DIR = REPO_ROOT / "references" / "offset_harvest"
DEFAULT_RML_REF_DIR = REPO_ROOT / "references" / "RML"
DEFAULT_IMAGE_BASE = 0x140000000

SELF_REPO_NAMES = {
    "zydrahydra/gloriousrepublicmodloader",
}

IGNORED_DIRS = {
    ".git",
    "node_modules",
    "build",
    "out",
    "dist",
    ".venv",
    "venv",
    "__pycache__",
    "imgui",
    "minhook",
    "detours",
    "nlohmann",
    "third_party",
    "3rdparty",
    "external",
    "vendor",
}

SCAN_EXTENSIONS = {
    ".h",
    ".hpp",
    ".hh",
    ".hxx",
    ".c",
    ".cpp",
    ".cc",
    ".cxx",
    ".cs",
    ".rs",
    ".py",
    ".ini",
    ".json",
    ".ct",
}

REPO_SEARCH_QUERIES = [
    "SOVIET64.exe",
    "RmlPluginQuery",
    "TsmPluginApiVersion",
    '"Workers & Resources" mod loader',
    '"Workers & Resources" offset',
]

CODE_SEARCH_QUERIES = [
    "SOVIET64.exe",
    "RmlPluginQuery",
    "TsmPluginApiVersion",
    "aobscanmodule SOVIET64",
]

# Regexes for extraction
SPACE_AOB_RE = re.compile(
    r'(?:"|\')([0-9A-Fa-f]{2}(?:\s+(?:[0-9A-Fa-f]{2}|\?\?|\?)){5,})(?:"|\')'
)
HEX_ESCAPE_AOB_RE = re.compile(
    r'(?:"|\')((?:\\x[0-9A-Fa-f]{2}){6,})(?:"|\')\s*[,;]?\s*(?:"|\')([xX\?]{6,})(?:"|\')'
)
RVA_EXPR_RE = re.compile(
    r"(?:base|moduleBase|modBase|gameBase|sovietBase|SOVIET64_BASE|imageBase)\s*\+\s*(0x[0-9A-Fa-f]{4,8})",
    re.IGNORECASE,
)
ABS_ADDR_RE = re.compile(r"\b(0x140[0-9A-Fa-f]{5,6})\b")
CONST_OFFSET_RE = re.compile(
    r"(?:constexpr|const|static|#|offset|rva|addr)\b[^;\n]{0,60}?\b([A-Za-z_][A-Za-z0-9_]{2,64})\s*(?:=|:)\s*(0x[0-9A-Fa-f]{3,8})\b",
    re.IGNORECASE,
)
STRUCT_DISP_RE = re.compile(
    r"\*\s*\(\s*[A-Za-z0-9_:*\s]+\s*\)\s*\(\s*\([^)]+\)\s*[A-Za-z_][A-Za-z0-9_]*\s*\+\s*(0x[0-9A-Fa-f]{2,5})\s*\)"
)
RML_RESOLVE_RE = re.compile(
    r'(?:ResolveNamedOffset|RegisterPatternScan)\s*\(\s*"([^"]+)"'
)
VERSION_HINT_RE = re.compile(r"\b(1\.[0-9]+\.[0-9]+\.[0-9]+)\b")


@dataclass
class ExtractedItem:
    kind: str  # aob | rva | abs_addr | struct_offset | ct_entry | rml_symbol
    repo: str
    file_path: str
    line: int
    symbol_hint: str
    raw_value: str
    normalized_pattern: str = ""
    rva: Optional[int] = None
    version_hint: str = ""
    context: str = ""
    status: str = "UNVERIFIED"
    matched_grml_section: str = ""
    resolved_rva: Optional[int] = None
    match_count: Optional[int] = None
    synthesized_pattern: str = ""


def run_cmd(
    args: List[str],
    cwd: Optional[Path] = None,
    check: bool = False,
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        args,
        cwd=str(cwd) if cwd else None,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=check,
    )


def ensure_gh_ready() -> None:
    res = run_cmd(["gh", "--version"])
    if res.returncode != 0:
        raise RuntimeError(
            "GitHub CLI (`gh`) is not installed or not on PATH. "
            "Install `gh` and run `gh auth login`."
        )
    auth = run_cmd(["gh", "auth", "status"])
    if auth.returncode != 0:
        raise RuntimeError(
            "GitHub CLI (`gh`) is not authenticated. Run `gh auth login` first."
        )


def gh_search_repos(query: str, limit: int) -> List[Dict[str, Any]]:
    res = run_cmd(
        [
            "gh",
            "search",
            "repos",
            query,
            "--json",
            "fullName,url,updatedAt,stargazersCount,license,description",
            "--limit",
            str(limit),
        ]
    )
    if res.returncode != 0:
        print(f"[WARN] gh search repos '{query}' failed: {res.stderr.strip()}", file=sys.stderr)
        return []
    try:
        return json.loads(res.stdout or "[]")
    except json.JSONDecodeError:
        return []


def gh_search_code(query: str, limit: int) -> List[Dict[str, Any]]:
    res = run_cmd(
        [
            "gh",
            "search",
            "code",
            query,
            "--json",
            "repository,path,url",
            "--limit",
            str(limit),
        ]
    )
    if res.returncode != 0:
        print(f"[WARN] gh search code '{query}' failed: {res.stderr.strip()}", file=sys.stderr)
        return []
    try:
        return json.loads(res.stdout or "[]")
    except json.JSONDecodeError:
        return []


def discover_repositories(limit: int, seed_repos: List[str]) -> Dict[str, Dict[str, Any]]:
    repos: Dict[str, Dict[str, Any]] = {}

    for seed in seed_repos:
        s = seed.strip()
        if s and s.lower() not in SELF_REPO_NAMES:
            repos[s] = {"fullName": s, "url": f"https://github.com/{s}", "source": "seed"}

    for q in REPO_SEARCH_QUERIES:
        for entry in gh_search_repos(q, limit):
            name = str(entry.get("fullName", "")).strip()
            if not name or name.lower() in SELF_REPO_NAMES:
                continue
            repos.setdefault(name, entry)
        time.sleep(0.5)

    for q in CODE_SEARCH_QUERIES:
        for entry in gh_search_code(q, limit):
            repo_obj = entry.get("repository") or {}
            name = str(repo_obj.get("nameWithOwner", "")).strip()
            if not name or name.lower() in SELF_REPO_NAMES:
                continue
            if name not in repos:
                repos[name] = {
                    "fullName": name,
                    "url": f"https://github.com/{name}",
                    "source": f"code:{q}",
                }
        time.sleep(1.5)

    return repos


def repo_dir_name(full_name: str) -> str:
    return full_name.replace("/", "__")


def sync_repo_local(
    full_name: str,
    target_dir: Path,
    state: Dict[str, str],
) -> Optional[str]:
    """Shallow-clone or fast-forward pull a repo into `target_dir`. Returns HEAD SHA."""
    if not target_dir.exists():
        target_dir.parent.mkdir(parents=True, exist_ok=True)
        res = run_cmd(
            ["gh", "repo", "clone", full_name, str(target_dir), "--", "--depth", "1", "--single-branch"]
        )
        if res.returncode != 0:
            print(f"[WARN] Failed to clone {full_name}: {res.stderr.strip()}", file=sys.stderr)
            return None
    else:
        res = run_cmd(["git", "-C", str(target_dir), "pull", "--ff-only"])
        if res.returncode != 0:
            print(f"[WARN] Failed to pull {full_name}: {res.stderr.strip()}", file=sys.stderr)

    head_res = run_cmd(["git", "-C", str(target_dir), "rev-parse", "HEAD"])
    sha = head_res.stdout.strip() if head_res.returncode == 0 else ""
    if sha:
        state[full_name] = sha
    return sha


def normalize_space_aob(raw: str) -> str:
    tokens = []
    for tok in raw.strip().split():
        if tok in ("?", "??"):
            tokens.append("??")
        else:
            tokens.append(tok.upper())
    return " ".join(tokens)


def normalize_hex_escape_aob(raw_bytes: str, mask: str) -> str:
    hex_bytes = re.findall(r"\\x([0-9A-Fa-f]{2})", raw_bytes)
    if len(hex_bytes) != len(mask):
        return ""
    tokens = [
        "??" if m == "?" else b.upper()
        for b, m in zip(hex_bytes, mask)
    ]
    return " ".join(tokens)


def count_non_wildcard_bytes(pattern: str) -> int:
    return sum(1 for tok in pattern.split() if tok not in ("?", "??"))


NOISE_SYMBOLS = {
    # C/C++/Python/Rust keywords & types
    "if", "else", "for", "while", "switch", "case", "return", "break", "continue",
    "void", "int", "uint", "int8_t", "uint8_t", "int16_t", "uint16_t", "int32_t",
    "uint32_t", "int64_t", "uint64_t", "uintptr_t", "intptr_t", "size_t", "float",
    "double", "bool", "char", "wchar_t", "auto", "const", "constexpr", "static",
    "inline", "extern", "struct", "class", "enum", "typedef", "using", "namespace",
    "sizeof", "alignof", "reinterpret_cast", "static_cast", "const_cast", "def",
    "print", "assert", "expect", "check", "len", "str", "bytes", "list", "dict",
    "dword", "qword", "word", "byte", "lpvoid", "handle", "hmodule", "farproc",
    # Assembly mnemonics & registers
    "mov", "lea", "call", "jmp", "cmp", "test", "push", "pop", "ret", "nop",
    "comiss", "movss", "movsd", "add", "sub", "imul", "xor", "and", "or",
    # Generic variable names & PE constants
    "base", "addr", "address", "ptr", "offset", "off", "rva", "va", "val", "value",
    "res", "result", "ret", "tmp", "temp", "sz", "size", "idx", "index", "count",
    "model", "type", "slot", "updates", "bound", "rel", "cfg", "config", "root",
    "create", "load", "manager", "mnemonic", "source", "fix", "hook", "target",
    "patch", "orig", "original", "fn", "func", "function", "data", "buf", "buffer",
    "out", "in", "src", "dst", "self", "this", "obj", "item", "entry", "node",
    "image_dos_signature", "image_nt_signature", "image_file_machine_amd64",
    "text_sz", "rdata_sz", "data_sz", "pdata_sz", "jzreloff", "jzrel8off",
}


def infer_comment_context(lines: List[str], line_idx: int) -> str:
    line = lines[line_idx]
    for marker in ("//", "#"):
        if marker in line:
            idx = line.find(marker)
            # Avoid URLs like https://
            if marker == "//" and idx > 0 and line[idx - 1] == ":":
                continue
            comment = line[idx + len(marker) :].strip()
            if len(comment) >= 4:
                return comment[:120]
    for back in (1, 2):
        if line_idx - back >= 0:
            prev = lines[line_idx - back].strip()
            if prev.startswith("//") or prev.startswith("#"):
                comment = prev.lstrip("/# ").strip()
                if len(comment) >= 4 and not comment.startswith("==="):
                    return comment[:120]
    return ""


def is_useful_symbol(sym: str) -> bool:
    lo = sym.strip().lower()
    if len(lo) < 3 or lo in NOISE_SYMBOLS:
        return False
    if re.fullmatch(r"(?:addr|rva|off|sub|fun|loc)_[0-9a-f]+", lo):
        return False
    return True


def infer_symbol_hint(
    lines: List[str],
    line_idx: int,
    rel_path: str = "",
    fallback: str = "",
) -> str:
    # 1. Check current line and 1-2 lines above for a meaningful assignment/const/func name
    for idx in (line_idx, max(0, line_idx - 1), max(0, line_idx - 2)):
        for m in re.finditer(r"\b([A-Za-z_][A-Za-z0-9_]{2,48})\s*(?:=|\(|\[)", lines[idx]):
            cand = m.group(1)
            if is_useful_symbol(cand):
                return cand

    # 2. Check enclosing function name (up to 15 lines above)
    for back in range(1, min(16, line_idx + 1)):
        prev = lines[line_idx - back].strip()
        fm = re.search(
            r"\b([A-Za-z_][A-Za-z0-9_]{3,48})\s*\([^;]*\)\s*(?:\{|const|$)",
            prev,
        )
        if fm and is_useful_symbol(fm.group(1)):
            return fm.group(1)

    # 3. Fall back to file_stem + fallback (e.g. deposits_0x8880)
    stem = Path(rel_path).stem if rel_path else ""
    stem = re.sub(r"[^A-Za-z0-9_]+", "_", stem).strip("_")
    if stem and fallback:
        return f"{stem}_{fallback}"
    return fallback or stem or "unknown"


def infer_version_hint(lines: List[str], line_idx: int) -> str:
    start = max(0, line_idx - 5)
    end = min(len(lines), line_idx + 2)
    m = VERSION_HINT_RE.search("\n".join(lines[start:end]))
    return m.group(1) if m else ""


def extract_from_ct_file(repo_name: str, file_path: Path, rel_path: str) -> List[ExtractedItem]:
    items: List[ExtractedItem] = []
    try:
        tree = ET.parse(file_path)
    except ET.ParseError:
        return items

    root = tree.getroot()
    for entry in root.iter("CheatEntry"):
        desc = (entry.findtext("Description") or "").strip().strip('"')
        addr = (entry.findtext("Address") or "").strip().strip('"')
        script = entry.findtext("AssemblerScript") or ""

        if "soviet64" in addr.lower():
            m = re.search(r"\+\s*([0-9A-Fa-f]+)", addr)
            rva_val = int(m.group(1), 16) if m else None
            items.append(
                ExtractedItem(
                    kind="ct_entry",
                    repo=repo_name,
                    file_path=rel_path,
                    line=1,
                    symbol_hint=desc or "ct_address",
                    raw_value=addr,
                    rva=rva_val,
                    context=desc,
                )
            )

        for aob_m in re.finditer(
            r"aobscanmodule\s*\(\s*([^,\s]+)\s*,\s*[^,]+,\s*([0-9A-Fa-f?\s]+)\)",
            script,
            re.IGNORECASE,
        ):
            sym = aob_m.group(1).strip()
            pat = normalize_space_aob(aob_m.group(2))
            if count_non_wildcard_bytes(pat) >= 6:
                items.append(
                    ExtractedItem(
                        kind="aob",
                        repo=repo_name,
                        file_path=rel_path,
                        line=1,
                        symbol_hint=desc or sym,
                        raw_value=aob_m.group(0),
                        normalized_pattern=pat,
                        context=desc,
                    )
                )
    return items


def extract_from_text_file(
    repo_name: str,
    file_path: Path,
    rel_path: str,
    min_bytes: int,
) -> List[ExtractedItem]:
    items: List[ExtractedItem] = []
    try:
        text = file_path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return items

    lines = text.splitlines()
    for idx, line in enumerate(lines):
        line_no = idx + 1
        stripped = line.strip()
        if not stripped:
            continue

        ver_hint = infer_version_hint(lines, idx)
        comment_ctx = infer_comment_context(lines, idx)
        ctx_text = comment_ctx if comment_ctx else stripped[:140]

        for m in SPACE_AOB_RE.finditer(line):
            pat = normalize_space_aob(m.group(1))
            if count_non_wildcard_bytes(pat) >= min_bytes:
                items.append(
                    ExtractedItem(
                        kind="aob",
                        repo=repo_name,
                        file_path=rel_path,
                        line=line_no,
                        symbol_hint=infer_symbol_hint(lines, idx, rel_path, "aob"),
                        raw_value=m.group(1),
                        normalized_pattern=pat,
                        version_hint=ver_hint,
                        context=ctx_text,
                    )
                )

        for m in HEX_ESCAPE_AOB_RE.finditer(line):
            pat = normalize_hex_escape_aob(m.group(1), m.group(2))
            if pat and count_non_wildcard_bytes(pat) >= min_bytes:
                items.append(
                    ExtractedItem(
                        kind="aob",
                        repo=repo_name,
                        file_path=rel_path,
                        line=line_no,
                        symbol_hint=infer_symbol_hint(lines, idx, rel_path, "aob"),
                        raw_value=f"{m.group(1)} | {m.group(2)}",
                        normalized_pattern=pat,
                        version_hint=ver_hint,
                        context=ctx_text,
                    )
                )

        for m in RVA_EXPR_RE.finditer(line):
            rva_val = int(m.group(1), 16)
            items.append(
                ExtractedItem(
                    kind="rva",
                    repo=repo_name,
                    file_path=rel_path,
                    line=line_no,
                    symbol_hint=infer_symbol_hint(lines, idx, rel_path, f"0x{rva_val:X}"),
                    raw_value=m.group(0),
                    rva=rva_val,
                    version_hint=ver_hint,
                    context=ctx_text,
                )
            )

        for m in ABS_ADDR_RE.finditer(line):
            addr = int(m.group(1), 16)
            rva_val = addr - DEFAULT_IMAGE_BASE
            if 0 < rva_val < 0x4000000:
                items.append(
                    ExtractedItem(
                        kind="abs_addr",
                        repo=repo_name,
                        file_path=rel_path,
                        line=line_no,
                        symbol_hint=infer_symbol_hint(lines, idx, rel_path, f"0x{rva_val:X}"),
                        raw_value=m.group(1),
                        rva=rva_val,
                        version_hint=ver_hint,
                        context=ctx_text,
                    )
                )

        for m in CONST_OFFSET_RE.finditer(line):
            sym, hex_val = m.group(1), m.group(2)
            if not is_useful_symbol(sym):
                continue
            val = int(hex_val, 16)
            if 0x1000 <= val < 0x4000000:
                items.append(
                    ExtractedItem(
                        kind="rva",
                        repo=repo_name,
                        file_path=rel_path,
                        line=line_no,
                        symbol_hint=sym,
                        raw_value=f"{sym} = {hex_val}",
                        rva=val,
                        version_hint=ver_hint,
                        context=ctx_text,
                    )
                )

        for m in STRUCT_DISP_RE.finditer(line):
            disp = int(m.group(1), 16)
            items.append(
                ExtractedItem(
                    kind="struct_offset",
                    repo=repo_name,
                    file_path=rel_path,
                    line=line_no,
                    symbol_hint=infer_symbol_hint(lines, idx, rel_path, f"0x{disp:X}"),
                    raw_value=m.group(0),
                    rva=disp,
                    version_hint=ver_hint,
                    context=ctx_text,
                )
            )

        for m in RML_RESOLVE_RE.finditer(line):
            items.append(
                ExtractedItem(
                    kind="rml_symbol",
                    repo=repo_name,
                    file_path=rel_path,
                    line=line_no,
                    symbol_hint=m.group(1),
                    raw_value=m.group(0),
                    version_hint=ver_hint,
                    context=ctx_text,
                )
            )

    return items


def iter_repo_files(repo_root: Path) -> Iterable[Path]:
    for path in repo_root.rglob("*"):
        if not path.is_file():
            continue
        if any(part.lower() in IGNORED_DIRS for part in path.parts):
            continue
        if path.suffix.lower() not in SCAN_EXTENSIONS:
            continue
        if path.stat().st_size > 1_000_000:
            continue
        yield path


def scan_local_repo(repo_name: str, repo_root: Path, min_bytes: int) -> List[ExtractedItem]:
    items: List[ExtractedItem] = []
    for file_path in iter_repo_files(repo_root):
        rel_path = str(file_path.relative_to(repo_root)).replace("\\", "/")
        if file_path.suffix.lower() == ".ct":
            items.extend(extract_from_ct_file(repo_name, file_path, rel_path))
        else:
            items.extend(extract_from_text_file(repo_name, file_path, rel_path, min_bytes))
    return items


def build_existing_grml_index(
    pe_ctx: Optional[gen_sig.PeContext],
    offsets_ini_path: Path,
) -> Tuple[Dict[int, str], Set[str], str]:
    """Return ({resolved_rva: section_name}, {section_names}, build_ver)."""
    ini_text = offsets_ini_path.read_text(encoding="utf-8", errors="replace")
    order, sections = gen_sig.parse_ini_sections(ini_text)
    builds_map = {k.lower(): v for k, v in sections.get("builds", {}).items()}
    build_ver = pe_ctx.detect_build_version(builds_map) if pe_ctx else "unknown"

    rva_to_section: Dict[int, str] = {}
    all_sections: Set[str] = set()
    for name in order:
        kv = sections[name]
        if not gen_sig.is_declarative_section(name, kv):
            continue
        all_sections.add(name)
        if pe_ctx is None:
            continue
        pat = gen_sig.get_versioned_key(kv, "pattern", build_ver, "")
        if not pat:
            continue
        try:
            matches = gen_sig.scan_text_pattern(pe_ctx.text_bytes, pat)
        except ValueError:
            continue
        if len(matches) == 1:
            match_rva, resolved, _ = gen_sig.resolve_target(pe_ctx, matches[0], kv, build_ver)
            rva_to_section.setdefault(match_rva, name)
            if resolved is not None:
                rva_to_section.setdefault(resolved, name)

    return rva_to_section, all_sections, build_ver


def verify_and_deduplicate(
    items: List[ExtractedItem],
    pe_ctx: Optional[gen_sig.PeContext],
    old_pe_ctx: Optional[gen_sig.PeContext],
    rva_to_section: Dict[int, str],
    existing_sections: Set[str],
    build_ver: str,
) -> None:
    for item in items:
        if item.kind == "rml_symbol":
            if item.symbol_hint in existing_sections:
                item.status = "ALREADY_COVERED"
                item.matched_grml_section = item.symbol_hint
            continue

        if item.kind == "struct_offset":
            item.status = "STRUCT_CANDIDATE"
            continue

        if pe_ctx is None:
            continue

        if item.kind == "aob" and item.normalized_pattern:
            try:
                matches = gen_sig.scan_text_pattern(pe_ctx.text_bytes, item.normalized_pattern)
            except ValueError:
                item.status = "INVALID_PATTERN"
                continue
            item.match_count = len(matches)
            if len(matches) == 1:
                rva = pe_ctx.text_va + matches[0]
                item.resolved_rva = rva
                if rva in rva_to_section:
                    item.status = "ALREADY_COVERED"
                    item.matched_grml_section = rva_to_section[rva]
                else:
                    item.status = f"VERIFIED_UNIQUE ({build_ver})"
            elif len(matches) > 1:
                item.status = f"MULTI_MATCH ({len(matches)})"
            else:
                item.status = "MISSING_IN_TARGET"

        elif item.kind in ("rva", "abs_addr", "ct_entry") and item.rva is not None:
            if item.rva in rva_to_section:
                item.status = "ALREADY_COVERED"
                item.matched_grml_section = rva_to_section[item.rva]
                continue

            # If we have an old binary, try upgrading the RVA to an AOB and testing on current binary
            if old_pe_ctx is not None:
                try:
                    sig = gen_sig.generate_signature(
                        old_pe_ctx,
                        item.rva,
                        sanitize_section_name(item.symbol_hint),
                        "function_start",
                        None,
                        build_ver,
                    )
                    syn_pat = sig["pattern"]
                    item.synthesized_pattern = syn_pat
                    cur_matches = gen_sig.scan_text_pattern(pe_ctx.text_bytes, syn_pat)
                    item.match_count = len(cur_matches)
                    if len(cur_matches) == 1:
                        item.resolved_rva = pe_ctx.text_va + cur_matches[0]
                        item.status = f"UPGRADED_VERIFIED ({build_ver})"
                    else:
                        item.status = f"UPGRADED_NOT_UNIQUE ({len(cur_matches)})"
                except Exception:
                    item.status = "RVA_ONLY_NEEDS_TRIAGE"
            else:
                item.status = "RVA_ONLY_NEEDS_TRIAGE"


def sanitize_section_name(name: str) -> str:
    cleaned = re.sub(r"[^A-Za-z0-9_]+", "_", name.strip()).strip("_").lower()
    if not cleaned or cleaned[0].isdigit():
        cleaned = f"mod_{cleaned}"
    return cleaned[:48]


def write_outputs(
    output_dir: Path,
    repos: Dict[str, Dict[str, Any]],
    items: List[ExtractedItem],
    build_ver: str,
) -> None:
    output_dir.mkdir(parents=True, exist_ok=True)

    # 1. Full JSON inventory
    json_path = output_dir / "discovered_offsets.json"
    json_path.write_text(
        json.dumps(
            {
                "verified_build": build_ver,
                "repo_count": len(repos),
                "item_count": len(items),
                "repos": list(repos.values()),
                "items": [asdict(i) for i in items],
            },
            indent=2,
        ),
        encoding="utf-8",
    )

    # 2. Deduplicate verified items by resolved_rva, preferring plugin/src files over tests/exports
    def item_quality(it: ExtractedItem) -> Tuple[int, int, int]:
        path_lo = it.file_path.lower()
        is_prod = 1 if ("plugins/" in path_lo or "src/" in path_lo) and "export/" not in path_lo and "tests/" not in path_lo else 0
        has_good_sym = 1 if is_useful_symbol(it.symbol_hint) else 0
        has_ctx = 1 if it.context else 0
        return (is_prod, has_good_sym, has_ctx)

    verified_raw = [
        i
        for i in items
        if i.status.startswith("VERIFIED_UNIQUE") or i.status.startswith("UPGRADED_VERIFIED")
    ]
    by_rva: Dict[int, ExtractedItem] = {}
    for it in verified_raw:
        key = it.resolved_rva if it.resolved_rva is not None else hash(it.synthesized_pattern or it.normalized_pattern)
        if key not in by_rva or item_quality(it) > item_quality(by_rva[key]):
            by_rva[key] = it
    verified = list(by_rva.values())

    # Candidate INI snippets
    ini_lines = [
        "; ============================================================================",
        "; Candidate community offsets harvested from public GitHub WRSR mods",
        "; Review op_offset / resolve mode / category before merging into grml_offsets.ini",
        "; ============================================================================",
        "",
    ]
    used_names: Set[str] = set()
    candidate_count = 0

    for item in verified:
        pat = item.synthesized_pattern or item.normalized_pattern
        if not pat:
            continue

        sec_name = sanitize_section_name(item.symbol_hint)
        while sec_name in used_names:
            sec_name = f"{sec_name}_2"
        used_names.add(sec_name)

        entry = {
            "name": sec_name,
            "pattern": pat,
            "resolve": "function_start",
            "extra_offset": "0",
            "verified_build": build_ver if build_ver != "unknown" else item.version_hint,
            "category": "Community",
            "required": "false",
        }
        ini_lines.append(f"; Source: {item.repo} ({item.file_path}:{item.line})")
        if item.context:
            ini_lines.append(f"; Context: {item.context}")
        if item.resolved_rva is not None:
            ini_lines.append(f"; Verified RVA: 0x{item.resolved_rva:X}")
        ini_lines.append(gen_sig.format_ini_section(entry))
        ini_lines.append("")
        candidate_count += 1

    (output_dir / "candidate_offsets.ini").write_text("\n".join(ini_lines), encoding="utf-8")

    # 3. Markdown report + alias table
    covered_raw = [i for i in items if i.status == "ALREADY_COVERED"]
    covered_map: Dict[Tuple[str, str], ExtractedItem] = {}
    for it in covered_raw:
        k = (it.matched_grml_section, it.repo)
        if k not in covered_map or item_quality(it) > item_quality(covered_map[k]):
            covered_map[k] = it
    covered = list(covered_map.values())
    structs = [i for i in items if i.status == "STRUCT_CANDIDATE"]

    def md_escape(s: str) -> str:
        return s.replace("|", "\\|").replace("\r", " ").replace("\n", " ")[:90]

    md = [
        "# GitHub WRSR Offset Harvest Report",
        "",
        f"- **Repositories scanned:** {len(repos)}",
        f"- **Target `SOVIET64.exe` build:** `{build_ver}`",
        f"- **Total raw findings:** {len(items)}",
        f"- **Already covered by GRML:** {len(covered)} unique (repo, section) pairs",
        f"- **New verified unique AOB candidates:** {candidate_count} (deduplicated by RVA)",
        f"- **Struct displacement candidates:** {len(structs)}",
        "",
        "## New Verified AOB Candidates",
        "",
        "| Suggested Name | Verified RVA | Source | Context / Comment |",
        "| :--- | :--- | :--- | :--- |",
    ]
    for item in verified[:120]:
        rva_str = f"`0x{item.resolved_rva:X}`" if item.resolved_rva is not None else "—"
        sec_name = sanitize_section_name(item.symbol_hint)
        md.append(
            f"| `{sec_name}` | {rva_str} | `{item.repo}` `{item.file_path}:{item.line}` | {md_escape(item.context)} |"
        )

    md.extend(
        [
            "",
            "## Existing GRML Coverage",
            "",
            "| GRML Section | Repo | Source | Context / Usage |",
            "| :--- | :--- | :--- | :--- |",
        ]
    )
    for item in covered[:100]:
        md.append(
            f"| `{item.matched_grml_section}` | `{item.repo}` | `{item.file_path}:{item.line}` | {md_escape(item.context)} |"
        )

    (output_dir / "harvest_report.md").write_text("\n".join(md) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Harvest WRSR offsets/AOBs from public GitHub mods into references/."
    )
    parser.add_argument("--exe", type=Path, help="Path to current SOVIET64.exe for verification")
    parser.add_argument(
        "--old-exe",
        type=Path,
        help="Optional older SOVIET64.exe to auto-upgrade hardcoded RVAs into AOBs",
    )
    parser.add_argument(
        "--offsets-ini",
        type=Path,
        default=gen_sig.DEFAULT_OFFSETS_PATH,
        help="Path to grml_offsets.ini",
    )
    parser.add_argument(
        "--mods-dir",
        type=Path,
        default=DEFAULT_REFS_MODS_DIR,
        help="Directory under references/ for shallow mod clones",
    )
    parser.add_argument(
        "--output-dir",
        type=Path,
        default=DEFAULT_OUTPUT_DIR,
        help="Directory under references/ for harvest outputs",
    )
    parser.add_argument("--limit", type=int, default=50, help="Max results per gh search query")
    parser.add_argument(
        "--seed-repo",
        action="append",
        default=[],
        help="Additional owner/repo to include (repeatable)",
    )
    parser.add_argument(
        "--skip-search",
        action="store_true",
        help="Skip `gh search` and only scan existing repos in --mods-dir (plus references/RML)",
    )
    parser.add_argument(
        "--no-pull",
        action="store_true",
        help="Do not clone or pull repos; scan what is already on disk",
    )
    parser.add_argument(
        "--min-bytes",
        type=int,
        default=6,
        help="Minimum non-wildcard bytes required for an AOB pattern",
    )
    args = parser.parse_args()

    state_path = args.output_dir / "github_offsets_state.json"
    state: Dict[str, str] = {}
    if state_path.exists():
        try:
            state = json.loads(state_path.read_text(encoding="utf-8"))
        except json.JSONDecodeError:
            state = {}

    repos: Dict[str, Dict[str, Any]] = {}
    if not args.skip_search:
        ensure_gh_ready()
        print("Discovering public WRSR mod repositories via `gh`...")
        repos = discover_repositories(args.limit, args.seed_repo)
        print(f"Discovered {len(repos)} unique repositories.")
    else:
        for seed in args.seed_repo:
            repos[seed] = {"fullName": seed, "url": f"https://github.com/{seed}", "source": "seed"}

    # Include already-cloned repos in mods-dir
    if args.mods_dir.exists():
        for d in args.mods_dir.iterdir():
            if d.is_dir() and "__" in d.name:
                full_name = d.name.replace("__", "/", 1)
                repos.setdefault(
                    full_name,
                    {"fullName": full_name, "url": f"https://github.com/{full_name}", "source": "cached"},
                )

    all_items: List[ExtractedItem] = []

    # Scan existing references/RML if present
    if DEFAULT_RML_REF_DIR.exists():
        print(f"Scanning existing reference: {DEFAULT_RML_REF_DIR}")
        all_items.extend(scan_local_repo("Ultimate-Universe/WRSR-RepublicModLoader", DEFAULT_RML_REF_DIR, args.min_bytes))

    for full_name in sorted(repos):
        if full_name.lower() == "ultimate-universe/wrsr-republicmodloader" and DEFAULT_RML_REF_DIR.exists():
            continue
        target_dir = args.mods_dir / repo_dir_name(full_name)
        if not args.no_pull:
            sync_repo_local(full_name, target_dir, state)
        if target_dir.exists():
            print(f"Scanning {full_name}...")
            all_items.extend(scan_local_repo(full_name, target_dir, args.min_bytes))

    pe_ctx = gen_sig.PeContext(args.exe) if args.exe else None
    old_pe_ctx = gen_sig.PeContext(args.old_exe) if args.old_exe else None
    rva_to_section, existing_sections, build_ver = build_existing_grml_index(pe_ctx, args.offsets_ini)

    verify_and_deduplicate(all_items, pe_ctx, old_pe_ctx, rva_to_section, existing_sections, build_ver)
    write_outputs(args.output_dir, repos, all_items, build_ver)

    args.output_dir.mkdir(parents=True, exist_ok=True)
    state_path.write_text(json.dumps(state, indent=2), encoding="utf-8")

    print(f"Done. Wrote reports to {args.output_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
