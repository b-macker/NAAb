#!/usr/bin/env python3
"""Writes the licence texts a download must carry: NAAb's own, and those of the
code built into naab-lang and naab-gov.

    licenses.py OUT [--also NAME=FILE ...]

package_unix.sh and package_windows.ps1 call it. --also adds what one download
carries besides (OpenSSL inside the macOS binaries, each DLL in the Windows
zip). It stops, writing nothing, on anything in external/ that neither table
below names and on a licence text it cannot find: a library added later is
decided here before a download can be made without its licence (A368).
"""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

# external/ directory -> (name, its licence file). spdlog and cpp-httplib are in
# naab-lang only, and QuickJS is not in the Windows build.
BUILT_IN = {
    "abseil-cpp": ("Abseil", "LICENSE"),
    "cpp-httplib": ("cpp-httplib", "LICENSE"),
    "fmt": ("fmt", "LICENSE"),
    "json": ("JSON for Modern C++", "LICENSE.MIT"),
    "quickjs-2021-03-27": ("QuickJS", "LICENSE"),
    "re2": ("RE2", "LICENSE"),
    "spdlog": ("spdlog", "LICENSE"),
    "tomlplusplus": ("toml++", "LICENSE"),
}
# In no download.
NOT_BUILT_IN = {
    "googletest": "the unit tests",
    "linenoise.c": "the separate REPL programs", "linenoise.h": "", "LICENSE.linenoise": "",
    "patches": "NAAb's own changes to QuickJS",
    "quickjs-2021-03-27.tar.xz": "QuickJS as downloaded",
}


def read(path, shortest=200):
    with open(path, encoding="utf-8", errors="replace") as f:
        text = f.read().replace("\r\n", "\n").strip()
    if len(text) < shortest:
        raise SystemExit("licenses.py: %s holds no licence text" % path)
    return text


def main(argv):
    if not argv or len(argv) % 2 == 0 or any(a != "--also" for a in argv[1::2]):
        raise SystemExit("usage: licenses.py OUT [--also NAME=FILE ...]")
    out, also = argv[0], [a.split("=", 1) for a in argv[2::2]]
    external = os.path.join(ROOT, "external")
    unknown = sorted(d for d in os.listdir(external)
                     if d not in BUILT_IN and d not in NOT_BUILT_IN and not d.startswith("."))
    if unknown:
        raise SystemExit("licenses.py: is this in the downloads? external/%s is in neither of its tables"
                         % ", external/".join(unknown))
    parts = [(name, read(os.path.join(external, d, f))) for d, (name, f) in sorted(BUILT_IN.items())]
    # SQLite is in the public domain: its text is one sentence.
    parts += [(name, read(path, 20)) for name, path in also]
    line = "=" * 78
    text = ["NAAb", line, read(os.path.join(ROOT, "LICENSE")), "",
            "NAAb's downloads are built with the software below, each under its own licence.",
            "  " + ", ".join(name for name, _ in parts)]
    for name, body in parts:
        text += ["", "", name, line, body]
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(text) + "\n")
    print("%s: NAAb, %s" % (os.path.basename(out), ", ".join(name for name, _ in parts)))


main(sys.argv[1:])
