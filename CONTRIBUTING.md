# Contributing to NAAb

Bug reports, fixes, documentation and ideas are all welcome.

## Build

You need a C++17 compiler (GCC 9 or Clang 10 or later), CMake 3.15 or later, and the development headers for SQLite, OpenSSL, libcurl and libffi. Python is not needed to build; NAAb loads the one on your machine when it runs. To run the tests on Linux or macOS, `naab-lang version` must say `Python blocks: inside NAAb`; [INSTALL.md](INSTALL.md#python-blocks) says how. [INSTALL.md](INSTALL.md) has the exact packages per platform.

```bash
git clone --recursive https://github.com/b-macker/NAAb.git
cd NAAb
mkdir build && cd build
cmake ..
make naab-lang naab-gov -j4
```

The build with no build type is unoptimized and has no debug information. Add `-DCMAKE_BUILD_TYPE=Debug` or `Release` to choose.

## Test

```bash
# from the repository root
python3 tools/testrunner/parallel.py run --jobs 4   # the whole suite, in parallel
bash run-all-tests.sh                               # the same suite in order; what CI judges by
bash tests/path/to/test_name.sh                     # one shell suite
./build/naab-lang tests/path/to/test.naab           # one NAAb program

# C++ unit tests
cmake --build build --target naab_unit_tests && bash tests/unit/run_unit_tests.sh

# after changing any error message
bash tests/security/test_error_msg_leaks.sh
```

A missing compiler shows as a skip with its reason, not a failure.

## Report a bug or suggest a feature

1. Look through the [open issues](https://github.com/b-macker/NAAb/issues) first.
2. Open one with the **Bug Report** or **Feature Request** template. For a bug: the program, what you expected, what happened, and `naab-lang version`.

Security problems go through a [private advisory](SECURITY.md), not an issue.

## Send a change

1. Fork, and branch from `master`.
2. Make the change, with a test that fails without it.
3. Run the suite.
4. Add a line under `[Unreleased]` in [CHANGELOG.md](CHANGELOG.md) if a user would notice.
5. Open a pull request that says what changed and how you tested it. Pull requests are squash-merged.

### Tests

- A new shell suite is registered in `run-all-tests.sh`; an unregistered one runs nowhere, and a test fails to say so.
- Give each refusal an arm where the same thing is allowed. A test that expects a refusal passes for free when its setup is broken.
- Remove your fix once and check that the test goes red.

### Style

- Follow the code around you: 4 spaces, `PascalCase` types, `camelCase` functions, `snake_case` variables.
- Error messages say what went wrong, what was expected and what to do, with a short example. They never name a flag that turns a check off.
- A setting belongs in `govern.json` first; a command-line flag may tighten it, never loosen it. A new one also goes into `govern-template.json`, with its default and a comment.

## Where things are

| Directory | What it holds |
|---|---|
| `src/lexer/`, `src/parser/` | Source text to syntax tree |
| `src/vm/` | Bytecode compiler and virtual machine, the default engine |
| `src/interpreter/` | Tree-walking interpreter (`--tree-walk`), and taint analysis |
| `src/runtime/` | Governance engine (`governance_*.cpp`), sandbox, language executors |
| `src/stdlib/` | The standard library |
| `src/cli/` | `naab-lang` and `naab-gov` |
| `src/api/` | REST API, MCP server, governance C API |
| `src/scanner/` | Code-quality scanner |
| `include/naab/` | Headers |
| `tests/` | Test programs and suites |
| `external/` | Dependencies, as git submodules |

[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) is the short tour; [CLAUDE.md](CLAUDE.md) is the detailed internal reference, including the traps earlier changes fell into.

## License

By contributing, you agree that your contributions are licensed under the [MIT License](LICENSE).
