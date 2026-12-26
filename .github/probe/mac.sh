#!/usr/bin/env bash
# Probe (not merged). mac.sh DIR: DIR/naab-lang is the packed download's binary.
set -u
PROBE="$(cd "$(dirname "$0")" && pwd)"; cd "$1"
say() { echo "RESULT mac | $1 | $2"; }
printf 'main { print("APP_OK") }\n' > h.naab
runit() { local out rc; out="$(./"$1" --no-governance h.naab 2>&1)"; rc=$?; if grep -q '^APP_OK$' <<<"$out"; then echo "runs"; else echo "does NOT run (exit $rc: $(tr '\n' ' ' <<<"$out" | cut -c1-120))"; fi; }
sig() { codesign --verify --strict "$1" 2>&1 | tr '\n' ' ' | cut -c1-140; [ "${PIPESTATUS[0]}" = 0 ] && echo "valid"; }
has() { if python3 - "$1" pay <<'P'
import sys
sys.exit(0 if open(sys.argv[2],"rb").read() in open(sys.argv[1],"rb").read() else 1)
P
then echo "data intact"; else echo "data LOST"; fi; }
head -c 200000 /dev/urandom > pay
sw_vers | tr '\n' ' '; echo; spctl --status
say "control: the download itself" "$(runit naab-lang); signature $(sig naab-lang)"
python3 "$PROBE/macho_pack.py" naab-lang a1 pay append; chmod +x a1
say "data added after the signature" "$(runit a1); signature $(sig a1); $(has a1)"
cp naab-lang bare; codesign --remove-signature bare
say "signature removed, nothing else" "$(runit bare)"
python3 "$PROBE/macho_pack.py" bare a2 pay append; chmod +x a2; echo "sign a2: $(codesign -s - a2 2>&1)"
say "data added, then signed" "$(runit a2); signature $(sig a2); $(has a2)"
python3 "$PROBE/macho_pack.py" bare a3 pay linkedit; chmod +x a3; echo "sign a3: $(codesign -s - a3 2>&1)"
say "data covered by __LINKEDIT, then signed" "$(runit a3); signature $(sig a3); $(has a3)"
python3 "$PROBE/macho_pack.py" naab-lang p1 pay patch; chmod +x p1
say "one byte changed inside, not signed again" "$(runit p1); signature $(sig p1)"
cp p1 p2; echo "sign p2: $(codesign -f -s - p2 2>&1)"
say "one byte changed inside, signed again" "$(runit p2); signature $(sig p2); shows the change: $(./p2 version 2>&1 | grep -c Blocc)"
for f in naab-lang a3; do cp "$f" "q_$f"; xattr -w com.apple.quarantine "0083;00000000;Safari;" "q_$f"
  say "$f marked as downloaded from the web" "$(runit "q_$f"); Gatekeeper: $(spctl --assess --type execute -v "q_$f" 2>&1 | tr '\n' ' ' | cut -c1-120)"; done
cp /bin/ls q_ls; xattr -w com.apple.quarantine "0083;00000000;Safari;" q_ls
say "control: Apple's own ls, same mark" "Gatekeeper: $(spctl --assess --type execute -v q_ls 2>&1 | tr '\n' ' ' | cut -c1-120)"
ls -l naab-lang a3 | awk '{print "size",$5,$NF}'
