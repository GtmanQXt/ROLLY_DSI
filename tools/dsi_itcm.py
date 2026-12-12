#!/usr/bin/env python3
"""Move the interpreter's hottest functions in an object file into the DSi's ITCM.

The ARM946E-S has an 8 KB instruction cache in front of slow main RAM. The bytecode loop and
the few helpers it calls on every instruction are larger than that, so they keep evicting each
other. ITCM is 32 KB of zero-wait memory next to the core; code placed there never misses.

The BlocksDS linker script puts every `.itcm.*` input section into ITCM, so this renames the
selected `.text.<symbol>` sections of one object to `.itcm.<symbol>`.

    dsi_itcm.py <object.o> <objcopy> <objdump> <c++filt>
"""

import re
import subprocess
import sys

# Matched against demangled names. Keep the total under the ITCM space left by libnds
# (about 30 KB); the link fails if it does not fit.
HOT = [
    # The bytecode loop.
    re.compile(r"^void regml::GameSession::Impl::vm_fast_run<"),
    re.compile(r"^regml::GameSession::Impl::execute\(int, .*regml::StructPtr\)$"),
    # Variable read and write (the slot cache and its slow path).
    re.compile(r"^regml::GameSession::Impl::execute\(.*\)::\{lambda\(bool, std::variant<.*> const&\)#1\}"),
    # Value conversion for typed instructions.
    re.compile(r"^regml::GameSession::Impl::execute\(.*\)::\{lambda\(std::variant<.*>, std::optional<regml::DataType>\)#1\}::operator\(\)"),
    # Operand stack pop.
    re.compile(r"^regml::GameSession::Impl::execute\(.*\)::\{lambda\(\)#2\}::operator\(\)\(\) const$"),
]


# Excluded even when a HOT pattern matches: the variable lookup's slow path, which the
# cache and the fast loop keep off the common path.
COLD = [
    re.compile(r"::\{lambda\(regml::VariableStore\*\)#1\}"),
]


def main() -> int:
    obj, objcopy, objdump, cxxfilt = sys.argv[1:5]
    # objdump prints whole section names; readelf cuts long ones.
    out = subprocess.run([objdump, "-h", "-w", obj], check=True, capture_output=True, text=True).stdout
    sections = sorted(set(re.findall(r"\s(\.text\.(_Z\S+))", out)))
    if not sections:
        return 0
    mangled = [m for _, m in sections]
    demangled = subprocess.run([cxxfilt], input="\n".join(mangled) + "\n", check=True,
                               capture_output=True, text=True).stdout.splitlines()
    args = []
    for (section, symbol), name in zip(sections, demangled):
        if any(p.search(name) for p in HOT) and not any(p.search(name) for p in COLD):
            args += ["--rename-section", f"{section}=.itcm.{symbol}"]
    if args:
        subprocess.run([objcopy, *args, obj], check=True)
        print(f"  ITCM {obj}: {len(args) // 2} functions")
    return 0


if __name__ == "__main__":
    sys.exit(main())
