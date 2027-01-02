<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/koban-logo-dark.svg">
  <img src="assets/koban-logo-light.svg" alt="Koban" height="56">
</picture>

# Kobans: one-file apps

A **koban** is one file that holds NAAb, your program, the modules it imports and its `govern.json`. `naab-lang build` makes one. Whoever gets the file runs it; they install nothing, and the program runs under the rules you wrote.

The name is the word for Japan's small neighborhood police stations, often called police boxes in English: a little box with its own police inside. This page says "app" for the same thing.

```bash
naab-lang build codebase_qa.naab -o codebase_qa
./codebase_qa ./my-project
```

On Linux, Windows and Macs with Apple's chips. An app runs on the kind of system and processor it was made on, and needs the same system libraries as the `naab-lang` that made it. Make it with a `portable` download and it needs none, on Linux systems from 2022 on and on 64-bit Windows 10 and 11 ([INSTALL.md](../INSTALL.md)). An app made on a Mac with the download needs macOS 15 or newer and nothing else. On Windows `build` adds `.exe` to the name.

## Try one

[`examples/codebase_qa`](../examples/codebase_qa) answers questions about the source files of a folder, with a Gemini model. It is on the release page as an app, from 2.0.5 on:

```bash
curl -LO https://github.com/b-macker/NAAb/releases/latest/download/codebase_qa-linux-x86_64
chmod +x codebase_qa-linux-x86_64
NAAB_APP_INSPECT=1 ./codebase_qa-linux-x86_64     # what is in it and what it may do
export GEMINI_API_KEY=...                         # yours, from Google AI Studio
cd ~/my-project && ~/Downloads/codebase_qa-linux-x86_64
```

On Windows, in PowerShell:

```powershell
curl.exe -LO https://github.com/b-macker/NAAb/releases/latest/download/codebase_qa-windows-x86_64.exe
$app = Resolve-Path codebase_qa-windows-x86_64.exe
$env:NAAB_APP_INSPECT=1; & $app; $env:NAAB_APP_INSPECT=''   # what is in it and what it may do
$env:GEMINI_API_KEY='...'                                   # yours, from Google AI Studio
cd ~\my-project; & $app
```

Start it from a terminal: a window opened by a double click closes when the app ends. Windows may warn about a program it has not seen before, because NAAb's releases have no certificate from Microsoft's program. Compare the file with its `.sha256` on the release page (`Get-FileHash $app`).

On a Mac:

```bash
curl -LO https://github.com/b-macker/NAAb/releases/latest/download/codebase_qa-macos-arm64
chmod +x codebase_qa-macos-arm64
NAAB_APP_INSPECT=1 ./codebase_qa-macos-arm64      # what is in it and what it may do
export GEMINI_API_KEY=...                         # yours, from Google AI Studio
cd ~/my-project && ~/Downloads/codebase_qa-macos-arm64
```

An app downloaded with a browser is one macOS does not know, because NAAb has no membership in Apple's developer program: it says so and does not open it. If you trust the file, open System Settings, Privacy & Security, scroll down to it and choose **Open Anyway**, then start it again. A file fetched with `curl`, as above, is not marked as downloaded. (GitHub's own Macs run the app before each release; opening it on an ordinary Mac has not been tried yet.)

It sends up to 20 files and 40,000 characters of that folder to Google, and says which files it cut short or left out. A file or folder whose name starts with a dot is never sent, and folders more than three levels down are not looked into; it says how many of each. When one model is busy it asks another and says which one answered, and it ends with exit 1 if none answers. `--help` shows how to start it. Its rules let it read that folder and no other, write nothing, and connect directly to Google (ignoring launch-time proxy/CA variables via `ignore_operator_proxy: true`). They refuse the run when one of those files holds something that looks like a key or a password. A question or an answer that holds one, even as an example, is held back: the app says so and the session goes on. When answer after answer is held back, one of your files may tell the model to write such a line. Each line of an answer starts with `|`, so that an answer cannot pass for a message of the app, whatever a file told the model to write. In a narrow window the rest of a long line stands below it without the mark. What the app may not read is skipped, and it says which ones: a link that leads out of the folder or nowhere, a file with a second name somewhere (a hard link, `reject_hardlinks: true`), and what [your own rules](#give-an-app-stricter-rules) block. A link to a file inside the folder is followed.

## What goes in

- The program and every NAAb module it imports, however deep. The imports are settled when you build: the app never loads a module from the machine it runs on.
- `govern.json`, and every file it `extends`.
- The files your program reads, when `govern.json` lists them: [Files your program reads](#files-your-program-reads).
- `naab-licenses.txt`, the licence texts of NAAb and the software in it, which whoever gets a copy is owed. The downloads hold it beside `naab-lang`; `build` says so when it is not there.
- Nothing else. A data file that is not listed, or a script a block runs, is not packed. `build` prints what it packed, and what the program needs from the machine (Python, for example).

Building the same project twice gives the same bytes, wherever the folder is. In a signed app only the signature differs, for it holds the time.

## Files your program reads

List them in `govern.json`: files, or whole folders.

```json
{
  "mode": "enforce",
  "app": { "files": ["data/prices.csv", "prompts/"] }
}
```

The program reads them by the same names in the app as in its folder, `file.read("data/prices.csv")` for example, wherever the app is started.

- **They are read only.** The program can read, list and copy them, and cannot change, move or delete them. That holds in the project's folder too, so you meet a refusal (`app.files`) before your users do. A Python block is held to it as well; a shell block of the project is where Linux confines it ([Limits](GOVERNANCE-LIMITS.md)).
- **The app's own file wins.** If the folder where the app is started has a file of the same name, that file is left alone and not read. A folder you list is the app's whole: what else lies in a folder of that name there, the program does not see. A file it writes beside a packed one goes into the user's folder.
- **Only NAAb's own functions see them:** those of `file`, `io`, `csv` and `path`, and `env.load_dotenv`. Nothing is unpacked, so a Python block, a shell block or a program your app starts finds the user's file of that name, or none. Read the file in NAAb and give the text to the block: `<<python[text] ... >>`. A Python block that tries to open one is refused and told so.
- **Your rules still decide** what the program may read. `build` stops when they do not let it read a listed file.
- **Hidden files stay out** of a listed folder (`.env`, `.git`), and `build` names them. To pack one, list it by name.

`build` also stops for a name that is not there, a link, a file that holds a key or a password, a file of the rules, a file NAAb writes its record to, and more than 100 MB in all. The app reads itself whole each time it starts: with 96 MB of files that took 0.8 to 1.2 seconds and 300 MB of memory on a 4-core machine, and 0.09 seconds without them.

List them in the project's own `govern.json`. In a file it `extends`, `app.files` makes them read only and packs nothing, and `build` says so.

## What it runs as

- **Every argument is the program's.** `./app --help` and `./app --governance-override` reach your program; no option of NAAb's can be given to an app.
- **The rules inside are the only rules**, unless whoever starts the app names [stricter ones](#give-an-app-stricter-rules). A `govern.json`, `naab.toml` or `CLAUDE.md` in the folder where the app is started changes nothing. The rules cannot change while it runs.
- **A path in the rules means the folder the app is started in.** `"allowed_paths": ["./data"]` is the `data` folder of whoever runs it. A link that leads out of the folder, a pipe and a device are refused, and the rules judge the file that was opened, so a name swapped in between gains nothing. Set `capabilities.filesystem.reject_hardlinks: true` to also reject hard-linked files (`st_nlink > 1`); otherwise standard OS hard-link permissions apply.
- **Keys come from the declared environment variable only.** A one-file app never reads `~/.naab/keys/` or writes `~/.naab/cache` or `~/.naab/logs`.
- **On a Mac, Python blocks use Homebrew's Python or the one from python.org**, of the version `python3` names there. Another Python cannot be loaded into an app, and the app then says why a block was not run.
- **Network proxy, TLS, and startup environment.** By default, operator launch-time proxy and CA variables (`HTTPS_PROXY`, `SSL_CERT_FILE`, `CURL_CA_BUNDLE`) are honored so corporate proxies work, and `inspect` states this explicitly. Set `capabilities.network.ignore_operator_proxy: true` to require direct connections using system CAs only. OpenSSL config/module hooks (`OPENSSL_CONF`, `OPENSSL_MODULES`, `OPENSSL_ENGINES`) and `SSLKEYLOGFILE` are disabled unconditionally, and apps without Python blocks never load `libpython` or read Python environment variables.
- **The program cannot change its own app.** Its file is protected as `govern.json` is in a folder. So where Linux confines blocks in other languages, a Python or shell block cannot create a file right beside the app: start it from another folder, or have the block write to a subfolder. NAAb's own `file.write` can. Windows, and Linux from before 2022, cannot confine such a block: see [Limits](GOVERNANCE-LIMITS.md) before you turn the shell on in an app's rules.
- **It keeps nothing.** No `.naab_cache` and no history between runs. If your rules ask for a run record or a report, that file is written in the folder it is started in.
- **What NAAb says goes to stderr**, so `./app | jq` sees only what the program prints. Refusal messages strip terminal control codes and Unicode BiDi overrides. An app whose rules send its record to a web address says so, with the address, every time it starts.
- **An error your program throws and does not catch is shown in your words**, without the place in the program, and the app ends with exit 1. A failed call to a model says what its user can do, and does not send them to `govern.json`.

## What build refuses

`build` first runs the project's own check (`naab-lang run --lint-only`), so a project that would not start as a folder makes no app. What NAAb checks only as it happens, such as the code of a Python block or a file the program opens, the app checks when it runs. `build` also stops, and names the reason, for:

- **rules that are not in mode `enforce`**, or no `govern.json` at all;
- **a key or a password** in the program, a module, a listed file or the rules. Anyone who has the app can read everything in it. Name a variable instead, and whoever runs the app sets it;
- **settings one file cannot carry yet**: hooks, prerequisites, plugins, guidance sources, `project_context`, a required capability manifest, approvals, signed attestations, agent review, the governance voice, baselines and scoring calibration. Leaving one out would ship weaker rules than you wrote;
- **a module imported from a web address**;
- **signed rules without your signing key**, unless you add `--unsigned`: a signed project should not turn into an unsigned app by accident;
- **a signing key that cannot sign**, and rules that were changed after they were signed;
- **an output file that exists and is not an app**.

## Signing an app

Make a key once, keep the private half to yourself, and name it when you build:

```bash
naab-lang --keygen my-key.pem                              # writes my-key.pem and my-key.pem.pub
naab-lang --signing-key my-key.pem build codebase_qa.naab  # or put the path in NAAB_SIGNING_KEY
```

One signature covers the whole app: the program, its modules, the files it reads, the rules in their order, which file starts, and the NAAb inside. The key is the one you sign `govern.json` with.

A signature protects the machines that know your public key. Give it to people in some other way than with the app, a web page of yours for example, and they install it once:

```bash
naab-lang --trust-key my-key.pem.pub
```

| The machine trusts | Your signed app | An app that is not signed, or signed by someone else |
|---|---|---|
| no key | runs, and says that it cannot check the signature | runs |
| your key | runs | is refused |
| only other keys | is refused | runs only if one of those keys signed it |

**The app makes this check itself, when it starts.** That stops a changed program, rule or NAAb. It cannot stop a file that only pretends to be your app, built around a NAAb with the check taken out: a computer runs the program it is given. So check a file you were given once, with the NAAb that is already on the machine:

```bash
naab-lang inspect codebase_qa    # look for: This machine trusts the key it is signed with.
```

Trusting a key is a decision about the whole machine: from then on NAAb runs only rules and apps signed with a key it trusts. For everyone who uses a machine, put the key in `/etc/naab/trusted-keys` ([Security guide](SECURITY_GUIDE.md#6-signing)). If your rules set `trust.max_signature_age_days`, the app stops running that many days after you built it.

## Before you run someone else's app

```bash
naab-lang inspect ./app                     # its files, its rules, what it needs
naab-lang inspect ./app --show govern.json  # one file from it
NAAB_APP_INSPECT=1 ./app                    # the same summary from the app itself, without running it
```

`naab-lang inspect` does not run the app. It shows each permission at its widest: where a file the rules extend is stricter, the run allows less than is shown. It also says two things about who made it:

- **Whether this machine trusts the key it is signed with.** With a key you do not know, the signature says nothing: anyone can make a key.
- **Whether the NAAb inside is the same file as yours.** If it is not, its rules are only as good as your trust in whoever signed it or gave it to you.

What `NAAB_APP_INSPECT` prints is the app talking about itself. It names a key, and leaves the rest to `naab-lang inspect`.

## Give an app stricter rules

You can hold an app to stricter rules than its author wrote. Put them in a file of your own, in the form of a `govern.json`:

```json
{
  "capabilities": {
    "filesystem": { "mode": "read", "allowed_paths": ["reports/"] },
    "shell": false
  },
  "runtime": { "timeout": 20 },
  "agent_dispatch": { "hard_stop": { "max_calls_per_run": 10 } }
}
```

and name the file when you start the app:

```bash
NAAB_APP_RULES=~/my-rules.json ./app
```

In PowerShell: `$env:NAAB_APP_RULES="$HOME\my-rules.json"; .\app.exe`

- **Your rules can only make the app stricter.** Where the app has a value of its own, the stricter of the two stays. The app says how many of your settings made a difference, and names the ones that did not. What you leave out stays as its author wrote it.
- **A line that cannot be used stops the app** (exit 4), and it names the line: a setting that is not in the table below, a misspelt one, a pattern where a name is meant, or a value that would allow everything, such as `0` or an empty list. A rule you believe in is never passed over in silence.
- **You cannot switch off the record an app sends.** An app that sends one says so, with the address, every time it starts.
- **Rules for the network are for the program's own connections**, `"network": false` and the lists of hosts alike. The app's AI agents still reach the service their author chose, and the app reminds you. A budget is what limits them. To keep a file from the service, block the file.
- **Paths and variables are names, not patterns.** `"blocked_paths": ["*.key"]` would block nothing, so it stops the app. Name each file, or the folder they are in: a folder covers all that is in it. Write out your home folder too: `~`, `$HOME` and `%USERPROFILE%` are not filled in here. A variable is named without its signs, `MY_KEY` and not `$MY_KEY`, and a space at the end is part of a name.
- **A name that blocks nothing is named when the app starts**: one outside of what the app may read, such as `/priv.py` with a `/` in front, and one that is not there, such as a misspelt one. It is no mistake to block a file that will only be there later, so the app runs.
- **When one of your rules stops something, the app names that rule.**
- **Rules for variables are about what the program reads.** The key for the app's AI agents is still taken from the variable its author named, and the app reminds you which one that is. In a program that reads no variables such a rule changes nothing, and the app says so.
- **A path means the folder you start the app in**, as in the app's own rules. Keep your file somewhere else: the app may neither read nor change it, and on Linux a Python or shell block of the app cannot create files in the folder it is in.
- **Rules that leave the app one folder need that folder named.** An app that looks at the folder it is started in is refused at its first look (exit 3) when your `allowed_paths` names only a folder inside it. The message says so. `codebase_qa` takes the folder as its argument: with `"allowed_paths": ["src/"]`, start it as `./codebase_qa src`.
- The file is read once, when the app starts, and needs no signature. No argument names it, because every argument is the program's.

| What | Settings |
|---|---|
| Files | `capabilities.filesystem`: `mode`, `allowed_paths`, `blocked_paths`, `allow_symlinks`, `reject_hardlinks` |
| Network | `capabilities.network`: `enabled`, `https_only`, `allowed_hosts`, `blocked_hosts` |
| Other programs | `capabilities.shell`: `enabled`, `blocked_commands` |
| Environment variables | `capabilities.env_vars`: `read`, `write`, `allowed_read`, `allowed_write`, `blocked_read`, `blocked_write` |
| Languages | `languages.allowed`, `languages.blocked`, `codegen.enabled`, and per language in `languages.per_language`: `banned_functions`, `banned_commands`, `banned_keywords`, `banned_globals`, `banned_namespaces` |
| Time and memory | `runtime.timeout`, `runtime.memory_limit`, `limits.timeout`: `global`, `per_block`, `total_polyglot`; `limits.memory.total_mb`, `limits.execution.timeout_seconds`. On a Mac a memory limit holds for JavaScript blocks only, not for a program the app starts |
| Size and number | `limits.execution`: `call_depth`, `loop_iterations`, `polyglot_blocks`; `limits.data`: `array_size`, `dict_size`, `output_size`; `limits.code`: `max_lines_per_block`, `max_total_polyglot_lines`; `limits.rate`: `max_polyglot_per_second`, `max_stdlib_calls_per_second`, `max_file_ops_per_second` |
| AI agents | `agent_dispatch.hard_stop`: `max_calls_per_run`, `max_tokens_per_run`, `max_agent_time_ms`; for an agent of the app, `agents.NAME`: `max_turns`, `max_total_tokens`, `max_tool_calls_per_turn`, `max_tool_loop_turns` |
| Checks, `true` or a level | `code_quality`: `no_secrets`, `no_pii`, `no_placeholders`, `no_hardcoded_results`, `no_unsafe_deserialization`, `no_sql_injection`, `no_path_traversal`; `restrictions`: `dangerous_calls`, `shell_injection`, `code_injection`, `privilege_escalation`, `data_exfiltration`, `resource_abuse`, `information_disclosure`, `crypto`, `obfuscation`, `vcs_secret_extraction` |
| Confinement | `security.sandbox_level`, `security.os_confinement` |

`"mode"` may be there and changes nothing: an app always enforces.

## What it does not protect

- **The rules bind the program, not the person who has the file.** An app that is cut short, stripped or changed by accident refuses to run (exit 4). Someone who sets out to change it can repair its checksum and take the signature out. What they cannot do is sign it with your key, and that is what `naab-lang inspect` shows on a machine that trusts your key.
- **An older app of yours stays signed.** If one had a mistake in it, a limit on the signature's age is what ends its life.
- **It is not secret.** The program, the rules and the files are inside as plain text.
- **What the rules allow, it can do** to the files and accounts of whoever runs it, like any program.

## Exit codes

| Command | Exit |
|---|---|
| `naab-lang build` | 0 made, 3 the project's rules refuse it, 4 anything else; no file is made unless it is 0 |
| `naab-lang inspect` | 0 shown, 1 not an app, 4 damaged or wrong usage |
| the app | as `naab-lang run`; 4 when it is damaged or cannot use the rules in `NAAB_APP_RULES`, 5 when `NAAB_APP_INSPECT=1` |
