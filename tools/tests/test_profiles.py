import pathlib
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
import profiles  # noqa: E402


def make_pe(text_rva, text, version=(1, 26, 70, 3)):
    """A minimal PE: one .text section at text_rva and a VS_FIXEDFILEINFO in the file."""
    pe = 0x80
    header = bytearray(0x200)
    struct.pack_into("<I", header, 0x3C, pe)
    header[pe:pe + 4] = b"PE\0\0"
    struct.pack_into("<HH", header, pe + 4, 0x8664, 1)  # machine, one section
    struct.pack_into("<H", header, pe + 20, 0xF0)  # optional header size
    sec = pe + 24 + 0xF0
    header[sec:sec + 8] = b".text\0\0\0"
    struct.pack_into("<IIII", header, sec + 8, len(text), text_rva, len(text), 0x200)
    ms, ls = (version[0] << 16) | version[1], (version[2] << 16) | version[3]
    info = b"\xbd\x04\xef\xfe" + struct.pack("<III", 0x10000, ms, ls)
    return bytes(header) + text + info


class ProfilesTest(unittest.TestCase):
    def test_reads_the_repository_tables(self):
        payload = profiles.payload_checks()
        versions = {c.version for c in payload}
        self.assertTrue({"1.26.65.1", "1.26.70.3", "1.26.71.1", "1.26.70.26"} <= versions)
        self.assertTrue(all(len(c.expected) == 16 for c in payload if c.name != "chat.model_vtable"))
        self.assertEqual({c.version: c.rva for c in payload if c.name == "chat.model_vtable"},
                         {"1.26.70.3": 0x10311cf0, "1.26.71.1": 0x10339f20, "1.26.70.26": 0x12e8e490})
        self.assertEqual([c.name for c in payload if c.version == "1.26.70.3" and c.name.startswith("gamepad.")],
                         ["gamepad.poll", "gamepad.enabled_check", "gamepad.controllers_load"])
        conduit = [c for c in profiles.conduit_checks() if c.version == "1.26.70.3"]
        self.assertTrue(any(c.name == "conduit.loaderRva" and len(c.expected) == 7 for c in conduit))
        self.assertEqual([n for n, _, _ in profiles.feed_patterns()], ["kFeedSig12670", "kFeedSig12640"])

    def test_verifies_bytes_and_finds_patterns(self):
        code = bytes(range(16))
        text = b"\xcc" * 0x40 + code + b"\xcc" * 0x40
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / "Minecraft.Windows.exe"
            path.write_bytes(make_pe(0x1000, text))
            exe = profiles.Executable(path)
            self.assertEqual(exe.version(), "1.26.70.3")
            good = profiles.Check("1.26.70.3", "good", 0x1040, code, "test")
            bad = profiles.Check("1.26.70.3", "bad", 0x1041, code, "test")
            outside = profiles.Check("1.26.70.3", "data", 0x9000, b"", "test")
            results = {c.name: ok for c, ok, _ in profiles.verify(exe, [good, bad, outside])}
            self.assertEqual(results, {"good": True, "bad": False, "data": False})
            self.assertEqual(exe.find_pattern(code, b"\x01" * 16), [0x1040])


if __name__ == "__main__":
    unittest.main()
