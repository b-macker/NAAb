# What NAAb does with real instruction files

Measured 2026-12-13 on the branch that added requirement statuses (A301-A308),
before deciding whether to widen `project_context`'s reader (the owner's rule of
2026-12-13: measure real policy documents before investing further). Counts
only. The files belong to their authors; they were fetched to a scratch
directory and are not in this repository (the same rule as the Semgrep cases).

Tier: every count is **observed** with `tools/requirement_status/measure.py`,
except where a line says **authored** (my own hand classification). Which lines
count as requirements is a screened word test (`looksLikeRequirement()`), so the
"not recognised" counts are leads, not verdicts on any document.

## The sample

| Source | How chosen | Distinct instruction files |
|---|---|---|
| npm | 1,500 packages from 15 fixed registry searches, ranked by popularity (the queries are printed in every report) | 23: AGENTS.md 17, CLAUDE.md 6 |
| PyPI | 6,000 projects drawn at random (seed 20261213) from the 966,106 in the simple index; of those, the 1,971 whose newest sdist was uploaded in 2026 | 117: CLAUDE.md 57, AGENTS.md 46, copilot-instructions.md 8, GEMINI.md 4, .cursorrules 2 |

140 files in all. The npm half is small: about 1.5% of popular npm packages ship
an instruction file, because most publish a file list. PyPI sdists usually
carry every file the project tracks, so they gave five times as many files from
a sample four times as large.

What this sample is not: projects whose instruction files are not published in
a package, private policy documents, and anything written for a compliance
reader rather than a coding agent. The comparison that prompted this asked for
the policy owners' own examples; none were available.

## The kinds of file

| Kind | Files | Read by the reader today |
|---|---|---|
| CLAUDE.md | 63 | yes |
| AGENTS.md | 63 | yes, since A307 (was **no**) |
| copilot-instructions.md | 8 | yes |
| GEMINI.md | 4 | yes, since A307 (only lower-case `gemini.md` was) |
| .cursorrules | 2 | yes |

At first 67 of the 140 files (48%) were of a kind the reader never opened, so
none of their requirements got any status at all. Since A307 (2026-12-14) every
kind in the sample is read.

## What the requirements became

Each file was placed in a scratch project as CLAUDE.md, so every file is read
the same way (this measures the reader, not which names it looks for), with
`project_context` on, and `naab-gov context file:CLAUDE.md --json` gave each
line's status.

| | npm | PyPI | Both |
|---|---|---|---|
| requirement-shaped lines | 235 | 853 | 1,088 |
| not recognised | 229 | 835 | 1,064 (97.8%) |
| partial (a ban written) | 6 | 16 | 22 |
| advisory | 0 | 1 | 1 |
| not enforced | 0 | 1 | 1 |
| enforced | 0 | 0 | 0 |
| files with any requirement line | 17 of 23 | 93 of 117 | 110 of 140 |
| files with a rule that refuses | 6 | 14 | 20 |

**The rules written are mostly misreads (A308).** Of the 22 bans, 2 match what
their sentence meant (`os.getenv()` and an import of `numba`); the other 20 ban
an ordinary word taken from prose -- `the`, `it`, `async`, `from`, `real`,
`silent` (**authored**: my reading of each source line). Such a ban refuses any
code that contains the word as a name. Master's reader writes 41 bans from the
same files: the 19 this branch no longer writes all came from a sentence's
closing period read as part of a name ("No cron." banned an import named
`cron.`). Two changes in this branch would have added misreads and were cut
back after this measurement: reading every item of a list the sentence runs on
past (now only items written as calls), and "avoid using X" (now a language or
a call only).

## The lines nothing read

The shapes of the 1,064 lines no pattern read (a line can have several):

| Shape | Lines |
|---|---|
| contains code in backticks | 529 |
| about commits, git, branches or pushes | 155 |
| about tests | 113 |
| names a language | 70 |
| has a call written `name()` | 61 |
| none of these | 406 |

Most of these ask for process -- how to commit, test, document or name things
-- which no check on a running program can enforce. The largest shape a reader
could use is code in backticks (half the lines), and the lines it would read
there would need the same care as the bans above.

## What this says about investing further

- The reader turns almost none of what real instruction files ask into a rule
  (0 enforced, 22 partial out of 1,088), and most of what it does turn into a
  rule is wrong. Widening its grammar now would mostly add misreads.
- The status report is what this branch adds that holds up on real files: it
  says, line by line, that a requirement is not enforced, instead of saying
  "applied".
- Two decisions were the owner's, A308 first: whether the reader should keep
  writing bans from plain words (A308), and whether to read AGENTS.md and
  GEMINI.md (A307). Both were decided on 2026-12-13; the section below
  measures the result.

## After the owner's decisions (2026-12-14)

A308 (the owner's decision of 2026-12-13): a ban is written only for a name the
line shows as code -- a call, a dotted name or a code span -- and the name
reader now reads a name inside backticks. The same 140 files, measured again
with that build (observed; the tool places every file as CLAUDE.md, so A307's
file names do not enter these counts):

| | Before | After |
|---|---|---|
| Bans written | 22 | 17 |
| Bans that match their sentence (authored: my reading of each line) | 2 | 9 |
| Files with a rule that refuses something | 20 | 14 |
| Requirement-shaped lines not recognised | 1,064 | 1,072 |

The 8 bans left that do not match their sentence are a code span in a sentence
that describes code (a function the project "never calls", stated as a fact),
a code span that is not a function (a word in backticks naming a kind of
dependency), and the "no `x.y`" pattern reading a dotted name in passing.
Narrowing those is a further decision; the counts are here so it can be made
on them.

## Who a written line governs, and the instruction rule (2026-12-14)

The owner asked to measure before building more of the reader. The same 140
files, counts only (observed unless marked):

**Requirement strength words.** RFC 2119 / 8174 capitals are rare: 23 lines in
11 files (MUST 21, SHOULD 2, OPTIONAL 1) out of 11,244 prose lines. What
authors write is lower-case "must"/"should" (377 lines) and capital NEVER,
ALWAYS and DO NOT (58 lines). So the strength a line asks for is read from all
of them: never / must not / do not / must / always = hard, avoid / should not /
should = advisory (`askedStrength()` in `naab-gov context`). On the lines the
reader keeps: 1,042 ask hard, 40 advisory, 7 neither.

**Shapes for settings NAAb already enforces.** A probe for paths, hosts,
environment variables and shell over the same lines matched 36 (paths 19,
specific commands 16, an environment variable 1, hosts, network off and shell
off none). Labelled by hand (authored), 19 were real instructions and all 19
were about the coding assistant's own actions -- don't edit `uv.lock`, never
commit `.env`, never run `git push` -- and none about what a program does when
it runs; 17 were misreads. An outside parser (spaCy 3.8.21 with
en_core_web_sm 3.8.0, both MIT, run offline in a scratch environment, never
part of NAAb) found an imperative in all 19 real ones and in 10 of the 17
misreads (real sentences with the wrong kind of object). So no runtime path,
host, environment or shell shape was built: in this sample it would only have
written wrong rules. The coding assistant's file edits map to
`naab-gov patch-check` instead, as a suggestion (below).

**The instruction rule (A316).** A "never / don't / do not ..." writes a rule
only when it opens its clause. Bans written: 17 -> 13; all 9 real ones kept, 4
descriptions dropped ("these sections never call `x()`", "(no `x.y`
inheritance)", two lines naming code in passing). The 4 misreads left read as
instructions (a scoped "Cloudflare Workers: do NOT import", `pip`, `path`).
Requirement-shaped lines not recognised: 1,072 -> 1,074.

**The six questions (A317).** `naab-gov context file:NAME` now says, per
line, who it governs, what it asks, which mechanism applies, whether it is
protected, the edit that would protect it, and what that edit weakens (run
through `naab-gov diff` on scratch copies). Over the 140 files:

| Who the line governs (word lists) | Lines |
|---|---|
| undetermined (incl. lines that read as descriptions) | 597 |
| the coding assistant | 306 |
| the running program | 140 |
| an external workflow | 33 |
| AI agents | 13 |

| Protected now | Lines |
|---|---|
| no | 772 |
| not by NAAb (the assistant's or the workflow's own settings) | 295 |
| partly | 13 |
| yes (tests under the paths patch-check holds) | 8 |
| advisory only | 1 |

36 lines got a proposal (each adding one path to
`patch_check.protected_paths`), and `naab-gov diff` judged every one to loosen
nothing. Precision of "who it governs", hand-checked on 8 sampled lines per
subject (authored, third seeded sample after two rounds of fixes): running
program 8/8, coding assistant 5/8, external workflow about 4-5/8, AI agents
about 3-4/8. The first round placed most lines naming "agents" under AI agents;
in these files "agent" nearly always means the coding assistant itself, so AI
agents now need a cue about a model a program runs (LLM, prompt, tool call).
Most remaining errors are descriptions that slip past the instruction test. A
wrong label can only say "not protected" or "not by NAAb", never claim a
protection that does not exist.

## Re-measured 2026-12-16: the requirement reader (A318, A319)

The 140 files above could not be fetched again: the npm searches return
different packages over time, and the PyPI sample draws from an index that has
grown. So master and the branch were measured on one fresh corpus, fetched once
the same way (`fetch --limit 1500`, `fetch-pypi --limit 6000 --seed 20261213
--since 2026-01-01`). It has 124 distinct files: npm 24 and PyPI 100. One file,
holding the scoped Cloudflare line, appears in both samples. Counts are
**observed** with `measure.py`, except where a line says **authored**.

| | master `be2a5a01` | this branch |
|---|---|---|
| bans written | 6 | 4 |
| files with a refusing rule | 5 | 4 |
| lines listed as not recognised | 925 | 1,268 |
| files with any requirement line | 101 | 105 |
| style lines (not enforced) | 0 | 9 |
| bans not written, by reason | -- | scoped: 1 line (two names) |
| settings `naab-gov context` points to | (proposals only) | hints: no_secrets 4, network 2, shell 1, no_pii 1; proposals: 36 |

- **The bans.** The 2 dropped bans both came from the scoped Cloudflare line.
  Of the 4 left, 3 match their sentence (`eval()`, the `os.remove` list,
  "never call `httpx` directly"). The fourth is qualified by a purpose: "do not
  use `importlib.resources` to expose skills from the package" (authored).
  A308's rule still reads the first item of a qualified list.
- **The newly listed lines.** 343 lines are new. Of a seeded random 40 (seed
  20261216), 34 read as requirements and 6 as descriptions or a table header
  (authored). The weak words count only in a line that reads as an
  instruction. A description using them, such as "this module only parses",
  is not listed.
- **The hints.** There are 8. Six name the setting the line is about. The
  other 2 name it for lines about the test suite ("in unit tests"), and both
  carry the scope note (authored). A first version gave 28 hints, of which 3
  were right (authored). Its errors came from words matched anywhere in a long
  line, and from dotted code names such as `JSON.parse` read as file paths.
  Each shape now needs the forbidding word to govern the object in the same
  clause, and a path must be a real path or file name.
- **The style lines.** All 9 are line-length settings stated by a linter
  sentence or a flake8 command. A first version also read a commit subject's
  length ("Keep the subject line under 72 characters") and lost a
  "pre-commit" line. Both are fixed.

Blind spots: the precision figures come from one reader's hand-check on small
samples (authored). The hint shapes and scope words are word lists (screened).
A line placed with the coding assistant, a workflow or AI agents gets no hint,
by design. A320 records three gaps measured here and not fixed.

## Reproduce

```bash
python3 tools/requirement_status/measure.py fetch      DIR_OUTSIDE_THE_REPO --limit 1500
python3 tools/requirement_status/measure.py fetch-pypi DIR2 --limit 6000 --seed 20261213 --since 2026-01-01
python3 tools/requirement_status/measure.py measure    DIR  --gov build/naab-gov --json
```

`measure` plants a control file first ("Never use ruby" and "Always run the
tests."): unless it reads one blocked language and one line not recognised, the
report is UNMEASURABLE (exit 2). The packages a registry returns change over
time, so a later fetch gives a different sample.
