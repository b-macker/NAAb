#!/usr/bin/env bash
# test_bound_containers.sh -- text inside a list or dict bound into a block
# arrives as text, on every route (A349).
#
# A294 gave every route one way to quote a bound STRING. A list or dict still had
# three writers. codegen.run_with_args and run_strict used NaabVal::toString(),
# which puts no quotes on the text inside: a list holding "6*7" reached Python,
# Ruby, PHP and shell code as 42, so a model's reply passed in a list ran as
# code, under enforce. In a shell block a list of more than one item arrived cut
# at its first space, with an error from bash ([1, 2] as "[1,"), and on the
# tree-walker a dict's key ran ("$(...)" inside double quotes).
#
# One text, holding what each language would evaluate, a quote of each kind and
# a backslash, is bound as a list item, a dict value, a dict key and a nested
# list item, and must come back equal (compared by the NAAb program).
#   BC-<language>-<route>-<place>   route: block (VM, enforce), codegen (VM,
#       enforce; the nested place goes through run_strict), tree (tree-walker,
#       audit, which enforce refuses).
#   BC-<language>-<route>-numbers   CONTROL: a list of two numbers arrives as two
#       numbers, so a route that bound nothing cannot pass.
#
# Kill table (observed 2026-12-23, one scratch build, one mutant at a time; none
# on: all 75 pass):
#   K1 codegen writes a container with toString()    every codegen arm but the
#                                                    numbers of four languages
#   K2 no JSON text for shell                        every shell arm
#   K3 ... on the tree-walker only                   shell-tree
#   K4 a quote inside the JSON text not escaped      every shell arm but numbers
#   K5 a dict's key not escaped for its language     block-key, codegen-key (the
#                                                    tree-walker's writer is its own)
#   K6 an item of a nested list written unquoted     block-nested, codegen-nested
# Red first (observed, master 3e6b4dfa): 34 of 75 fail: every codegen arm that
# holds text, every shell arm.
set -uo pipefail
cd "$(dirname "$0")/../.." || exit 2
ROOT="$PWD"; NAAB="${NAAB:-$ROOT/build/naab-lang}"
[ -x "$NAAB" ] || { echo "naab-lang not built"; exit 1; }
source tests/helpers/trust_setup.sh; isolate_trust_store
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT; cd "$W" || exit 2
PASS=0; FAIL=0; SKIP=0
for mode in enforce audit; do mkdir $mode; cat > $mode/govern.json <<E
{"version": "4.0", "mode": "$mode", "security": {"sandbox_level": "elevated"},
 "languages": {"allowed": ["python", "javascript", "ruby", "php", "shell"]},
 "capabilities": {"shell": {"enabled": true}}, "codegen": {"enabled": true}}
E
done

# How each language reads the item back: list, dict value, dict key, nested, sum
# of [1, 2] as text (codegen gives a program text or printed output only).
reads(){ case $1 in
    python)     printf '%s\n' 'v[0]' 'v["k"]' 'list(v)[0]' 'v[0][0]' 'str(v[0] + v[1])';;
    javascript) printf '%s\n' 'v[0]' 'v["k"]' 'Object.keys(v)[0]' 'v[0][0]' 'String(v[0] + v[1])';;
    ruby)       printf '%s\n' 'v[0]' 'v["k"]' 'v.keys[0]' 'v[0][0]' 'v[0] + v[1]';;
    php)        printf '%s\n' 'echo $v[0];' 'echo $v["k"];' 'echo array_keys($v)[0];' 'echo $v[0][0];' 'echo $v[0] + $v[1];';;
    shell)      printf '%s\n' 'printf "%s" "$v"' 'printf "%s" "$v"' 'printf "%s" "$v"' 'printf "%s" "$v"' 'printf "%s" "$v"';;
esac; }
# Shell gets JSON text: the NAAb program reads the item out of it.
naab_read(){ [ "$1" = shell ] || { echo 'got'; return; }
    case $2 in list) echo 'json.parse(got)[0]';; value) echo 'json.parse(got)["k"]';; key) echo 'json.parse(got).keys()[0]';;
        nested) echo 'json.parse(got)[0][0]';; numbers) echo 'json.parse(got)[0] + json.parse(got)[1]';; esac; }

program(){ # language route
    local lang=$1 route=$2 places=(list value key nested numbers) i=0 place code
    echo 'use codegen'; echo 'use json'; echo 'main {'
    echo '    let text = "6*7 #{6*7} $((6*7)) $(echo RAN) `echo RAN` {$v} '"'"' \" \\ end"'
    echo '    let as_key = {}'; echo '    as_key[text] = 1'
    while IFS= read -r code; do place=${places[$i]}; i=$((i+1))
        echo '    try {'
        case $place in list) echo '        let v = [text]';; value) echo '        let v = {"k": text}';;
            key) echo '        let v = as_key';; nested) echo '        let v = [[text]]';; numbers) echo '        let v = [1, 2]';; esac
        if [ "$route" = codegen ]; then
            local call=run_with_args; [ "$place" = nested ] && call=run_strict
            echo "        let got = codegen.$call(\"$lang\", '$code', {\"v\": v})[\"output\"]"
        else echo "        let got = <<$lang[v]"; echo "$code"; echo '        >>'; fi
        if [ "$place" = numbers ]; then echo "        print(\"\\n@$place \" + (string($(naab_read $lang $place)) == \"3\"))"
        else echo "        print(\"\\n@$place \" + ($(naab_read $lang $place) == text))"; fi
        echo "    } catch (e) { print(\"\\n@$place raised\") }"
    done < <(reads "$lang")
    echo '}'
}
arms(){ # language route directory [flag]
    local lang=$1 route=$2 dir=$3 out place got; shift 3
    program "$lang" "$route" > "$dir/$lang-$route.naab"
    out=$(cd "$dir" && timeout 90 "$NAAB" "$lang-$route.naab" "$@" 2>&1)
    for place in numbers list value key nested; do
        got=$(grep -aE "^@$place " <<<"$out" | head -1)
        if [ "$got" = "@$place true" ]; then PASS=$((PASS+1)); echo "  PASS [BC-$lang-$route-$place]"
        else FAIL=$((FAIL+1)); echo "  FAIL [BC-$lang-$route-$place] got '${got:-nothing}'"
            [ -n "$got" ] || printf '%s\n' "$out" | grep -v '^\[governance\]' | head -4 | cut -c1-160 | sed 's/^/       -> /'; fi
    done
}
for lang in python javascript ruby php shell; do
    case $lang in php) one='echo 1;';; shell) one='echo 1';; *) one='1';; esac
    printf 'main {\n    let r = <<%s\n%s\n    >>\n    print("\\n@READY " + string(r).trim())\n}\n' "$lang" "$one" > enforce/probe.naab
    if ! grep -qE '^@READY 1$' <<<"$(cd enforce && timeout 60 "$NAAB" probe.naab 2>&1)"; then
        SKIP=$((SKIP+1)); echo "  SKIP [BC-$lang] a $lang block has no value on this machine"; continue
    fi
    arms $lang block enforce; arms $lang codegen enforce; arms $lang tree audit --tree-walk
done
echo; echo "Results: $PASS passed, $FAIL failed, $SKIP skipped"
[ $((PASS+FAIL)) -gt 0 ] || { echo "UNMEASURABLE: no language of the five runs here"; exit 1; }
[ "$FAIL" -eq 0 ]
