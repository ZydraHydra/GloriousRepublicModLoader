#!/usr/bin/env python3
"""Offset parity test — assert GRML's resolved offsets equal the known stable
`.data` globals for the sites that do not move between WRSR builds.

Cross-checks three offsets against their known 1.2.0.8 values:
  - building_manager   -> game object ptr   0x9DDC88
  - camera_controller  -> DPI scale          0x9DC08C
  - c3d_timer_paused   -> C3D_TIMER + 0x0C   0xA1EEFC  (timer base 0xA1EEF0)

These `.data` addresses are stable across builds, so they are a reliable parity
anchor for the resolver. (Per-build *function* addresses are version-tolerant AOBs
and are covered by `gen_sig.py --verify-all` instead.)

Exit code 0 = all parity checks pass, 1 = a mismatch, 2 = setup error.
"""

from __future__ import annotations

import argparse
import configparser
import os
import re
import struct
import sys
from pathlib import Path

try:
    import pefile  # type: ignore
except ImportError:
    print("Error: pefile is required. Use the project venv: .venv\\Scripts\\python", file=sys.stderr)
    sys.exit(2)

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_OFFSETS = REPO_ROOT / "config" / "grml_offsets.ini"

# (section, expected resolved value, human label)
PARITY_CHECKS = [
    ("building_manager", 0x9DDC88, "game object pointer"),
    ("camera_controller", 0x9DC08C, "DPI scale"),
    ("c3d_timer_paused", 0xA1EEFC, "C3D_TIMER paused flag (+0x0C)"),
]


def game_exe_from_ini() -> Path | None:
    ini = Path(os.environ.get("LOCALAPPDATA", "")) / "GRML" / "grml.ini"
    if not ini.exists():
        return None
    cp = configparser.ConfigParser(strict=False, interpolation=None)
    cp.read(ini, encoding="utf-8-sig")
    raw = cp.get("general", "game_path", fallback="").strip()
    return Path(raw) if raw else None


def load_sections(offsets_path: Path) -> dict[str, dict[str, str]]:
    cp = configparser.ConfigParser(strict=False, interpolation=None)
    cp.read(offsets_path, encoding="utf-8-sig")
    return {name: dict(cp.items(name)) for name in cp.sections()}


def text_section(pe: "pefile.PE") -> tuple[int, bytes]:
    for sec in pe.sections:
        name = sec.Name.rstrip(b"\x00").decode("ascii", errors="ignore")
        if name == ".text":
            vsize = sec.Misc_VirtualSize or sec.SizeOfRawData
            raw = sec.PointerToRawData
            size = min(vsize, sec.SizeOfRawData, len(pe.__data__) - raw)
            return sec.VirtualAddress, pe.__data__[raw : raw + size]
    raise RuntimeError("no .text section")


def pattern_regex(pattern: str) -> "re.Pattern[bytes]":
    out = b""
    for t in pattern.split():
        out += b"." if t in ("?", "??") else re.escape(bytes([int(t, 16)]))
    return re.compile(out, re.DOTALL)


def resolve_rip(text: bytes, text_va: int, match_off: int, op_off: int, instr_len: int) -> int:
    disp = struct.unpack_from("<i", text, match_off + op_off)[0]
    return text_va + match_off + instr_len + disp


def main() -> int:
    ap = argparse.ArgumentParser(description="GRML offset parity test")
    ap.add_argument("--exe", type=Path, default=None, help="Path to SOVIET64.exe (default: from grml.ini)")
    ap.add_argument("--offsets", type=Path, default=DEFAULT_OFFSETS, help="Path to grml_offsets.ini")
    args = ap.parse_args()

    exe = args.exe or game_exe_from_ini()
    if not exe or not exe.exists():
        print(f"Error: SOVIET64.exe not found ({exe!r}). Pass --exe.", file=sys.stderr)
        return 2
    if not args.offsets.exists():
        print(f"Error: offsets file not found ({args.offsets}).", file=sys.stderr)
        return 2

    pe = pefile.PE(str(exe), fast_load=False)
    text_va, text = text_section(pe)
    sections = load_sections(args.offsets)

    print(f"Parity test: {exe.name}")
    print("-" * 72)

    failures = 0
    for name, expected, label in PARITY_CHECKS:
        kv = sections.get(name)
        if not kv or "pattern" not in kv:
            print(f"  [SKIP]     {name:<20} (offset not present)")
            continue
        matches = list(pattern_regex(kv["pattern"]).finditer(text))
        if len(matches) != 1:
            print(f"  [FAIL]     {name:<20} pattern matched {len(matches)} times (expected 1)")
            failures += 1
            continue
        match_off = matches[0].start()
        op_off = int(kv.get("op_offset", "0"), 0)
        instr_len = int(kv.get("instr_len", "0"), 0)
        resolved = resolve_rip(text, text_va, match_off, op_off, instr_len)
        ok = resolved == expected
        print(f"  [{'OK' if ok else 'FAIL'}]     {name:<20} -> 0x{resolved:08X} "
              f"(expected 0x{expected:08X}, {label})")
        if not ok:
            failures += 1

    print("-" * 72)
    print(f"Parity failures: {failures}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())