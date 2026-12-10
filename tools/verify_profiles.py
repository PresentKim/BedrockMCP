"""Check BedrockMCP's per-build addresses against Minecraft executables, without running the game.

usage: python verify_profiles.py EXE_OR_FOLDER [...] [--version 1.26.70.3]

Each executable's file version selects the profiles to check (payload tables in builds.hpp and
the Conduit profile); --version overrides it, for example to try one build's addresses on
another. Every function address must hold the bytes the payload compares at run time, every
other address must fall inside the file, and each built-in MouseDevice::feed pattern is searched
in .text. A folder is searched for Minecraft.Windows.exe files. Exit status 1 when anything fails.
"""

import argparse
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import profiles  # noqa: E402


def executables(paths):
    for p in map(pathlib.Path, paths):
        if p.is_dir():
            yield from sorted(p.rglob("Minecraft.Windows.exe"))
        else:
            yield p


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("paths", nargs="+")
    parser.add_argument("--version", help="check this profile instead of the file's own version")
    args = parser.parse_args()
    checks = profiles.all_checks()
    known = sorted({c.version for c in checks})
    failed = False
    for path in executables(args.paths):
        exe = profiles.Executable(path)
        version = args.version or exe.version()
        mine = [c for c in checks if c.version == version]
        print(f"{path}: file version {exe.version()}, checking profile {version}")
        if not mine:
            print(f"  no profile for {version} (profiles: {', '.join(known)})")
            failed = True
        for c, ok, detail in profiles.verify(exe, mine):
            failed |= not ok
            print(f"  {'ok  ' if ok else 'FAIL'} {c.name:36} 0x{c.rva:08x} {detail}  [{c.source}]")
        for name, data, mask in profiles.feed_patterns():
            hits = exe.find_pattern(data, mask)
            where = ", ".join(f"0x{h:x}" for h in hits) or "none"
            print(f"  {'info'} feed pattern {name}: {len(hits)} match(es) at {where}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
