#!/usr/bin/env python3
"""rule_line_check.py -- a governance message's "Rule:" line holds a rule NAME.

formatError(level, what, location, rule, help, bad, good) prints its fourth
argument as the message's "  Rule: " line, and naab-lsp reads that line back
as the diagnostic's code (include/naab/governance_message_format.h,
ruleName()). A288: seven protected-file refusals passed a sentence there
("the engine records this run's governance evidence in this file"), and five
more passed a sentence beginning with a key ("... allowed_paths does not
match", "manifest modules").

This judges every formatError() call's rule argument by the text it can
print: string literals as written, every other part (a variable's value, a
call) as X, a `std::string("...")` as its literal, `fmt::format` as its format
string with each {} as X, a conditional by both branches, and a bare variable
by its nearest earlier assignment in the same file. The first version judged
only an argument that STARTS with a literal, so `std::string("manifest ") +
list_name` ("manifest files.read") and `result.required` (a failed
prerequisite's required value, printed as "Rule: exists") were never read --
41 of 175 calls at aa7330b4. An argument the scan cannot resolve (a struct
member) fails unless tools/rule_line_known.tsv gives the hand trace.

Usage: rule_line_check.py [FILE...]   (default: every .cpp/.h under src/ and include/)
Prints FILE:LINE: TEXT per offender (UNRESOLVED FILE:LINE: ARG for one it
cannot read) and a closing count line; exit 1 when any offender or unresolved
argument is found, 2 when no formatError call was read (a broken probe), else 0.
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


def blank_comments(text):
    """The text with // and /* */ comments blanked, offsets kept."""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if c in '"\'':
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == '\\' else 1
            out.append(text[i:j + 1])
            i = j + 1
        elif text.startswith('//', i):
            j = text.find('\n', i)
            j = n if j < 0 else j
            out.append(' ' * (j - i))
            i = j
        elif text.startswith('/*', i):
            j = text.find('*/', i)
            j = n if j < 0 else j + 2
            out.append(re.sub(r'[^\n]', ' ', text[i:j]))
            i = j
        else:
            out.append(c)
            i += 1
    return ''.join(out)


def top_level(expr, ch):
    """Indexes of ch outside brackets and literals; a ':' of '::' is skipped."""
    hits, depth, i, n = [], 0, 0, len(expr)
    while i < n:
        c = expr[i]
        if c in '"\'':
            j = i + 1
            while j < n and expr[j] != c:
                j += 2 if expr[j] == '\\' else 1
            i = j + 1
            continue
        if c in '([{':
            depth += 1
        elif c in ')]}':
            depth -= 1
        elif c == ch and depth == 0:
            if ch == ':' and ((i + 1 < n and expr[i + 1] == ':') or (i > 0 and expr[i - 1] == ':')):
                i += 1
                continue
            hits.append(i)
        i += 1
    return hits


def operand_text(op):
    """A + operand's text: its literals as written (escapes kept, as NAME
    expects), `std::string("...")` as its literal, anything else X."""
    op = op.strip()
    m = re.fullmatch(r'std::string\((.*)\)', op, re.S)
    if m and leading_literal(m.group(1)) is not None and \
            re.fullmatch(r'(\s*"(?:[^"\\]|\\.)*"\s*)+', m.group(1)):
        return leading_literal(m.group(1))
    if re.fullmatch(r'(\s*"(?:[^"\\]|\\.)*"\s*)+', op):
        return leading_literal(op)
    return 'X'


def judge(expr, resolve, depth=0):
    """Every text the expression can print, or (None, why)."""
    expr = expr.strip()
    q = top_level(expr, '?')
    if q:
        rest = expr[q[0] + 1:]
        c = top_level(rest, ':')
        if not c:
            return None, 'a conditional the scan cannot split'
        out = []
        for branch in (rest[:c[0]], rest[c[0] + 1:]):
            t, why = judge(branch, resolve, depth)
            if t is None:
                return None, why
            out += t
        return out, None
    m = re.match(r'fmt::format\s*\(', expr)
    if m and expr.endswith(')'):
        fmt_args = split_args(expr, m.end())
        lit = leading_literal(fmt_args[0]) if fmt_args else None
        if lit is None or not re.fullmatch(r'(\s*"(?:[^"\\]|\\.)*"\s*)+', fmt_args[0]):
            return None, 'fmt::format with a computed format string'
        return [re.sub(r'\{[^{}]*\}', 'X', lit)], None
    plus = top_level(expr, '+')
    if not plus:
        if re.fullmatch(r'(\s*"(?:[^"\\]|\\.)*"\s*)+', expr) or expr.startswith('std::string('):
            return [operand_text(expr)], None
        if re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', expr) and depth < 3:
            rhs = resolve(expr)
            if rhs is None:
                return None, f"variable '{expr}' with no assignment before it"
            return judge(rhs, resolve, depth + 1)
        return None, f"'{expr[:60]}'"
    parts, start = [], 0
    for i in plus + [len(expr)]:
        parts.append(expr[start:i])
        start = i + 1
    return [''.join(operand_text(p) for p in parts)], None


def resolver(text, pos):
    """Nearest earlier `NAME = EXPR;` before pos, as EXPR."""
    def resolve(name):
        best = None
        for m in re.finditer(r'\b' + re.escape(name) + r'\s*=(?!=)', text[:pos]):
            best = m
        if not best:
            return None
        j, depth = best.end(), 0
        k = j
        while k < len(text):
            c = text[k]
            if c in '"\'':
                q = c
                k += 1
                while k < len(text) and text[k] != q:
                    k += 2 if text[k] == '\\' else 1
            elif c in '([{':
                depth += 1
            elif c in ')]}':
                depth -= 1
            elif c == ';' and depth == 0:
                return text[j:k]
            k += 1
        return None
    return resolve


def known_unresolved():
    """FILE<TAB>ARGUMENT<TAB>REASON lines: arguments traced by hand."""
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    path = os.path.join(root, 'tools', 'rule_line_known.tsv')
    known = set()
    if os.path.exists(path):
        with open(path, encoding='utf-8', errors='replace') as fh:
            for raw in fh:
                parts = raw.rstrip('\n').split('\t')
                if len(parts) >= 3 and not parts[0].startswith('#'):
                    known.add((parts[0], parts[1].strip()))
    return known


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
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    known = known_unresolved()
    calls = judged = bad = unresolved = 0
    for path in files:
        with open(path, encoding='utf-8', errors='replace') as fh:
            text = blank_comments(fh.read())
        rel = os.path.relpath(os.path.abspath(path), root).replace(os.sep, '/')
        for m in re.finditer(r'\bformatError\s*\(', text):
            args = split_args(text, m.end())
            if len(args) < 4:
                continue          # the declaration, or a call this cannot split
            if re.search(r'(std::string|static)\s+(GovernanceEngine::)?$',
                         text[max(0, m.start() - 40):m.start()]):
                continue          # the definition
            calls += 1
            line = text.count('\n', 0, m.start()) + 1
            arg = re.sub(r'\s+', ' ', args[3].strip())
            texts, why = judge(args[3], resolver(text, m.start()))
            if texts is None:
                if (rel, arg) in known:
                    continue
                unresolved += 1
                shown = arg[:90].encode('ascii', 'replace').decode('ascii')
                sys.stdout.write(f"UNRESOLVED {path}:{line}: {shown} -- {why}\n")
                continue
            judged += 1
            wrong = [t for t in texts if not NAME.match(t)]
            if wrong:
                bad += 1
                shown = wrong[0][:90].encode('ascii', 'replace').decode('ascii')
                sys.stdout.write(f"{path}:{line}: {shown}\n")
    sys.stdout.write(f"formatError calls read: {calls}, rule arguments judged: {judged}, "
                     f"not a rule name: {bad}, unresolved: {unresolved}\n")
    if calls == 0:
        return 2
    return 1 if (bad or unresolved) else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
