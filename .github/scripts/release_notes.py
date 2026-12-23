#!/usr/bin/env python3
"""release_notes.py VERSION CHANGELOG [--url URL] -- the release page's text.

GitHub keeps 125,000 characters of a release body, and release.yml's release
action cuts a longer one there without a word (its truncateReleaseNotes(),
read at the pinned commit). The notes of the 2.0 line passed that at 2.0.3:
243,000 characters, so the page would have stopped inside an entry (A359).

The page gets the first of these that fits LIMIT:

  1. every section of VERSION's minor line, newest first (as before: 2.0.1's
     notes carry 2.0.0's, which was never published with packages);
  2. VERSION's own section;
  3. VERSION's section up to the end of its "### Upgrading" part, and a link
     to the whole changelog at the tag.

LIMIT leaves room for GitHub's list of merged pull requests, which the action
adds after the notes. A version with no section, or whose text fits in none of
the three forms, is an error: a release is not published with cut notes.
"""
import re
import sys

LIMIT = 100000


def size(text):
    """GitHub's action counts as JavaScript does: UTF-16 code units."""
    return len(text.encode("utf-16-le")) // 2


def sections(text):
    """[(version, body)] in file order; body excludes the version's heading."""
    parts = re.split(r"(?m)^## \[([^\]]+)\].*\n", text)
    return list(zip(parts[1::2], parts[2::2])), re.findall(r"(?m)^## \[[^\]]+\].*\n", text)


def minor(version):
    return version.split(".")[:2]


def notes(version, text, url):
    secs, heads = sections(text)
    names = [v for v, _ in secs]
    if version not in names:
        raise SystemExit("CHANGELOG has no section for %s" % version)
    i = names.index(version)
    own = secs[i][1]
    if not own.strip():
        raise SystemExit("CHANGELOG's section for %s is empty" % version)
    line = own
    for j in range(i + 1, len(secs)):
        if names[j] == "Unreleased" or minor(names[j]) != minor(version):
            break
        line += heads[j] + secs[j][1]
    if size(line) <= LIMIT:
        return line, "the minor line"
    if size(own) <= LIMIT:
        return own, "the version's section"
    m = re.search(r"(?ms)\A.*?^### Upgrading.*?(?=^### |\Z)", own)
    if m:
        short = "%s\nThe full list of changes: %s\n" % (m.group(0), url)
        if size(short) <= LIMIT:
            return short, "the version's section up to its upgrade notes"
    raise SystemExit(
        "the notes for %s are %d characters, over %d, and the section has no "
        "'### Upgrading' part short enough to stand for them" % (version, size(own), LIMIT))


def main(argv):
    if len(argv) not in (3, 5) or (len(argv) == 5 and argv[3] != "--url"):
        raise SystemExit("usage: release_notes.py VERSION CHANGELOG [--url URL]")
    version = argv[1]
    url = argv[4] if len(argv) == 5 else \
        "https://github.com/b-macker/NAAb/blob/v%s/CHANGELOG.md" % version
    with open(argv[2], encoding="utf-8", newline="") as f:
        text = f.read().replace("\r\n", "\n")
    out, form = notes(version, text, url)
    sys.stdout.buffer.write(out.encode("utf-8"))
    sys.stderr.write("release notes for %s: %s, %d characters\n" % (version, form, size(out)))


if __name__ == "__main__":
    main(sys.argv)
