#!/usr/bin/env python3
"""
RAGE 9 (GTA VI v1.0.2.1) Native Handler Inspector & Disassembler Helper.

Extracts all RAGE 9 native handlers from the game PE's `.pdata` using the
same cold-path (`cmp dword ptr [rcx+10h], 0; js cold; mov rcx, imm64`) scan
used by `coop-mod/src/natives.rs`, and wraps MSVC `dumpbin.exe` for quick
RVA range disassembly.

Usage:
  python tools/rage9_native_inspector.py clusters
  python tools/rage9_native_inspector.py find-id 0x95BE623A0D24F67E
  python tools/rage9_native_inspector.py around 0x04BD2B40 15
  python tools/rage9_native_inspector.py dis 0x04F8D270 0x04F8D2C0
"""

from __future__ import annotations

import argparse
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

IMG_BASE = 0x140000000
REPO_ROOT = Path(__file__).resolve().parent.parent


def resolve_exe(cli_exe: str | None) -> Path:
    if cli_exe:
        return Path(cli_exe)
    env_exe = os.environ.get("GTA6_EXE")
    if env_exe:
        return Path(env_exe)
    game_dir_file = REPO_ROOT / "game-dir.txt"
    if game_dir_file.is_file():
        gdir = game_dir_file.read_text(encoding="utf-8", errors="ignore").strip()
        cand = Path(gdir) / "game_scarlett_master.exe"
        if cand.is_file():
            return cand
    raise FileNotFoundError(
        "Could not locate game_scarlett_master.exe. Pass --exe <path> or set GTA6_EXE."
    )


def resolve_dumpbin() -> str:
    found = shutil.which("dumpbin")
    if found:
        return found
    patterns = [
        r"C:\Program Files\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*\bin\Hostx64\x64\dumpbin.exe",
        r"C:\Program Files (x86)\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*\bin\Hostx64\x64\dumpbin.exe",
    ]
    for pat in patterns:
        matches = sorted(glob.glob(pat), reverse=True)
        if matches:
            return matches[0]
    raise FileNotFoundError(
        "Could not find MSVC dumpbin.exe in PATH or Visual Studio install directories."
    )


def disasm(exe: Path, rva_start: int, rva_end: int) -> str:
    dumpbin = resolve_dumpbin()
    va1 = IMG_BASE + rva_start
    va2 = IMG_BASE + rva_end
    return subprocess.check_output(
        [dumpbin, "/NOLOGO", "/DISASM:NOBYTES", f"/RANGE:0x{va1:X},0x{va2:X}", str(exe)],
        text=True,
        errors="replace",
    )


def load_natives(exe: Path):
    data = exe.read_bytes()
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    timestamp = struct.unpack_from("<I", data, e_lfanew + 8)[0]
    num_sec = struct.unpack_from("<H", data, e_lfanew + 6)[0]
    opt_sz = struct.unpack_from("<H", data, e_lfanew + 20)[0]
    sec_off = e_lfanew + 24 + opt_sz

    secs: dict[str, tuple[int, int, int, int]] = {}
    for i in range(num_sec):
        o = sec_off + i * 40
        name = data[o : o + 8].rstrip(b"\x00").decode("ascii", "replace")
        vsize, vaddr, rsize, raddr = struct.unpack_from("<IIII", data, o + 8)
        secs[name] = (vaddr, vsize, raddr, rsize)

    text_va, _text_vs, text_ra, text_rs = secs[".text"]
    _pdata_va, pdata_vs, pdata_ra, _pdata_rs = secs[".pdata"]
    func_count = pdata_vs // 12

    natives: list[tuple[int, int, int]] = []
    for i in range(func_count):
        entry = pdata_ra + i * 12
        begin, end, _unwind = struct.unpack_from("<III", data, entry)
        if begin < text_va or end > text_va + text_rs or end <= begin or end - begin < 0x10:
            continue
        b_off = text_ra + (begin - text_va)
        fn_len = end - begin
        scan_len = min(fn_len, 0x50)
        fbytes = data[b_off : b_off + min(fn_len, 0x100)]
        idx = fbytes.find(b"\x83\x79\x10\x00", 0, scan_len)
        if idx == -1:
            continue

        tgt_rva = None
        k_max = min(idx + 16, fn_len - 6)
        for k in range(idx + 4, k_max):
            if k >= len(fbytes) - 6:
                break
            if fbytes[k] == 0x78:  # js rel8
                rel = struct.unpack_from("<b", fbytes, k + 1)[0]
                t = begin + k + 2 + rel
                if t >= text_va:
                    tgt_rva = t
                break
            if fbytes[k] == 0x0F and fbytes[k + 1] == 0x88:  # js rel32
                rel = struct.unpack_from("<i", fbytes, k + 2)[0]
                t = begin + k + 6 + rel
                if t >= text_va:
                    tgt_rva = t
                break

        if tgt_rva is not None and text_va <= tgt_rva < text_va + text_rs - 24:
            c_off = text_ra + (tgt_rva - text_va)
            cold = data[c_off : c_off + 32]
            for k in range(14):
                if cold[k] in (0x48, 0x49) and 0xB8 <= cold[k + 1] <= 0xBF:
                    nid = struct.unpack_from("<Q", cold, k + 2)[0]
                    natives.append((begin, end, nid))
                    break

    natives.sort()
    return timestamp, data, secs, natives


def load_known_ids() -> dict[int, str]:
    natives_rs = REPO_ROOT / "tools" / "coop-src" / "crates" / "coop-mod" / "src" / "natives.rs"
    if not natives_rs.is_file():
        return {}
    src = natives_rs.read_text(encoding="utf-8", errors="ignore")
    known: dict[int, str] = {}
    for m in re.finditer(r"pub const (\w+): u64 = (0x[0-9A-Fa-f_]+);", src):
        known[int(m.group(2).replace("_", ""), 16)] = m.group(1)
    return known


def main() -> int:
    ap = argparse.ArgumentParser(description="Inspect RAGE 9 native handlers in game_scarlett_master.exe")
    ap.add_argument("--exe", help="Path to game_scarlett_master.exe (defaults to game-dir.txt)")
    sub = ap.add_subparsers(dest="cmd", required=True)

    sub.add_parser("clusters", help="List contiguous native namespace clusters")

    p_dis = sub.add_parser("dis", help="Disassemble an RVA range using dumpbin")
    p_dis.add_argument("rva_start", help="Hex RVA start (e.g. 0x04F8D270)")
    p_dis.add_argument("rva_end", nargs="?", help="Optional hex RVA end (default +0x180)")

    p_ar = sub.add_parser("around", help="List native handlers around a given RVA")
    p_ar.add_argument("rva", help="Hex RVA (e.g. 0x04BD2B40)")
    p_ar.add_argument("radius", nargs="?", type=int, default=20)

    p_fid = sub.add_parser("find-id", help="Locate handler RVA for a 64-bit native ID")
    p_fid.add_argument("native_id", help="Hex native ID (underscores allowed)")

    args = ap.parse_args()
    exe = resolve_exe(args.exe)

    if args.cmd == "dis":
        r1 = int(args.rva_start.replace("_", ""), 16)
        r2 = int(args.rva_end.replace("_", ""), 16) if args.rva_end else r1 + 0x180
        print(disasm(exe, r1, r2))
        return 0

    ts, _data, _secs, natives = load_natives(exe)
    known = load_known_ids()
    print(f"PE TimeDateStamp: 0x{ts:08X} | Extracted native handlers: {len(natives)}")

    if args.cmd == "clusters":
        clusters = []
        cur = [natives[0]]
        for n in natives[1:]:
            if n[0] - cur[-1][1] > 0x4000:
                clusters.append(cur)
                cur = [n]
            else:
                cur.append(n)
        clusters.append(cur)
        print(f"Total clusters: {len(clusters)}")
        for ci, cl in enumerate(clusters):
            hits = [known[nid] for _, _, nid in cl if nid in known]
            tag = ", ".join(hits[:6]) + (f" (+{len(hits) - 6})" if len(hits) > 6 else "")
            print(f"  [{ci:2d}] 0x{cl[0][0]:08X}..0x{cl[-1][1]:08X} count={len(cl):4d}  {tag}")
    elif args.cmd == "around":
        target = int(args.rva.replace("_", ""), 16)
        idx = min(range(len(natives)), key=lambda i: abs(natives[i][0] - target))
        for i in range(max(0, idx - args.radius), min(len(natives), idx + args.radius + 1)):
            b, e, nid = natives[i]
            label = f"  {known[nid]}" if nid in known else ""
            print(f"  [{i:4d}] 0x{b:08X}..0x{e:08X} len=0x{e - b:3X} id=0x{nid:016X}{label}")
    elif args.cmd == "find-id":
        want = int(args.native_id.replace("_", ""), 16)
        matches = [(i, b, e, nid) for i, (b, e, nid) in enumerate(natives) if nid == want]
        if not matches:
            print(f"Native ID 0x{want:016X} not found.")
            return 1
        for i, b, e, nid in matches:
            label = f" ({known[nid]})" if nid in known else ""
            print(f"  [{i:4d}] 0x{b:08X}..0x{e:08X} len=0x{e - b:3X} id=0x{nid:016X}{label}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
