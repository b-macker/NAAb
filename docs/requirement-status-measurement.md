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
