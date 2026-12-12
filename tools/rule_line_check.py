#!/usr/bin/env python3
"""rule_line_check.py -- a governance message's "Rule:" line holds a rule NAME.

formatError(level, what, location, rule, help, bad, good) prints its fourth
argument as the message's "  Rule: " line, and naab-lsp reads that line back
as the diagnostic's code (include/naab/governance_message_format.h,
ruleName()). A288: seven protected-file refusals passed a sentence there
("the engine records this run's governance evidence in this file"), and five
more passed a sentence beginning with a key ("... allowed_paths does not
match", "manifest modules").

This lists every formatError() call whose rule argument STARTS with a string
literal that is not a rule name: a dotted name, optionally `name = value`
(the value is configuration) or `name["entry"]`. An argument that is not a
literal (a variable, a call) is not judged and is counted.

Usage: rule_line_check.py [FILE...]   (default: every .cpp/.h under src/ and include/)
Prints FILE:LINE: TEXT per offender and a closing count line; exit 1 when any
offender is found, 2 when no formatError call was read (a broken probe), else 0.
ASCII output only.
"""
import os
import re
import sys

# A rule name: dotted identifiers, an optional ["entry"] or [N] subscript, and
# an optional " = value" tail.
NAME = re.compile(r'^[A-Za-z_][A-Za-z0-9_.*<>/-]*(\[(\\"[^\\"]*\\"|\\"|[^\]]*)\]?)?'
                  r'[A-Za-z0-9_.*<>/-]*( = .*)?$')


def split_args(text, start):
    """text[start] is just past '('. Return the call's top-level arguments."""
    args, depth, cur, i, n = [], 0, [], start, len(text)
    while i < n:
        c = text[i]
        if c in '"\'':
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == '\\' else 1
            cur.append(text[i:j + 1])
            i = j + 1
            continue
        if text.startswith('//', i):
            j = text.find('\n', i)
            i = n if j < 0 else j
            continue
        if text.startswith('/*', i):
            j = text.find('*/', i)
            i = n if j < 0 else j + 2
            continue
        if c in '([{':
            depth += 1
        elif c in ')]}':
            if depth == 0:
                args.append(''.join(cur))
                return args
            depth -= 1
        elif c == ',' and depth == 0:
            args.append(''.join(cur))
            cur = []
            i += 1
            continue
        cur.append(c)
        i += 1
    return args


def leading_literal(arg):
    """The adjacent string literals an argument starts with, joined, or None."""
    s, out, i = arg.strip(), [], 0
    while i < len(s) and s[i] == '"':
        j = i + 1
        while j < len(s) and s[j] != '"':
            j += 2 if s[j] == '\\' else 1
        out.append(s[i + 1:j])
        i = j + 1
        while i < len(s) and s[i] in ' \t\r\n':
            i += 1
    return ''.join(out) if out else None


def tracked_sources():
    # The repository root is found from this file, not from git: build-windows
    # cannot run git from a native python (the RL-00 traceback on #426).
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    files = []
    for top in ('src', 'include'):
        for dp, dn, fn in os.walk(os.path.join(root, top)):
            dn.sort()
            files.extend(os.path.join(dp, f) for f in sorted(fn)
                         if f.endswith(('.cpp', '.h')))
    return files


def main(argv):
    files = argv[1:] or tracked_sources()
    calls = judged = bad = 0
    for path in files:
        with open(path, encoding='utf-8', errors='replace') as fh:
            text = fh.read()
        for m in re.finditer(r'\bformatError\s*\(', text):
            args = split_args(text, m.end())
            if len(args) < 4:
                continue          # the declaration, or a call this cannot split
            calls += 1
            lit = leading_literal(args[3])
            if not lit:
                continue
            judged += 1
            if not NAME.match(lit):
                bad += 1
                line = text.count('\n', 0, m.start()) + 1
                shown = lit[:90].encode('ascii', 'replace').decode('ascii')
                sys.stdout.write(f"{path}:{line}: {shown}\n")
    sys.stdout.write(f"formatError calls read: {calls}, rule literals judged: {judged}, "
                     f"not a rule name: {bad}\n")
    if calls == 0:
        return 2
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
