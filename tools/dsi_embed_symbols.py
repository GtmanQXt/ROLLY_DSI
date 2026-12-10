#!/usr/bin/env python3
"""Write the function table into the DSi profiler's symbol blob of a linked reGML .elf.

    dsi_embed_symbols.py <regml-dsi.elf> <arm-none-eabi-nm>

The on-screen profiler report (src/platform/dsi/profiler.cpp) then shows function names
instead of raw code addresses.
"""
import re
import struct
import subprocess
import sys

MAGIC = b"RGML_SYMTAB_v1__"
CAPACITY = 4800
NAME_BYTES = 112 * 1024
NAME_MAX = 26


def short_name(demangled: str) -> str:
    # Drop the parameter list and template arguments, keep the last two scope components.
    text = demangled.replace("(anonymous namespace)::", "")
    out, depth = [], 0
    for ch in text:
        if ch in "<(":
            if depth == 0 and ch == "(" and out and not "".join(out).endswith("{lambda"):
                break
            depth += 1
            continue
        if ch in ">)":
            depth = max(0, depth - 1)
            continue
        if depth == 0:
            out.append(ch)
    name = "".join(out).strip()
    name = re.sub(r"\[abi:[^\]]*\]", "", name)
    name = name.replace("(anonymous namespace)::", "").replace("regml::", "")
    parts = [p for p in name.split("::") if p]
    if len(parts) > 2:
        parts = parts[-2:]
    name = "::".join(parts) or demangled
    lambdas = re.findall(r"\{lambda\([^{}]*\)#(\d+)\}", demangled)
    if lambdas:
        name = name.split("::")[-1] + "~L" + ".".join(lambdas)
    return name[:NAME_MAX]


def main() -> int:
    elf, nm = sys.argv[1], sys.argv[2]
    listing = subprocess.run([nm, "-n", "-C", "--defined-only", elf], check=True,
                             capture_output=True, text=True).stdout
    funcs = {}
    for line in listing.splitlines():
        m = re.match(r"([0-9a-fA-F]{8}) ([TtWw]) (.+)$", line)
        if not m:
            continue
        addr = int(m.group(1), 16) & ~1
        if addr not in funcs:
            # Name plus the low address digits, so a photo of the report maps back to the .elf.
            funcs[addr] = f"{short_name(m.group(3))[:19]} {addr & 0xFFFFFF:06X}"
    entries = sorted(funcs.items())[:CAPACITY]
    names = bytearray()
    table = bytearray()
    for addr, name in entries:
        encoded = name.encode("ascii", "replace") + b"\0"
        if len(names) + len(encoded) > NAME_BYTES:
            encoded = b"?\0"
        if len(names) + len(encoded) > NAME_BYTES:
            break
        table += struct.pack("<II", addr, len(names))
        names += encoded
    count = len(table) // 8
    data = bytearray(open(elf, "rb").read())
    at = data.find(MAGIC)
    if at < 0 or data.find(MAGIC, at + 1) >= 0:
        print("dsi_embed_symbols: symbol blob not found exactly once", file=sys.stderr)
        return 1
    base = at + len(MAGIC)
    data[base:base + 4] = struct.pack("<I", count)
    data[base + 4:base + 4 + len(table)] = table
    names_at = base + 4 + CAPACITY * 8
    data[names_at:names_at + len(names)] = names
    open(elf, "wb").write(data)
    print(f"dsi_embed_symbols: {count} functions, {len(names)} bytes of names")
    return 0


if __name__ == "__main__":
    sys.exit(main())
