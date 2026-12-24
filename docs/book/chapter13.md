# Chapter 13: Security

A NAAb program often runs code its owner has not read: a script a model wrote, or a block in another language. This chapter is about what holds such code back. The [security model](../SECURITY.md) and the [security guide](../SECURITY_GUIDE.md) have the details.

## 13.1 Three Layers

1.  **The policy.** `govern.json` says what the project's programs may do: languages, files, hosts, environment variables, and the content of code and output. [Chapter 21](chapter21.md) covers it.
2.  **The sandbox.** `security.sandbox_level` sets what the runtime allows at all. With an enforced `govern.json` that does not name a level, it is `standard`: files in the project directory only, no environment writes, no starting other programs.
3.  **The operating system.** On Linux with Landlock, the kernel applies the file rules, and the network switch for TCP, to every program NAAb starts and to the thread Python runs on.

The first two are NAAb's own checks. The third holds even where a block finds a way around them. On macOS and Windows, and on a kernel without Landlock, a block in a language that runs as a separate program is held back by the first two only. Python is the exception: where it is a separate program on macOS or Linux, NAAb refuses its blocks instead ([chapter 6](chapter06.md#61-python)). A project that disables the shell does not run those languages at all.

## 13.2 Levels

| `sandbox_level` | Allows |
|---|---|
| `restricted` | No files, no network, no polyglot blocks |
| `standard` | Files in the project; blocks in Python, JavaScript, SQL and some compiled languages |
| `elevated` | Files elsewhere, every language, starting programs, environment variables |
| `unrestricted` | Also deleting files, and no limits on time or file size |

The [security guide](../SECURITY_GUIDE.md#2-sandbox-levels) has the full table.

A command-line flag can lower what `govern.json` sets. It cannot raise it.

## 13.3 Values That Cross Into Another Language

Pass values with the binding list, never by building the code from text:

```naab
main {
    let name = "x'; DROP TABLE users; --"

    let safe = <<python[name]
name.upper()
    >>
    print(safe)                             // Output: X'; DROP TABLE USERS; --
}
```

A bound value is written into the block as data, quoted for that language, also inside a list or a dictionary.

## 13.4 Taint

With `taint_tracking` on, NAAb follows data from the places you name as untrusted (a file, the environment, a model's reply) to the places you name as dangerous (a shell block, a file write), and refuses the step that joins them. A function you list as a sanitizer clears the mark. `naab-gov taint FILE` shows the same flows without running the program.

## 13.5 Signing the Policy

A signed `govern.json` cannot be edited unnoticed:

```bash
naab-lang --keygen signing-key.pem                      # once
naab-lang --trust-key signing-key.pem.pub               # on each machine that runs the project
NAAB_SIGNING_KEY=signing-key.pem naab-lang --sign-governance
```

With a trusted key installed, a file that is unsigned or was changed after signing stops the run (exit code 3). A program cannot write its own `govern.json`, the files that one inherits from, their signatures, or the trusted keys.

## 13.6 What It Does Not Do

[GOVERNANCE-LIMITS.md](../GOVERNANCE-LIMITS.md) lists what governance does not catch, with an example of each. Two to know first: text checks read code as it is written, so code assembled while the program runs can pass them, and a project that enables the shell gives its programs whatever the shell can do.

**Next Chapter:** [Chapter 14](chapter14.md) covers testing.
