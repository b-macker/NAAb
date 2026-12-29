# NAAb Documentation

Start with the [Quick Start](book/QUICK_START.md), or read the book from Chapter 1. To install NAAb, see [INSTALL.md](../INSTALL.md).

## The Book

| Chapter | Topic |
|---|---|
| [1](book/chapter01.md) | Introduction to NAAb |
| [2](book/chapter02.md) | Variables, Types, and Mutability |
| [3](book/chapter03.md) | Control Flow |
| [4](book/chapter04.md) | Functions and Modules |
| [4a](book/chapter04a.md) | Doing Several Things at Once |
| [5](book/chapter05.md) | Polyglot Blocks |
| [6](book/chapter06.md) | The Languages |
| [7](book/chapter07.md) | Lists, Dictionaries and Sets |
| [8](book/chapter08.md) | Text and Numbers |
| [9](book/chapter09.md) | Files, Time, Environment and Arguments |
| [10](book/chapter10.md) | The Block Registry |
| [11](book/chapter11.md) | Pipelines |
| [12](book/chapter12.md) | Errors |
| [13](book/chapter13.md) | Security |
| [14](book/chapter14.md) | Testing and Quality Assurance |
| [15](book/chapter15.md) | Speed |
| [16](book/chapter16.md) | Tools |
| [17](book/chapter17.md) | Complete Programs |
| [18](book/chapter18.md) | HTTP, JSON and CSV |
| [19](book/chapter19.md) | Hashing and Random Values |
| [20](book/chapter20.md) | AI Agents |
| [21](book/chapter21.md) | Governance Reference |

## Reference

- [Language tour](language-tour.md): the whole language on one page
- [API reference](API_REFERENCE.md): every standard library function
- [`govern-template.json`](govern-template.json): every governance setting, with its default
- [Configuration builder](https://b-macker.github.io/NAAb/governance.html): make a `govern.json` in the browser
- [Kobans, one-file apps](one-file-apps.md): give someone a program with NAAb and its rules inside
- [Architecture](ARCHITECTURE.md): how the engine is put together

## Security and Governance

- [Security model](SECURITY.md) and [security guide](SECURITY_GUIDE.md)
- [What governance does not catch](GOVERNANCE-LIMITS.md)
- [Writing rules NAAb reads](writing-rules-naab-reads.md): which sentences in `CLAUDE.md` become rules
- [Behavioral sequence detection](behavioral-sequence-detection.md)
- [Which layer stops what](protection-map.md): measured, per language and sandbox level

## For Contributors

- [Contributing](CONTRIBUTING.md) and the [changelog](CHANGELOG.md)
- [Open findings](open-investigations.md) and the [investigation method](investigation-method.md)

Every example in the book is run by `tests/self-audit/test_doc_examples.sh`.
