"""Read the per-build addresses BedrockMCP keeps in C++ and check them against executables.

The payload's own tables are in src/payload/builds.hpp, the Conduit (JSON UI) profiles in
third_party/conduit/src/minecraft/versions/bedrock_*.hpp and the MouseDevice::feed patterns in
src/payload/config.cpp. This module parses those files (their layout is regular on purpose) so
tools can verify a profile against its Minecraft.Windows.exe or carry it to a new build without
anyone copying addresses by hand.
"""

import pathlib
import re
import struct

ROOT = pathlib.Path(__file__).resolve().parent.parent
BUILDS_HPP = ROOT / "src" / "payload" / "builds.hpp"
CONDUIT_DIR = ROOT / "third_party" / "conduit" / "src" / "minecraft" / "versions"
CONFIG_CPP = ROOT / "src" / "payload" / "config.cpp"

# Conduit stores each checked function's RVA and its expected first bytes under these names.
CONDUIT_PAIRS = {
    "loaderRva": "loaderPrefix",
    "frameRva": "framePrefix",
    "completionRva": "completionPrefix",
    "uiReloadCallbackRva": "uiCallbackPrefix",
    "screenNameRva": "screenPrefix",
    "viewRenderRva": "viewPrefix",
    "flushTextRva": "flushPrefix",
    "spriteDrawRva": "spritePrefix",
    "drawImageRva": "drawPrefix",
    "resourceConstructorRva": "constructorPrefix",
    "textureGetterRva": "getterPrefix",
}

_BYTES = r"\{((?:\s*0x[0-9a-fA-F]+\s*,?)+)\}"


def _bytes(text):
    return bytes(int(b, 16) for b in re.findall(r"0x[0-9a-fA-F]+", text))


class Check:
    """One address of one build: an RVA, the bytes expected there (may be empty) and its source."""

    def __init__(self, version, name, rva, expected, source):
        self.version, self.name, self.rva, self.expected, self.source = version, name, rva, expected, source

    def __repr__(self):
        return f"Check({self.version}, {self.name}, 0x{self.rva:x}, {self.expected.hex()})"


def _entries(text, struct_name):
    """Yield (version, body) for each `Name{"1.2.3.4", ...},` entry of a table."""
    for m in re.finditer(struct_name + r'\{"([\d.]+)",(.*?)\n\s*(?=' + struct_name + r'\{|\};)', text, re.S):
        yield m.group(1), m.group(2)


def payload_checks(text=None):
    text = BUILDS_HPP.read_text() if text is None else text
    checks = []
    for struct_name, names in (("Chat", ("chat.tick", "chat.send_chat", "chat.run_command")),
                               ("Gamepad", ("gamepad.poll", "gamepad.enabled_check", "gamepad.controllers_load"))):
        for version, body in _entries(text, struct_name):
            pairs = re.findall(r"\{\s*(0x[0-9a-fA-F]+)\s*,\s*" + _BYTES + r"\s*\}", body)
            for name, (rva, data) in zip(names, pairs):
                checks.append(Check(version, name, int(rva, 16), _bytes(data), "builds.hpp k" + struct_name))
    for version, body in _entries(text, "Chat"):
        model_vtable = re.search(r",\s*(0x[0-9a-fA-F]+)\s*,\s*0x[0-9a-fA-F]+\s*\},\s*(?://.*\s*)*$", body)
        if model_vtable:
            checks.append(Check(version, "chat.model_vtable", int(model_vtable.group(1), 16), b"", "builds.hpp kChat"))
    for version, body in _entries(text, "Options"):
        m = re.match(r"\s*(0x[0-9a-fA-F]+)\s*,\s*" + _BYTES, body)
        if m:
            checks.append(Check(version, "options.get", int(m.group(1), 16), _bytes(m.group(2)), "builds.hpp kOptions"))
    return checks


def conduit_checks(directory=CONDUIT_DIR):
    checks = []
    for path in sorted(pathlib.Path(directory).glob("bedrock_*.hpp")):
        text = path.read_text()
        version = re.search(r'CompatibilityProfile \w+\{\s*"([\d.]+)"', text)
        if not version:
            continue
        rvas = {k: int(v, 16) for k, v in re.findall(r"\.(\w+Rva)\s*=\s*(0x[0-9a-fA-F]+)", text)}
        prefixes = {k: _bytes(v) for k, v in re.findall(r"\.(\w+Prefix)\s*=\s*" + _BYTES, text)}
        for rva_name, prefix_name in CONDUIT_PAIRS.items():
            if rva_name in rvas:
                checks.append(Check(version.group(1), "conduit." + rva_name, rvas[rva_name],
                                    prefixes.get(prefix_name, b""), path.name))
        for rva_name, rva in rvas.items():
            if rva_name not in CONDUIT_PAIRS:
                checks.append(Check(version.group(1), "conduit." + rva_name, rva, b"", path.name))
    return checks


def all_checks():
    return payload_checks() + conduit_checks()


def feed_patterns(text=None):
    """The built-in MouseDevice::feed patterns, as (name, bytes, mask)."""
    text = CONFIG_CPP.read_text() if text is None else text
    out = []
    for name, body in re.findall(r"const char\* (kFeedSig\w+)\s*=\s*((?:\s*\"[^\"]*\")+);", text):
        tokens = "".join(re.findall(r'"([^"]*)"', body)).split()
        data = bytes(0 if t in ("?", "??") else int(t, 16) for t in tokens)
        mask = bytes(0 if t in ("?", "??") else 1 for t in tokens)
        out.append((name, data, mask))
    return out


class Executable:
    """The parts of a PE file the checks need: sections, RVA reads and the file version."""

    def __init__(self, path):
        self.path = pathlib.Path(path)
        self.data = self.path.read_bytes()
        d = self.data
        pe = struct.unpack_from("<I", d, 0x3C)[0]
        if d[pe:pe + 4] != b"PE\0\0":
            raise ValueError(f"{path} is not a PE file")
        nsec = struct.unpack_from("<H", d, pe + 6)[0]
        optsize = struct.unpack_from("<H", d, pe + 20)[0]
        sec = pe + 24 + optsize
        self.sections = []
        for _ in range(nsec):
            name = d[sec:sec + 8].rstrip(b"\0").decode(errors="replace")
            vsize, va, rsize, raw = struct.unpack_from("<IIII", d, sec + 8)
            self.sections.append((name, va, vsize, raw, rsize))
            sec += 40

    def read(self, rva, size):
        for _, va, vsize, raw, rsize in self.sections:
            if va <= rva < va + max(vsize, rsize):
                off = raw + rva - va
                if rva - va + size > rsize:
                    return None
                return self.data[off:off + size]
        return None

    def mapped(self, rva):
        return any(va <= rva < va + max(vsize, rsize) for _, va, vsize, _, rsize in self.sections)

    def version(self):
        # VS_FIXEDFILEINFO: signature 0xFEEF04BD, struct version, then file version MS and LS.
        at = self.data.find(b"\xbd\x04\xef\xfe")
        if at < 0:
            return None
        ms, ls = struct.unpack_from("<II", self.data, at + 8)
        return f"{ms >> 16}.{ms & 0xFFFF}.{ls >> 16}.{ls & 0xFFFF}"

    def text(self):
        for name, va, vsize, raw, rsize in self.sections:
            if name == ".text":
                return va, self.data[raw:raw + min(vsize, rsize)]
        return 0, b""

    def find_pattern(self, data, mask, limit=4):
        """RVAs in .text where `data` matches at every position `mask` marks, up to `limit`."""
        va, text = self.text()
        fixed = max(range(len(mask)), key=lambda i: (mask[i], -i)) if any(mask) else 0
        anchor = bytes(data[: next((i for i, m in enumerate(mask) if not m), len(mask))]) or bytes([data[fixed]])
        hits = []
        start = 0
        while len(hits) < limit:
            at = text.find(anchor, start)
            if at < 0:
                break
            if all(not m or text[at + i:at + i + 1] == bytes([b]) for i, (b, m) in enumerate(zip(data, mask))):
                hits.append(va + at)
            start = at + 1
        return hits


def verify(exe, checks):
    """(check, ok, detail) for each check; an address without expected bytes only has to be mapped."""
    results = []
    for c in checks:
        if not c.expected:
            ok = exe.mapped(c.rva)
            results.append((c, ok, "mapped" if ok else "outside the file's sections"))
            continue
        got = exe.read(c.rva, len(c.expected))
        if got is None:
            results.append((c, False, "outside the file's sections"))
        elif got != c.expected:
            results.append((c, False, f"expected {c.expected.hex(' ')}, found {got.hex(' ')}"))
        else:
            results.append((c, True, "bytes match"))
    return results
