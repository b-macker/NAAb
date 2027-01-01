# Writing instructions NAAb can turn into rules

A project's instruction files (`CLAUDE.md`, `AGENTS.md`, `GEMINI.md`,
`.cursorrules`, `.github/copilot-instructions.md`) are written for a coding
assistant. With `project_context` on, NAAb also reads them, and a few kinds of
line become rules that a governed run enforces. This page says which lines
those are, how to word them, and what to do with the rest.

Every example in the table at the end is checked against the reader by
`tests/governance_v4/test_rule_writing_page.sh`. If the reader changes and an
example stops behaving as the table says, that suite fails.

## Turning it on, and checking what happened

```json
{"project_context": {"enabled": true}}
```

Then ask what each line became:

```bash
naab-gov context file:CLAUDE.md
```

Each line gets one of these statuses:

- **enforced**: a check refuses what the line names, everywhere the line means.
- **partial**: a rule was written, but it covers less than the line. A ban
  refuses the name as written in code, not a call put together at run time.
  A blocked language can still be started from a shell block while shell is
  enabled.
- **advisory**: a preference. It changes the language-choice score and
  refuses nothing.
- **not enforced**: NAAb recognised the line but has no check for it. This is
  the case for indentation, function length and line length.
- **not recognised**: the line reads like a requirement, but NAAb found no rule
  in it. `naab-gov context` lists it, explains why when it can, and may
  suggest a setting (see below).

A file that wrote a rule is read-only to the governed program. Otherwise a
program could rewrite the file and drop its own rule for the next run.

## Lines that become rules

**Blocking a language.** Write `Never use ruby` or `Don't use ruby`, with
nothing after the language name. Ruby blocks are then refused
(`languages.blocked`). The rule is partial while shell is enabled, and
enforced once `capabilities.shell.enabled` is false. Lines that only express
a preference stay preferences: `Avoid ruby`, a qualified line such as
`Never use ruby for scripts`, and a line about one part of the project
(`Cloudflare Workers: never use ruby`).

**Banning a function or an import.** Write the name as code: as a call
(`eval()`), a dotted name (`os.getenv`), or in backticks (`` `pickle` ``). A
plain word such as `Never use pickle` writes no ban, because most bans read
from prose turned out to be ordinary words from the sentence. A ban is also
written only when the line is an instruction:

- **The "never" must open its clause.** That means the start of the line,
  after a full stop, colon, comma or dash, or after words that address the
  reader ("we", "you", "please"). A sentence that describes code, such as
  ``These helpers never call `reset()`.``, writes nothing.
- **The line must apply to the whole project.** A line about one part of
  it, such as ``Cloudflare Workers: never import `fs`.`` or
  ``In tests, never call `sleep()`.``, writes nothing, because a ban refuses
  the name everywhere. A topic label is not a part of the project:
  ``Security: never use `eval`.`` is still a ban.
- **The name must be a function or module, not a command-line tool or a
  description of a kind of thing.** ``Never use `pip`; use `uv`.`` is about
  a command, and ``Never use `path` dependencies.`` describes a kind of
  dependency. Neither writes a ban. A code word after the name keeps the
  ban: ``Never use `print` statements.``

## Lines that are read but not enforced

Indentation (`Use 4 spaces for indentation.`), function length
(`Keep functions under 40 lines.`) and line length
(`Keep lines under 100 characters.`) are recognised. No check reads them, so
they report as not enforced.

## Everything else

Most requirements in instruction files are not shaped like any of the lines
above. A measurement of published files found about 98% of them matched no
pattern (`docs/requirement-status-measurement.md`). NAAb lists them so they do
not vanish. When the governing setting lives in `govern.json`, write it there.

For some of these lines, `naab-gov context` names the closest setting as a
**hint**. Examples:

- `The code must never make network calls.` points to
  `capabilities.network.enabled`.
- ``Never read `secrets.json`.`` points to
  `capabilities.filesystem.blocked_paths`.

Name files and folders in such a line. Lists in `govern.json` take names, not
patterns: for `secrets/*` the hint is `secrets/`, and for `*.env` or `$HOME/.ssh` it can
only tell you to name each file.

A hint is never protection. Its "protected now" answer stays "no". The hint
comes from matching words, so it can be wrong. What the edit would do is
measured, not assumed: `naab-gov diff` compares `govern.json` with an edited
copy, and the report states whether the edit refuses more requests, changes
nothing, or **loosens** something. For example, adding a path to an
allowlist that already holds other paths widens it. A line about part of
the project also carries a note that the setting applies to the whole
project. Nothing is written in the project.

A line about files the coding assistant must not change, such as
``Never edit `uv.lock` by hand.``, is protected by
`naab-gov patch-check` once the path is listed in
`patch_check.protected_paths`. `naab-gov context` proposes that edit and
measures what it weakens.

## Examples

The `Becomes` column means: *ban* (a `banned_functions` entry), *ban
import* (a `banned_imports` entry), *block language*, *preference*, *style*,
*listed* (not recognised) or *not listed*. The `Points to` column is the
setting `naab-gov context` names, as a hint or as the patch-check proposal.

<!-- pinned-examples:start -->
| Line | Becomes | Status | Points to |
|---|---|---|---|
| `` Never use ruby `` | block language | partial | - |
| `` Avoid ruby `` | preference | advisory | - |
| `` Never use ruby for scripts `` | preference | advisory | - |
| `` Cloudflare Workers: never use ruby `` | preference | advisory | - |
| `` Never call `eval()`. `` | ban | partial | - |
| `` We never use `os.getenv()`. `` | ban | partial | - |
| `` Never import `pickle`. `` | ban import | partial | - |
| `` Security: never use `eval`. `` | ban | partial | - |
| `` Never use `print` statements. `` | ban | partial | - |
| `` Never use pickle `` | listed | not_recognised | - |
| `` These helpers never call `reset()`. `` | listed | not_recognised | - |
| `` Cloudflare Workers: never import `fs`. `` | listed | not_recognised | - |
| `` In tests, never call `sleep()`. `` | listed | not_recognised | - |
| `` Never use `pip`; use `uv`. `` | listed | not_recognised | - |
| `` Never use `path` dependencies. `` | listed | not_recognised | - |
| `` Use 4 spaces for indentation. `` | style | not_enforced | - |
| `` Keep functions under 40 lines. `` | style | not_enforced | - |
| `` Keep lines under 100 characters. `` | style | not_enforced | - |
| `` The code must never make network calls. `` | listed | not_recognised | capabilities.network.enabled |
| `` Only read files in ./data. `` | listed | not_recognised | capabilities.filesystem.allowed_paths |
| `` Never read `secrets.json`. `` | listed | not_recognised | capabilities.filesystem.blocked_paths |
| `` Never read `secrets/*.env`. `` | listed | not_recognised | capabilities.filesystem.blocked_paths |
| `` Never hardcode API keys in the code. `` | listed | not_recognised | code_quality.no_secrets |
| `` Never edit `uv.lock` by hand. `` | listed | not_recognised | patch_check.protected_paths |
| `` Tests should pass before merging. `` | listed | not_recognised | - |
| `` This module only parses headers. `` | not listed | - | - |
<!-- pinned-examples:end -->

Each line is checked alone, in a project whose `govern.json` is
`{"mode": "enforce", "project_context": {"enabled": true}}` with shell
enabled (the default). The statuses differ elsewhere: under `mode: "audit"` a
partial rule reads advisory, and with shell disabled a blocked language reads
enforced.
