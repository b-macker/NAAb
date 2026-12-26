#!/bin/sh
# Runs a Linux or macOS download on this machine the way a user does: unpacks
# it into a new directory and uses it there.
#
#   check_unix_download.sh FILE WHERE
#
# FILE   a NAME.tar.gz, or the single signed naab-lang
# WHERE  where this machine's Python blocks must run:
#          inside   python3 is installed with its shared library
#          python3  python3 is installed without it
#          none     there is no python3: a Python block must say so
#
# The downloads of v2.0.1 to v2.0.3 fail this: they did not start without one
# exact Python version, and a Python block gave null (A364).
set -u
file="$1"; where="$2"
dir="$(mktemp -d)"
trap 'rm -rf "$dir"' EXIT
case "$file" in
    *.tar.gz) tar xzf "$file" -C "$dir" || exit 1 ;;
    *) cp "$file" "$dir/naab-lang" && chmod +x "$dir/naab-lang" || exit 1 ;;
esac
cd "$dir" || exit 1
failed=0
# expect WHAT WANTED-STATUS WANTED-TEXT COMMAND...: the command ends with that
# status and prints that text (a grep pattern).
expect() {
    what="$1"; status="$2"; text="$3"; shift 3
    out="$("$@" 2>&1)"; got=$?
    if [ "$got" = "$status" ] && printf '%s\n' "$out" | grep -q -- "$text"; then echo "ok: $what"
    else
        echo "FAILED: $what (exit $got, wanted $status and '$text')"
        printf '%s\n' "$out" | head -20 | sed 's/^/    /'
        failed=1
    fi
}

expect "naab-lang starts" 0 '^NAAb Block Assembly Language v[0-9]' ./naab-lang version
expect "HTTPS is built in" 0 '^HTTPS for naab-lang api: available$' ./naab-lang version
if [ "$file" != "${file%.tar.gz}" ]; then
    expect "naab-gov starts" 0 '[0-9]' ./naab-gov --version
    # The licence texts of NAAb and of the code inside the binaries (A368).
    expect "it carries NAAb's licence" 0 'Copyright (c) [0-9]* Brandon Mackert' cat naab-licenses.txt
    for part in Abseil QuickJS RE2 $([ "$(uname -s)" != Darwin ] || echo OpenSSL); do
        expect "it carries the licence of $part" 0 "^$part\$" cat naab-licenses.txt
    done
fi

mkdir plain governed
printf '{"version": "5.0", "mode": "audit"}\n' > plain/govern.json
printf 'main { print("HELLO_" + string(6 * 7)) }\n' > plain/hello.naab
expect "a program runs" 0 '^HELLO_42$' ./naab-lang run plain/hello.naab

printf 'main {\n    let n = 20\n    let v = <<python[n]\nn * 2 + 2\n>>\n    print("PY_" + string(v))\n}\n' > plain/py.naab
case "$where" in
    inside)  expect "Python runs inside NAAb" 0 '^Python blocks: inside NAAb (Python 3' ./naab-lang version
             expect "a Python block returns its value" 0 '^PY_42$' ./naab-lang run plain/py.naab ;;
    python3) expect "Python runs through python3" 0 '^Python blocks: through python3 (' ./naab-lang version
             expect "a Python block returns its value" 0 '^PY_42$' ./naab-lang run plain/py.naab ;;
    none)    expect "without python3 a Python block says so" 1 "'python3' could not be run" ./naab-lang run plain/py.naab ;;
    *) echo "unknown WHERE: $where"; exit 2 ;;
esac

# The governance is in the download too: a refusal, and beside it the same
# program allowed.
printf '{"version": "5.0", "mode": "enforce", "capabilities": {"env_vars": {"blocked_read": ["DL_SECRET"]}}}\n' > governed/govern.json
printf 'use env\nmain { print("READ_" + env.get("DL_SECRET")) }\n' > governed/read.naab
cp governed/read.naab plain/read.naab
expect "a blocked variable is refused" 3 'DL_SECRET' env DL_SECRET=x1 ./naab-lang run governed/read.naab
expect "the same read is allowed without the rule" 0 '^READ_x1$' env DL_SECRET=x1 ./naab-lang run plain/read.naab

# Under enforce a Python block runs where it is held to every rule: inside NAAb.
# A separate python3 at the default sandbox level is not, so its block is refused.
cp plain/py.naab governed/py.naab
case "$where" in
    inside)  expect "under enforce a Python block runs" 0 '^PY_42$' ./naab-lang run governed/py.naab ;;
    python3) expect "under enforce a separate Python block is refused" 1 'This Python block was not run' ./naab-lang run governed/py.naab ;;
esac
exit $failed
