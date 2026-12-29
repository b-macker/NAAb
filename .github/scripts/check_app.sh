#!/bin/sh
# Runs codebase_qa as an app, as a person would who has nothing but the file: it
# shows what is in it; it reads the folder it is started in and none other; a
# folder that holds a key is refused before anything is sent. The key it is given
# is none, so no model answers. For a clean container and for a Mac.
#
#   check_app.sh APP
set -u
dir="$(mktemp -d)"; trap 'rm -rf "$dir"' EXIT
cp "$1" "$dir/app" && chmod +x "$dir/app"; app="$dir/app"
failed=0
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
mkdir "$dir/project" "$dir/keyed"
printf 'def add(a, b): return a + b\n' | tee "$dir/project/main.py" > "$dir/keyed/main.py"
printf '{"key": "%s%s"}\n' sk-ant-api03- aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa > "$dir/keyed/config.json"
cd "$dir/project"; unset GEMINI_API_KEY
expect "the app shows what is in it" 5 'codebase_qa.naab' env NAAB_APP_INSPECT=1 "$app"
expect "it carries the licence texts" 5 'licences  *of NAAb' env NAAB_APP_INSPECT=1 "$app"
expect "without a key it names the variable" 1 'GEMINI_API_KEY' "$app"
export GEMINI_API_KEY=not-a-key
expect "it reads the folder it is started in, and says when no model answers" 1 'Loaded 1 file' "$app"
expect "it refuses another folder" 3 'filesystem' "$app" /etc
cd "$dir/keyed"
expect "a folder with a key in it is refused" 3 'no_secrets' "$app"
[ -z "$(ls -A "$dir/project" | grep -v '^main.py$')" ] || { echo "FAILED: it left files behind: $(ls -A "$dir/project")"; failed=1; }
exit $failed
