#!/usr/bin/env bash
# ============================================================
# test_failing_block.sh -- a block whose program fails raises (A348(a))
#
# Go, Rust, Nim, Zig and Ruby blocks that failed gave null, or -- worse -- the
# last line they had printed as their value, and the program went on, exit 0.
# The four compiled executors never looked at the exit status; Ruby's loop
# printed the error and answered as usual. In every other language the same
# failure raises. Each arm runs on both engines.
#
#   FB-<lang>-raise  a block that prints a line and then fails raises, with the
#                    status or the error's text; the line it printed is shown
#                    where the block failed, and once
#   FB-<lang>-ok     CONTROL: the same language, exit 0, gives its value -- so
#                    the arm above is a failing block, not a broken toolchain.
#                    Where it fails the language is UNMEASURABLE here
#   FB-<lang>-next   the next block of the language gets its own value, with
#                    nothing left over from the failed one
#   FB-<lang>-long   a block that writes 24 KB to stderr before it fails: the error
#                    holds the beginning and the end of it and says how much it
#                    left out. Go puts the reason first and a long trace after it;
#                    a message holding the last 2,000 characters alone lost it
#                    (PHP and TypeScript too, since before this suite)
#   FB-R*            Ruby: names a block defined survive its error, and an
#                    error longer than one read of the pipe still raises
#   FB-C*            codegen.run() reports exit_code 1 with the error in stderr
#                    and the printed text in output; run_strict() raises. C4: a
#                    long stderr is in the stderr field, under codegen's own
#                    limit, and none of it in output
#   FB-00            control: the interpreter runs, so UNMEASURABLE below means the
#                    language, not naab-lang
#   FB-J1, FB-P1     an error in a JavaScript block, and what a C++ block printed
#                    before it failed, are shown once
#
# KILL TABLE (observed 2026-12-23; each mutant switched on in one build, this
# suite run against it):
#   go / rust / nim / zig ignores the exit status     FB-go|rust|nim|zig-raise (go: FB-C1 -C2 -C3 too)
#   the marker is not read                            FB-ruby-raise FB-R1 FB-R2
#   stderr is not drained after the sentinel          FB-R2
#   the VM / the tree-walker does not print what the
#     failed block had printed                        FB-*-raise [vm] / [tree-walk]
#   codegen.run leaves it in the buffer               FB-C2
#   C++ keeps text it already printed                 FB-P1
#   JavaScript hands its error text back as output    FB-J1
#   the compiled executors / Ruby's drop it           FB-*-raise, FB-C2 / FB-ruby-raise
#   the error keeps the last 2,000 characters only
#     (as first pushed)                               FB-*-long, FB-C4
#   it keeps one end only, or both without the note   FB-*-long (the end alone: FB-C4 too)
#   it is not bounded                                 FB-*-long
#   the text goes to the block's output as well       FB-C4
# ============================================================
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NAAB="${NAAB:-$SCRIPT_DIR/../../build/naab-lang}"
source "$SCRIPT_DIR/../helpers/trust_setup.sh"
isolate_trust_store
[ -x "$NAAB" ] || { echo "FAIL: $NAAB not built"; exit 1; }
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
cd "$W" || exit 1
PASS=0; FAIL=0; SKIP=0
ok()   { PASS=$((PASS+1)); echo "  PASS: $1"; }
bad()  { FAIL=$((FAIL+1)); echo "  FAIL: $1"; sed 's/^/        /' <<<"${2:-}" | head -12; }
skip() { SKIP=$((SKIP+1)); echo "  UNMEASURABLE: $1"; }
run()  { # FILE ENGINE
    timeout 100 "$NAAB" "$1" --no-governance --timeout 90 $([ "$2" = vm ] || echo --tree-walk) 2>&1 | tr -d '\r'
}

echo 'main { print("PLAIN") }' > plain.naab
if [ "$(run plain.naab vm | tail -1)" = PLAIN ]; then ok "FB-00 control: a program without a block runs"; else bad "FB-00 control: naab-lang runs nothing here" "$(run plain.naab vm)"; fi

declare -A OK_CODE FAIL_CODE WHY
OK_CODE[go]=$'package main\nimport "fmt"\nfunc main() { fmt.Println("value-ok") }'
FAIL_CODE[go]=$'package main\nimport ("fmt"; "os")\nfunc main() {\n  fmt.Println("printed-first")\n  fmt.Fprintln(os.Stderr, "why-it-failed")\n  os.Exit(3)\n}'
WHY[go]='exit code 3'
OK_CODE[rust]=$'fn main() { println!("value-ok"); }'
FAIL_CODE[rust]=$'fn main() {\n  println!("printed-first");\n  let v: Vec<i32> = Vec::new();\n  let i = v.len();\n  if i == 0 { panic!("why-it-failed"); }\n}'
WHY[rust]='exit code 101'
OK_CODE[nim]='echo "value-ok"'
FAIL_CODE[nim]=$'echo "printed-first"\nstderr.writeLine("why-it-failed")\nquit(3)'
WHY[nim]='exit code 3'
OK_CODE[zig]=$'const std = @import("std");\npub fn main() !void {\n  std.debug.print("", .{});\n  _ = try std.posix.write(1, "value-ok\\n");\n}'
FAIL_CODE[zig]=$'const std = @import("std");\npub fn main() !void {\n  _ = try std.posix.write(1, "printed-first\\n");\n  std.debug.print("why-it-failed\\n", .{});\n  std.process.exit(3);\n}'
WHY[zig]='exit code 3'
OK_CODE[ruby]='"value-ok"'
FAIL_CODE[ruby]=$'puts "printed-first"\nraise "why-it-failed"'
WHY[ruby]='RuntimeError'

# Three marks in 24 KB of noise: one first, one in the middle, one last.
declare -A LONG_CODE
LONG_CODE[go]=$'package main\nimport ("fmt"; "os"; "strings")\nfunc noise() { for i := 0; i < 120; i++ { fmt.Fprintln(os.Stderr, strings.Repeat("n", 100)) } }\nfunc main() {\n  fmt.Fprintln(os.Stderr, "why-first"); noise()\n  fmt.Fprintln(os.Stderr, "why-middle"); noise()\n  fmt.Fprintln(os.Stderr, "why-last"); os.Exit(3)\n}'
LONG_CODE[rust]=$'fn noise() { for _ in 0..120 { eprintln!("{}", "n".repeat(100)); } }\nfn main() {\n  eprintln!("why-first"); noise();\n  eprintln!("why-middle"); noise();\n  eprintln!("why-last"); std::process::exit(3);\n}'
LONG_CODE[nim]=$'import strutils\nproc noise() =\n  for i in 0..<120: stderr.writeLine(repeat("n", 100))\nstderr.writeLine("why-first")\nnoise()\nstderr.writeLine("why-middle")\nnoise()\nstderr.writeLine("why-last")\nquit(3)'
LONG_CODE[zig]=$'const std = @import("std");\nfn noise() void { var i: usize = 0; while (i < 120) : (i += 1) std.debug.print("n" ** 100 ++ "\\n", .{}); }\npub fn main() !void {\n  std.debug.print("why-first\\n", .{}); noise();\n  std.debug.print("why-middle\\n", .{}); noise();\n  std.debug.print("why-last\\n", .{}); std.process.exit(3);\n}'
LONG_CODE[php]=$'function noise() { for ($i = 0; $i < 120; $i++) fwrite(STDERR, str_repeat("n", 100) . "\\n"); }\nfwrite(STDERR, "why-first\\n"); noise();\nfwrite(STDERR, "why-middle\\n"); noise();\nfwrite(STDERR, "why-last\\n"); exit(3);'
OK_CODE[php]=$'echo "value-ok\\n";'

long_failure() { # LANG ENGINE DIR
    local l=$1 e=$2 d=$3 out msg
    [ -n "${LONG_CODE[$l]:-}" ] || return 0
    printf 'main {\n  try {\n    let v = <<%s\n%s\n>>\n    print("NO ERROR")\n  } catch (e) { print("RAISED<" + e.message + ">END") }\n}\n' \
        "$l" "${LONG_CODE[$l]}" > "$d/long.naab"
    out="$(run "$d/long.naab" "$e")"
    msg="$(sed -n '/RAISED</,/>END/p' <<<"$out")"
    if grep -q 'why-first' <<<"$msg" && grep -q 'why-last' <<<"$msg" \
       && grep -qE '^ *\.\.\. \([0-9]+ bytes left out\) \.\.\.$' <<<"$msg"; then
        ok "FB-$l-long [$e] the error holds the start and the end, and says what it left out"
    else bad "FB-$l-long [$e] (message ${#msg} characters)" "$(grep -v '^n*$' <<<"$out")"; fi
}

one() { # LANG ENGINE -> results on stdout
    local l=$1 e=$2 d out
    d="$l-$e"; mkdir -p "$d"
    # Every Nim block compiles into one shared cache directory, and two at once
    # give each other's result (A356, open), so each engine's run has its own.
    [ "$l" = nim ] && export XDG_CACHE_HOME="$W/$d/cache"
    printf 'main {\n  let v = <<%s\n%s\n>>\n  print("V=" + v)\n}\n' "$l" "${OK_CODE[$l]}" > "$d/ok.naab"
    out="$(run "$d/ok.naab" "$e")"
    if ! grep -qx 'V=value-ok' <<<"$out"; then
        skip "FB-$l [$e]: a $l block does not run here: $(tail -1 <<<"$out" | cut -c1-120)"; return
    fi
    ok "FB-$l-ok [$e]"
    long_failure "$l" "$e" "$d"
    [ -n "${FAIL_CODE[$l]:-}" ] || return 0   # php: its short failure always raised
    printf 'main {\n  try {\n    let v = <<%s\n%s\n>>\n    print("NO ERROR, V=", v)\n  } catch (e) { print("RAISED<" + e.message + ">") }\n  let n = <<%s\n%s\n>>\n  print("NEXT=" + n)\n}\n' \
        "$l" "${FAIL_CODE[$l]}" "$l" "${OK_CODE[$l]}" > "$d/fail.naab"
    out="$(run "$d/fail.naab" "$e")"
    local printed; printed=$(grep -cx 'printed-first' <<<"$out")
    if grep -q 'RAISED<' <<<"$out" && ! grep -q 'NO ERROR' <<<"$out" && grep -q "${WHY[$l]}" <<<"$out" \
       && grep -q 'why-it-failed' <<<"$out" && [ "$printed" -eq 1 ] \
       && [ "$(grep -nx 'printed-first' <<<"$out" | cut -d: -f1)" -lt "$(grep -n 'RAISED<' <<<"$out" | cut -d: -f1)" ]; then
        ok "FB-$l-raise [$e]"
    else bad "FB-$l-raise [$e] (printed-first x$printed)" "$out"; fi
    if grep -qx 'NEXT=value-ok' <<<"$out"; then ok "FB-$l-next [$e]"; else bad "FB-$l-next [$e]" "$out"; fi
}

echo "=== a failing block, both engines ==="
LANGS="go rust nim zig ruby php"
for l in $LANGS; do for e in vm tree-walk; do one "$l" "$e" > "r-$l-$e.txt" 2>&1 & done; wait; done
for l in $LANGS; do for e in vm tree-walk; do
    cat "r-$l-$e.txt"
    PASS=$((PASS + $(grep -c '^  PASS:' "r-$l-$e.txt"))); FAIL=$((FAIL + $(grep -c '^  FAIL:' "r-$l-$e.txt")))
    SKIP=$((SKIP + $(grep -c '^  UNMEASURABLE:' "r-$l-$e.txt")))
done; done

echo "=== Ruby's kept process ==="
if grep -q 'PASS: FB-ruby-ok \[vm\]' r-ruby-vm.txt; then
    cat > keep.naab <<'E'
main {
  let a = <<ruby
$kept = 41
"set"
>>
  try { let b = <<ruby
raise "x"
>>
  } catch (e) { print("RAISED") }
  let c = <<ruby
$kept + 1
>>
  print("C=" + string(c))
}
E
    out="$(run keep.naab vm)"
    if grep -qx RAISED <<<"$out" && grep -qx 'C=42' <<<"$out"; then ok "FB-R1 what an earlier block defined survives the error"; else bad "FB-R1" "$out"; fi
    # 40 KB of warnings before the error: several reads of the pipe.
    cat > long.naab <<'E'
main {
  try { let b = <<ruby
400.times { |i| $stderr.puts("w" * 100) }
raise "at-the-end"
>>
    print("NO ERROR")
  } catch (e) { print("RAISED<" + e.message + ">") }
  let c = <<ruby
"clean"
>>
  print("C=" + c)
}
E
    out="$(run long.naab vm)"
    if grep -q 'RAISED<.*at-the-end' <<<"$out" && grep -qx 'C=clean' <<<"$out"; then ok "FB-R2 an error after 40 KB of stderr raises, in its own block"
    else bad "FB-R2" "$(grep -v '^w*$' <<<"$out")"; fi
else skip "FB-R1, FB-R2: no ruby here"; fi

echo "=== codegen.run ==="
CG=""; for l in go rust nim zig ruby; do grep -q "PASS: FB-$l-ok \[vm\]" "r-$l-vm.txt" && { CG=$l; break; }; done
if [ -z "$CG" ]; then skip "FB-C1..C3: none of the five languages runs here"; else
    mkdir -p cg; printf '%s' "${FAIL_CODE[$CG]}" > cg/fail.txt; printf '%s' "${OK_CODE[$CG]}" > cg/ok.txt
    printf '%s' "${LONG_CODE[$CG]:-}" > cg/long.txt
    echo '{"mode": "enforce", "security": {"sandbox_level": "elevated"}, "codegen": {"enabled": true}, "capabilities": {"filesystem": {"mode": "read"}}}' > cg/govern.json
    cat > cg/cg.naab <<E
use codegen
use file
main {
  let bad = codegen.run("$CG", file.read("fail.txt"))
  print("EXIT=" + string(bad.exit_code))
  print("ERR=" + string((bad.get("stderr") ?? "").contains("why-it-failed")))
  print("OUT=" + string(bad.output.contains("printed-first")))
  let long = codegen.run("$CG", file.read("long.txt"))
  let le = long.get("stderr") ?? ""
  print("LONG=" + string(le.contains("why-first")) + string(len(le) < 2200) + string(long.output.contains("why-")))
  let good = codegen.run("$CG", file.read("ok.txt"))
  print("GOOD=" + string(good.exit_code) + ":" + good.output)
  try { codegen.run_strict("$CG", file.read("fail.txt"), {}) print("STRICT RAN") } catch (e) { print("STRICT RAISED") }
}
E
    out="$(cd cg && timeout 100 "$NAAB" cg.naab --timeout 90 2>&1 | tr -d '\r')"
    if ! grep -q '^GOOD=0:' <<<"$out"; then skip "FB-C*: codegen.run of $CG does not work under this config: $(tail -3 <<<"$out")"; else
        if grep -qx 'EXIT=1' <<<"$out" && grep -qx 'ERR=true' <<<"$out"; then ok "FB-C1 exit_code 1, the error in stderr ($CG)"; else bad "FB-C1" "$out"; fi
        if grep -qx 'OUT=true' <<<"$out" && grep -qx 'GOOD=0:value-ok' <<<"$out"; then ok "FB-C2 what it printed is its own output, not the next call's"; else bad "FB-C2" "$out"; fi
        if [ -z "${LONG_CODE[$CG]:-}" ]; then skip "FB-C4: no long failure for $CG"
        elif grep -qx 'LONG=truetruefalse' <<<"$out"; then ok "FB-C4 a long failure: its start in stderr, cut by codegen's limit, none of it in output"; else bad "FB-C4" "$(grep '^LONG' <<<"$out")"; fi
        if grep -qx 'STRICT RAISED' <<<"$out"; then ok "FB-C3 run_strict raises"; else bad "FB-C3" "$out"; fi
    fi
fi

printf 'main { try { let v = <<javascript\nthrow new Error("js-boom")\n>>\n } catch (e) { print("RAISED") } }\n' > js.naab
out="$(run js.naab vm)"; n=$(grep -c 'js-boom' <<<"$out")
if ! grep -qx RAISED <<<"$out"; then skip "FB-J1: no JavaScript here"
elif [ "$n" -eq 1 ]; then ok "FB-J1 the error's text is printed once"; else bad "FB-J1 printed $n times" "$out"; fi

printf 'main { try { <<cpp\nstd::cout << "printed-first" << std::endl;\nstd::exit(3); std::cout << "";\n>>\n } catch (e) { print("RAISED") } }\n' > cpp.naab
out="$(run cpp.naab vm)"; n=$(grep -cx 'printed-first' <<<"$out")
if ! grep -qx RAISED <<<"$out" || [ "$n" -eq 0 ]; then skip "FB-P1: no C++ block ran here: $(tail -1 <<<"$out" | cut -c1-120)"
elif [ "$n" -eq 1 ]; then ok "FB-P1 a C++ block's text is printed once"; else bad "FB-P1 printed $n times" "$out"; fi

echo ""
echo "Results: $PASS passed, $FAIL failed, $SKIP unmeasurable"
[ "$FAIL" -eq 0 ]
