# One-file apps

`naab-lang build` makes one file that holds NAAb, your program, the modules it imports and its `govern.json`. Whoever gets the file runs it; they install nothing, and the program runs under the rules you wrote.

```bash
naab-lang build codebase_qa.naab -o codebase_qa
./codebase_qa ./my-project
```

Linux only for now: the app runs on Linux with the same kind of processor, and needs the same system libraries as the `naab-lang` that made it ([INSTALL.md](../INSTALL.md) lists them for the downloads).

## What goes in

- The program and every NAAb module it imports, however deep. The imports are settled when you build: the app never loads a module from the machine it runs on.
- `govern.json`, and every file it `extends`.
- Nothing else. A data file the program reads, or a script a block runs, is not packed. `build` prints what it packed, and what the program needs from the machine (Python, for example).

Building the same project twice gives the same bytes, wherever the folder is.

## What it runs as

- **Every argument is the program's.** `./app --help` and `./app --governance-override` reach your program; no option of NAAb's can be given to an app.
- **The rules inside are the only rules.** A `govern.json`, `naab.toml` or `CLAUDE.md` in the folder where the app is started changes nothing. The rules cannot change while it runs.
- **A path in the rules means the folder the app is started in.** `"allowed_paths": ["./data"]` is the `data` folder of whoever runs it.
- **The program cannot change its own app.** Its file is protected as `govern.json` is in a folder. So where Linux confines blocks in other languages, a Python or shell block cannot create a file right beside the app: start it from another folder, or have the block write to a subfolder. NAAb's own `file.write` can.
- **It keeps nothing.** No `.naab_cache` and no history between runs. If your rules ask for a run record or a report, that file is written in the folder it is started in.
- **What NAAb says goes to stderr**, so `./app | jq` sees only what the program prints. An app whose rules send its record to a web address says so, with the address, every time it starts.

## What build refuses

`build` first runs the project's own check (`naab-lang run --lint-only`), so a project that would not start as a folder makes no app. What NAAb checks only as it happens, such as the code of a Python block or a file the program opens, the app checks when it runs. `build` also stops, and names the reason, for:

- **rules that are not in mode `enforce`**, or no `govern.json` at all;
- **a key or a password** in the program, a module or the rules. Anyone who has the app can read everything in it. Name a variable instead, and whoever runs the app sets it;
- **settings one file cannot carry yet**: hooks, prerequisites, plugins, guidance sources, `project_context`, a required capability manifest, approvals, signed attestations, agent review, the governance voice, baselines and scoring calibration. Leaving one out would ship weaker rules than you wrote;
- **a module imported from a web address**;
- **signed rules**. An app cannot be signed yet, so `--unsigned` is needed to make one from a signed project;
- **an output file that exists and is not an app**.

## Before you run someone else's app

```bash
naab-lang inspect ./app                     # its files, its rules, what it needs
naab-lang inspect ./app --show govern.json  # one file from it
NAAB_APP_INSPECT=1 ./app                    # the same summary from the app itself, without running it
```

`naab-lang inspect` does not run the app. It shows each permission at its widest: where a file the rules extend is stricter, the run allows less than is shown. It also says whether the NAAb inside is the same file as yours. If it is not, its rules are only as good as your trust in whoever gave it to you, and so is what `NAAB_APP_INSPECT` prints: that is the app talking about itself.

On a machine that trusts a signing key, NAAb runs only signed rules, so an unsigned app is refused there.

## What it does not protect

- **The rules bind the program, not the person who has the file.** An app that is cut short, stripped or changed by accident refuses to run (exit 4). Someone who sets out to change it can also repair its checksum: that is not a signature.
- **It is not secret.** The program and the rules are inside as plain text.
- **What the rules allow, it can do** to the files and accounts of whoever runs it, like any program.

## Exit codes

| Command | Exit |
|---|---|
| `naab-lang build` | 0 made, 3 the project's rules refuse it, 4 anything else; no file is made unless it is 0 |
| `naab-lang inspect` | 0 shown, 1 not an app, 4 damaged or wrong usage |
| the app | as `naab-lang run`; 4 when it is damaged, 5 when `NAAB_APP_INSPECT=1` |
