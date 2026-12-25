#!/usr/bin/env bash
# python_embedded.sh -- do <<python>> blocks run INSIDE naab-lang here?
#
# NAAb loads the machine's own Python when it starts (naab/python_api.h). Where
# there is none to load -- every Windows build, a Linux python3 without its
# shared library -- a block runs through python3 and returns the same value,
# but it is a separate process: the audit hook, the import and socket policy
# and the scrubbed os.environ are not there. An arm that measures one of those
# is UNMEASURABLE on such a machine; an arm that only needs a block's value is
# not, and must not ask.
#
#   python_embedded "$NAAB" || skip ...
#
# naab-lang version prints the answer and, when it is no, the reason.
python_embedded() {
    grep -q '^Python blocks: inside NAAb' <<<"$("$1" version 2>/dev/null)"
}
