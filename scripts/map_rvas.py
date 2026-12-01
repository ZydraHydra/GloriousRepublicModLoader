#!/usr/bin/env python3
"""Map SOVIET64.exe function RVAs between two builds (e.g. 1.2.0.8 -> 1.2.0.9).

For each old-build RVA it extracts the shortest prologue signature that is unique
in the old .text, then scans the new .text for that signature. A single match is
the mapped RVA. Relative operands (call/jmp/jcc rel32, RIP-relative disp32) are
wildcarded, so a function that only *moved* between builds still maps.

Generic harvest workflow (works for any mod source that ships addresses):
  1. Collect (name, old-build RVA) pairs from a public mod source into a list file.
  2. python scripts/map_rvas.py --old <old exe> --new <new exe> --list pairs.txt
  3. For each mapped RVA, generate a version-tolerant pattern into grml_offsets.ini:
     python scripts/gen_sig.py --exe <new exe> --rva <mapped> --name <name> --write
  4. python scripts/gen_sig.py --exe <new exe> --verify-all

Usage:
  python scripts/map_rvas.py --old <old exe> --new <new exe> \
      --rva 0x4DF7F0 --name daily_loans [--rva 0x... --name ...]
  python scripts/map_rvas.py --old ... --new ... --list pairs.txt
  python scripts/map_rvas.py --old ... --new ... --offsets config/grml_offsets.ini
      # maps every declarative section's base pattern (old build) into the new build

Exit 0 if every requested RVA mapped uniquely, 1 if any did not.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

try:
    import capstone  # type: ignore
    import pefile  # type: ignore
except ImportError:
    print("Error: capstone/pefile required. Use .venv\\Scripts\\python", file=sys.stderr)
    sys.exit(2)

import gen_sig  # reuse PeContext / wildcard / scan helpers


def extract_unique_sig(pe_ctx: "gen_sig.PeContext", rva: int, max_bytes: int = 256) -> str:
    """Shortest wildcarded prologue signature at `rva` that is unique in old .text."""
    if rva < pe_ctx.text_va or rva >= pe_ctx.text_va + len(pe_ctx.text_bytes):
        raise ValueError(f"RVA 0x{rva:X} outside .text")
    start = rva - pe_ctx.text_va
    window = pe_ctx.text_bytes[start : start + max_bytes]

    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True

    tokens: list[str] = []
    unique = False
    extra = 0
    for insn in md.disasm(window, rva):
        rel = insn.address - rva
        toks, _, _ = gen_sig.wildcard_instruction_tokens(insn, rel, "function_start", None, None)
        tokens.extend(toks)
        if not unique:
            pat = " ".join(tokens)
            n = len(gen_sig.scan_text_pattern(pe_ctx.text_bytes, pat))
            if n == 1:
                unique = True
                extra = 2
            elif n == 0:
                raise RuntimeError(f"signature matched 0 in old build at 0x{rva:X}: {pat}")
        else:
            extra -= 1
            if extra <= 0:
                break
    if not unique:
        raise RuntimeError(f"could not isolate a unique signature at 0x{rva:X}")
    return " ".join(tokens)


def pdata_starts(pe: "pefile.PE") -> dict[int, int]:
    """Map function-begin RVA -> size from .pdata RUNTIME_FUNCTION entries."""
    out: dict[int, int] = {}
    for sec in pe.sections:
        name = sec.Name.rstrip(b"\x00").decode("ascii", errors="ignore")
        if name != ".pdata":
            continue
        raw = pe.__data__[sec.PointerToRawData : sec.PointerToRawData + sec.SizeOfRawData]
        for off in range(0, len(raw) - 12, 12):
            begin = int.from_bytes(raw[off : off + 4], "little")
            end = int.from_bytes(raw[off + 4 : off + 8], "little")
            if end > begin:
                out[begin] = end - begin
    return out


def map_one(old_ctx, new_ctx, old_rva, old_pdata, new_pdata):
    sig = extract_unique_sig(old_ctx, old_rva)
    matches = gen_sig.scan_text_pattern(new_ctx.text_bytes, sig)
    if len(matches) == 1:
        return new_ctx.text_va + matches[0], "prologue"
    # Fallback: .pdata size pairing — same-sized function in new build whose
    # prologue matches. Only accept if unambiguous.
    old_size = old_pdata.get(old_rva)
    if old_size:
        cands = []
        for begin, size in new_pdata.items():
            if size != old_size:
                continue
            noff = begin - new_ctx.text_va
            if 0 <= noff < len(new_ctx.text_bytes):
                # compare first 8 bytes (relative operands already wildcarded in sig)
                head = " ".join(sig.split()[:8])
                if gen_sig.scan_text_pattern(new_ctx.text_bytes[noff:], head):
                    cands.append(begin)
        if len(cands) == 1:
            return cands[0], "pdata-size"
    return None, f"unmapped (prologue matches={len(matches)})"


def main() -> int:
    ap = argparse.ArgumentParser(description="Map function RVAs between two SOVIET64.exe builds")
    ap.add_argument("--old", required=True, type=Path, help="Old build exe (e.g. 1.2.0.8)")
    ap.add_argument("--new", required=True, type=Path, help="New build exe (e.g. 1.2.0.9)")
    ap.add_argument("--rva", action="append", default=[], help="Old-build RVA (hex). Repeatable.")
    ap.add_argument("--name", action="append", default=[], help="Name for each --rva (same order).")
    ap.add_argument("--offsets", type=Path, default=None, help="Map every declarative base pattern in this ini.")
    ap.add_argument("--list", type=Path, default=None, help="Bulk file: one 'name 0xRVA' per line (';'/ '#'/'//' comments).")
    args = ap.parse_args()

    old_ctx = gen_sig.PeContext(args.old)
    new_ctx = gen_sig.PeContext(args.new)
    old_pe = old_ctx.pe
    new_pe = new_ctx.pe
    old_pdata = pdata_starts(old_pe)
    new_pdata = pdata_starts(new_pe)

    print(f"Old: {args.old.name} (TS=0x{old_ctx.timestamp:08X})")
    print(f"New: {args.new.name} (TS=0x{new_ctx.timestamp:08X})")
    print("-" * 78)

    targets: list[tuple[str, int]] = []
    if args.offsets:
        _, secs = gen_sig.parse_ini_sections(args.offsets.read_text(encoding="utf-8-sig"))
        for name, kv in secs.items():
            if not gen_sig.is_declarative_section(name, kv):
                continue
            pat = gen_sig.get_versioned_key(kv, "pattern", "1.2.0.8", "").strip()
            if not pat:
                continue
            m = gen_sig.scan_text_pattern(old_ctx.text_bytes, pat)
            if len(m) == 1:
                targets.append((name, old_ctx.text_va + m[0]))
    if args.list:
        # Bulk mode: a text file with one "name 0xRVA" (or "name RVA") per line.
        # Blank lines and lines starting with ';', '#', or '//' are skipped. This is
        # the generic entry point for harvesting addresses from any mod source.
        for raw in args.list.read_text(encoding="utf-8-sig").splitlines():
            line = raw.strip()
            if not line or line[0] in ";#/":
                continue
            parts = line.split()
            if len(parts) < 2:
                continue
            nm = parts[0]
            tok = parts[1]
            rva = int(tok, 16) if tok.lower().startswith("0x") else int(tok, 0)
            targets.append((nm, rva))
    for i, r in enumerate(args.rva):
        nm = args.name[i] if i < len(args.name) else f"rva_{r}"
        targets.append((nm, int(r, 16) if r.lower().startswith("0x") else int(r, 0)))

    failures = 0
    for name, rva in targets:
        try:
            mapped, how = map_one(old_ctx, new_ctx, rva, old_pdata, new_pdata)
        except Exception as exc:  # noqa: BLE001
            print(f"  [ERR ]  {name:<22} 0x{rva:08X}  {exc}")
            failures += 1
            continue
        if mapped is None:
            print(f"  [FAIL]  {name:<22} 0x{rva:08X}  {how}")
            failures += 1
        else:
            print(f"  [MAP ]  {name:<22} 0x{rva:08X} -> 0x{mapped:08X}  ({how})")

    print("-" * 78)
    print(f"Mapped {len(targets) - failures}/{len(targets)}; failures={failures}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())