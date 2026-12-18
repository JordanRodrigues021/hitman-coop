# HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
# Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
# the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

"""Check every ZHMModSDK pattern (hooks, functions, globals) against a HITMAN3.exe.

  python tools/check-sdk-patterns.py <HITMAN3.exe> [ZHMModSDK source dir]

A pattern that matches 0 times means the SDK can't find that game function or global
any more (after a game update). One that matches more than once resolves to the first
match, which may be the wrong function. Run it before trusting an SDK on a new game build.
"""
import re, sys, os, pefile

exe = sys.argv[1]
sdk = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(__file__), "..", "ref", "ZHMModSDK")
src = os.path.join(sdk, "ZHMModSDK", "Src")

pe = pefile.PE(exe, fast_load=True)
image = bytearray(pe.OPTIONAL_HEADER.SizeOfImage)
for s in pe.sections:
    data = s.get_data()
    image[s.VirtualAddress:s.VirtualAddress + len(data)] = data
image = bytes(image)

entry = re.compile(r"(PATTERN_[A-Z_]+)\(\s*((?:\"(?:[^\"\\]|\\.)*\"\s*)+),\s*\"([^\"]*)\"\s*,\s*([^;]*?)\)\s*;", re.S)
def unescape(lits):
    out = b""
    for lit in re.findall(r"\"((?:[^\"\\]|\\.)*)\"", lits):
        out += lit.encode("latin-1").decode("unicode_escape").encode("latin-1")
    return out

bad = 0; total = 0
for name in ("Hooks.cpp", "Functions.cpp", "Globals.cpp"):
    text = open(os.path.join(src, name), encoding="utf-8").read()
    # drop commented-out entries (the SDK keeps old patterns in /* */ and // blocks)
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"(?m)^\s*//.*$", "", text)
    for kind, lits, mask, rest in entry.findall(text):
        pat = unescape(lits)
        if len(pat) != len(mask):
            print(f"?? {name}: pattern/mask length differ for {rest[:60]}"); continue
        rx = b"".join(b"." if m == "?" else re.escape(bytes([c])) for c, m in zip(pat, mask))
        hits = [m.start() for m in re.finditer(rx, image, re.S)]
        total += 1
        ident = [a.strip() for a in rest.split(",")]
        label = next((a for a in ident if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", a) and not a.isdigit()), rest[:40])
        if len(hits) != 1:
            bad += 1
            print(f"{'MISSING' if not hits else 'x%d' % len(hits):8} {name:14} {kind:26} {label}" + (f"  first +0x{hits[0]:x}" if hits else ""))
print(f"{total} patterns, {bad} not unique or missing")
