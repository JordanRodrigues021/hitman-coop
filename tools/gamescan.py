#!/usr/bin/env python3
# HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
# Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
# the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

"""Static look-ups in a game executable or DLL, for finding engine functions by what they use.

  python tools/gamescan.py <exe> pattern "40 57 48 83 EC ?? 80"   where these bytes are
  python tools/gamescan.py <exe> import PxCreateFoundation        the import's slot, and who uses it
  python tools/gamescan.py <exe> xrefs 0x1234                     code that calls or points at an address
  python tools/gamescan.py <exe> string "some text"               the string's address, and who uses it
  python tools/gamescan.py <exe> dis 0x1234 [max instructions]    a function, with imports, strings and
                                                                  call targets named
"""
import bisect, hashlib, os, pickle, re, struct, sys, tempfile
import capstone, numpy as np, pefile
from capstone.x86 import X86_OP_IMM, X86_OP_MEM, X86_REG_RIP


class Image:
    def __init__(self, path):
        # The mapped image and its tables take a while to read out of a 40 MB file: kept in the temp
        # folder, under a name made from the file's path, size and date.
        st = os.stat(path)
        key = hashlib.sha1(("%s %d %d v2" % (os.path.abspath(path), st.st_size, st.st_mtime_ns)).encode()).hexdigest()[:16]
        cache = os.path.join(tempfile.gettempdir(), "gamescan-%s.bin" % key)
        if os.path.exists(cache):
            with open(cache, "rb") as f:
                self.base, self.data, self.funcs, self.code, self.imports = pickle.load(f)
        else:
            pe = pefile.PE(path, fast_load=True)
            pe.parse_data_directories([1])
            self.base = pe.OPTIONAL_HEADER.ImageBase
            self.data = bytes(pe.get_memory_mapped_image())
            self.funcs = self._functions(pe)
            self.code = [(x.VirtualAddress, x.VirtualAddress + x.Misc_VirtualSize) for x in pe.sections
                         if x.Characteristics & 0x20000000]
            self.imports = {}
            for lib in getattr(pe, "DIRECTORY_ENTRY_IMPORT", []):
                for i in lib.imports:
                    self.imports[i.address - self.base] = "%s!%s" % (lib.dll.decode(), (i.name or b"#%d" % (i.ordinal or 0)).decode())
            with open(cache, "wb") as f:
                pickle.dump((self.base, self.data, self.funcs, self.code, self.imports), f)
        self.starts = [f[0] for f in self.funcs]
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        self.md.detail = True

    def _functions(self, pe):
        """(start, end) of each function; pieces the compiler split off (chained unwind info) that
        follow on from their function are joined to it."""
        d = pe.OPTIONAL_HEADER.DATA_DIRECTORY[3]
        raw = self.data[d.VirtualAddress:d.VirtualAddress + d.Size]
        out = []
        for i in range(0, len(raw) - 11, 12):
            start, end, unwind = struct.unpack_from("<III", raw, i)
            if not start or unwind >= len(self.data):
                continue
            chained = (self.data[unwind & ~3] >> 3) & 4
            if chained and out and out[-1][1] == start:
                out[-1] = (out[-1][0], end)
            else:
                out.append((start, end))
        return sorted(out)

    def func(self, rva):
        i = bisect.bisect_right(self.starts, rva) - 1
        return self.funcs[i] if i >= 0 and self.funcs[i][0] <= rva < self.funcs[i][1] else None

    def pattern(self, text):
        rx = b"".join(b"." if "?" in b else re.escape(bytes([int(b, 16)])) for b in text.split())
        return [m.start() for m in re.finditer(rx, self.data, re.S)]

    def xrefs(self, rva):
        """Relative references to rva from code: calls, jumps and RIP-relative operands."""
        out = []
        for lo, hi in self.code:
            for tail in (0, 1, 4):      # bytes of immediate after the displacement
                want = rva - tail - 4
                # disp == rva - (position + 4 + tail)
                view = memoryview(self.data)
                for shift in range(4):
                    ints = view[lo + shift:lo + shift + ((hi - lo - shift) // 4) * 4].cast("i")
                    if len(ints) == 0:
                        continue
                    a = np.frombuffer(ints, dtype="<i4").astype("int64")
                    pos = lo + shift + np.arange(len(a), dtype="int64") * 4
                    out += [(int(p), tail) for p in pos[a + pos == want]]
        return sorted(out)

    def text_at(self, rva):
        end = self.data.find(b"\0", rva, rva + 120)
        s = self.data[rva:end] if end > rva + 3 else b""
        return s.decode() if s and all(32 <= c < 127 for c in s) else None

    def name(self, rva):
        if rva in self.imports:
            return self.imports[rva]
        t = self.text_at(rva)
        return repr(t) if t else None

    def dis(self, start, end, limit=100000):
        out = []
        for ins in self.md.disasm(self.data[start:end], start):
            note = ""
            for op in ins.operands:
                if op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP:
                    t = ins.address + ins.size + op.mem.disp
                    note = "  ; [%x] %s" % (t, self.name(t) or "")
                elif op.type == X86_OP_IMM and ins.mnemonic == "call":
                    note = "  ; fn"
            out.append("%8x  %-9s %s%s" % (ins.address, ins.mnemonic, ins.op_str, note))
            if len(out) >= limit:
                break
        return out


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    if len(sys.argv) < 4:
        print(__doc__)
        return 2
    g = Image(sys.argv[1])
    what, arg = sys.argv[2], sys.argv[3]

    def users(rva):
        for p, _ in g.xrefs(rva)[:60]:
            f = g.func(p)
            print("  at %x in function %s" % (p, "%x..%x" % f if f else "?"))

    if what == "pattern":
        for h in g.pattern(arg):
            f = g.func(h)
            print("%x in function %s" % (h, "%x..%x" % f if f else "?"))
    elif what == "import":
        for rva, name in g.imports.items():
            if arg.lower() in name.lower():
                print("%x %s" % (rva, name))
                users(rva)
    elif what == "xrefs":
        users(int(arg, 16))
    elif what == "string":
        i = -1
        while (i := g.data.find(arg.encode(), i + 1)) >= 0:
            print("%x %r" % (i, g.text_at(i)))
            users(i)
    elif what == "dis":
        rva = int(arg, 16)
        f = g.func(rva) or (rva, rva + 4096)
        print("function %x..%x" % f)
        print("\n".join(g.dis(f[0], f[1], int(sys.argv[4]) if len(sys.argv) > 4 else 100000)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
