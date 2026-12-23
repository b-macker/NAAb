# Writing NAAb Blocks: Notes for AI Assistants

The full instructions for an assistant are in [CLAUDE-TEMPLATE.md](CLAUDE-TEMPLATE.md). Copy that file into your project. This page covers only the choice of language.

- **Start with NAAb.** Lists, strings, files, JSON, dates and HTTP need no block.
- **Use a block when it saves real work**, usually because the other language has a library for it.
- **Use a language the project allows.** Read `languages.allowed` in `govern.json`. A project that disables the shell can run only Python, JavaScript and SQL.
- **Prefer fewer, larger blocks.** Each one costs a start, and compiled ones cost a compile.
- **Name what a block needs**: `<<python[rows, limit]`. Nothing else is visible inside it.
- **End in an expression** so NAAb gets a value. Printed output comes back as text.
- **Do not split a task across languages for its own sake.** Every boundary is a place for a type to change.

More: [Combining Languages](polyglot/composition_patterns.md), [The Language-Choice Check](polyglot/optimization_guide.md), [chapter 6 of the book](book/chapter06.md).
