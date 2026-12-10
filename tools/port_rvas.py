"""Carry RVAs from one Minecraft.Windows.exe build to another.

usage: python port_rvas.py OLD.exe NEW.exe name=0xRVA [name=0xRVA ...]
       python port_rvas.py OLD.exe NEW.exe --profile 1.26.70.3

--profile carries every address BedrockMCP keeps for that build (src/payload/builds.hpp and the
Conduit profile), read through profiles.py; check the result with verify_profiles.py.

Each RVA is a function start, an address inside a function (a return address),
or data referenced from code. Functions are matched by their instruction bytes
with relative operands masked; data and functions are also carried through the
code that references them in the old build.
"""

import bisect
import collections
import struct
import sys

import capstone
import numpy as np


class Image:
    def __init__(self, path):
        self.data = open(path, "rb").read()
        d = self.data
        pe = struct.unpack_from("<I", d, 0x3C)[0]
        nsec = struct.unpack_from("<H", d, pe + 6)[0]
        optsize = struct.unpack_from("<H", d, pe + 20)[0]
        opt = pe + 24
        self.image_base = struct.unpack_from("<Q", d, opt + 24)[0]
        exc_rva, exc_size = struct.unpack_from("<II", d, opt + 112 + 3 * 8)
        self.sections = []
        sec = opt + optsize
        for _ in range(nsec):
            name = d[sec:sec + 8].rstrip(b"\0").decode()
            vsize, va, rsize, raw = struct.unpack_from("<IIII", d, sec + 8)
            self.sections.append((name, va, vsize, raw, rsize))
            sec += 40
        text = next(s for s in self.sections if s[0] == ".text")
        self.text_rva, self.text_raw, self.text_size = text[1], text[3], min(text[2], text[4])
        off = self.rva2off(exc_rva)
        entries = sorted(struct.unpack_from("<III", d, off + i * 12) for i in range(exc_size // 12))
        self.entries = entries
        self.begins = [e[0] for e in entries]
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        self.md.detail = True
        self._refs = None

    def rva2off(self, rva):
        for _, va, vsize, raw, rsize in self.sections:
            if va <= rva < va + max(vsize, rsize):
                return raw + rva - va
        return None

    def off2rva(self, off):
        for _, va, vsize, raw, rsize in self.sections:
            if raw <= off < raw + rsize:
                return va + off - raw
        return None

    def read(self, rva, size):
        off = self.rva2off(rva)
        return self.data[off:off + size]

    def function(self, rva):
        i = bisect.bisect_right(self.begins, rva) - 1
        if i < 0 or not self.entries[i][0] <= rva < self.entries[i][1]:
            return None
        return self.entries[i][0], self.entries[i][1]

    def masked(self, begin, end, loose=False):
        code = self.read(begin, end - begin)
        mask = bytearray(b"\1" * len(code))
        insns = []
        for insn in self.md.disasm(code, begin):
            at = insn.address - begin
            insns.append(insn)
            rip = any(op.type == capstone.x86.X86_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP
                      for op in insn.operands)
            if insn.disp_size and (rip or (loose and insn.disp_size == 4)):
                mask[at + insn.disp_offset:at + insn.disp_offset + insn.disp_size] = b"\0" * insn.disp_size
            if insn.group(capstone.CS_GRP_JUMP) or insn.group(capstone.CS_GRP_CALL):
                if insn.imm_size and (insn.imm_size == 4 or loose) and insn.operands and \
                        insn.operands[0].type == capstone.x86.X86_OP_IMM:
                    mask[at + insn.imm_offset:at + insn.imm_offset + insn.imm_size] = b"\0" * insn.imm_size
        return code, bytes(mask), insns

    def find_masked(self, code, mask, limit=4):
        runs, start = [], None
        for i, m in enumerate(mask + b"\0"):
            if m and start is None:
                start = i
            elif not m and start is not None:
                runs.append((i - start, start))
                start = None
        if not runs:
            return []
        length, anchor = max(runs)
        length = min(length, 48)
        needle = code[anchor:anchor + length]
        lo, hi = self.text_raw, self.text_raw + self.text_size
        hits, at = [], self.data.find(needle, lo, hi)
        while at >= 0:
            off = at - anchor
            cand = self.data[off:off + len(code)]
            if len(cand) == len(code) and all(not m or a == b for a, b, m in zip(cand, code, mask)):
                hits.append(off - self.text_raw + self.text_rva)
                if len(hits) >= limit:
                    break
            at = self.data.find(needle, at + 1, hi)
        return hits

    def scan_refs(self, targets):
        text = self.data[self.text_raw:self.text_raw + self.text_size]
        found = collections.defaultdict(set)
        for shift in range(4):
            n = (len(text) - shift) // 4
            disp = np.frombuffer(text, dtype="<u4", count=n, offset=shift)
            rel = disp + np.arange(n, dtype=np.uint32) * np.uint32(4)
            for tail in (0, 1, 2, 4):
                for target in targets:
                    want = np.uint32((target - self.text_rva - 4 - tail - shift) & 0xFFFFFFFF)
                    for k in np.nonzero(rel == want)[0]:
                        found[target].add(int(k) * 4 + shift + self.text_rva)
            del rel
        self._refs = found

    def code_refs(self, target):
        refs = []
        for at in sorted(self._refs.get(target, ())):
            fn = self.function(at)
            if not fn:
                continue
            code = self.read(fn[0], fn[1] - fn[0])
            for insn in self.md.disasm(code, fn[0]):
                if insn.address <= at < insn.address + insn.size:
                    if referenced(insn) == target:
                        refs.append((fn, insn.address))
                    break
        return refs


def referenced(insn):
    for op in insn.operands:
        if op.type == capstone.x86.X86_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
            return insn.address + insn.size + op.mem.disp
        if op.type == capstone.x86.X86_OP_IMM and (insn.group(capstone.CS_GRP_JUMP) or insn.group(capstone.CS_GRP_CALL)):
            return op.imm
    return None


def match_function(old, new, begin, end, need=0):
    hits = []
    for loose in (False, True):
        code, mask, _ = old.masked(begin, end, loose)
        for size in (len(code), 512, 256, 128, 64):
            if size > len(code) or size <= need or (size < len(code) and size < 64):
                continue
            hits = new.find_masked(code[:size], mask[:size])
            if len(hits) == 1:
                kind = "loose" if loose else "strict"
                return hits[0], f"{kind} {'full' if size == len(code) else f'prefix{size}'}", size
    return None, f"{len(hits)} hits" if hits else "no match", 0


def layout_changes(old, new, begin, mapped, size):
    changes = set()
    a = list(old.md.disasm(old.read(begin, size), begin))
    b = list(new.md.disasm(new.read(mapped, size), mapped))
    for x, y in zip(a, b):
        if x.mnemonic != y.mnemonic:
            break
        for p, q in zip(x.operands, y.operands):
            if p.type == q.type == capstone.x86.X86_OP_MEM and p.mem.base != capstone.x86.X86_REG_RIP \
                    and p.mem.disp != q.mem.disp:
                changes.add((p.mem.disp, q.mem.disp))
    return ", ".join(f"0x{p:x}->0x{q:x}" for p, q in sorted(changes))


def through_refs(old, new, target):
    votes = collections.Counter()
    for (begin, end), at in old.code_refs(target)[:40]:
        mapped, how, size = match_function(old, new, begin, end, at - begin + 16)
        if mapped is None:
            continue
        insn = next(new.md.disasm(new.read(mapped + at - begin, 16), mapped + at - begin), None)
        value = referenced(insn) if insn else None
        if value is not None:
            votes[value] += 1
    return votes


def through_slots(old, new, rva):
    votes = collections.Counter()
    tried = 0
    for slot in range(0, 0x400, 8):
        target = struct.unpack("<Q", old.read(rva + slot, 8))[0] - old.image_base
        fn = old.function(target) if 0 < target < 1 << 32 else None
        if not fn or fn[0] != target:
            if slot and not fn:
                break
            continue
        mapped, how, _ = match_function(old, new, *fn)
        tried += 1
        if mapped is not None:
            needle = struct.pack("<Q", new.image_base + mapped)
            at = new.data.find(needle)
            while at >= 0:
                votes[new.off2rva(at) - slot] += 1
                at = new.data.find(needle, at + 1)
        if votes and votes.most_common(1)[0][1] >= 3 or tried >= 16:
            break
    return votes


def port(old, new, name, rva):
    fn = old.function(rva)
    how = "no referencing function matched"
    if fn and fn[0] == rva:
        mapped, how, size = match_function(old, new, *fn)
        if mapped is not None:
            changed = layout_changes(old, new, rva, mapped, size)
            return f"{name} 0x{rva:x} -> 0x{mapped:x} ({how}, size 0x{fn[1] - fn[0]:x}) {changed}"
    elif fn:
        mapped, how, size = match_function(old, new, *fn, rva - fn[0] + 1)
        if mapped is not None:
            return f"{name} 0x{rva:x} -> 0x{mapped + rva - fn[0]:x} (inside 0x{fn[0]:x}+0x{rva - fn[0]:x}, {how})"
        return f"{name} 0x{rva:x} -> ? (inside 0x{fn[0]:x}+0x{rva - fn[0]:x}: {how})"
    votes = through_refs(old, new, rva)
    if votes:
        text = ", ".join(f"0x{v:x} x{c}" for v, c in votes.most_common(4))
        return f"{name} 0x{rva:x} -> {text} (through references)"
    if not fn:
        votes = through_slots(old, new, rva)
        if votes:
            text = ", ".join(f"0x{v:x} x{c}" for v, c in votes.most_common(4))
            return f"{name} 0x{rva:x} -> {text} (through vtable slots)"
    return f"{name} 0x{rva:x} -> ? ({how})"


def main():
    old, new = Image(sys.argv[1]), Image(sys.argv[2])
    if len(sys.argv) == 5 and sys.argv[3] == "--profile":
        import pathlib

        sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
        import profiles

        wanted = [(c.name, c.rva) for c in profiles.all_checks() if c.version == sys.argv[4]]
        if not wanted:
            sys.exit(f"no profile {sys.argv[4]}")
    else:
        wanted = [(name, int(value, 16)) for name, value in (arg.split("=") for arg in sys.argv[3:])]
    old.scan_refs([rva for _, rva in wanted])
    for name, rva in wanted:
        print(port(old, new, name, rva), flush=True)


if __name__ == "__main__":
    main()
