# NAAb for VS Code

Support for [NAAb](https://github.com/b-macker/NAAb) programs (`.naab`).

- Syntax highlighting
- Completion, hover text and an outline of the file
- Go to definition, workspace symbol search and rename
- Errors as you type, including what the project's `govern.json` refuses

Everything after the first line comes from NAAb's language server, `naab-lsp`.

## Install

The extension is not in the Marketplace. Build it from a clone of the NAAb repository, which needs Node.js:

```bash
cd vscode-naab
npm install
npx vsce package          # writes naab-VERSION.vsix
code --install-extension naab-*.vsix
```

Build the language server from the top of the repository:

```bash
mkdir -p build && cd build
cmake .. && make naab-lsp -j4
```

Put `build/naab-lsp` on `PATH`, or name it in the settings.

## Settings

| Setting | Default | Meaning |
|---|---|---|
| `naab.lsp.serverPath` | `naab-lsp` | The language server to start |
| `naab.trace.server` | `off` | `messages` or `verbose` logs the traffic with the server |

```json
{
  "naab.lsp.serverPath": "/home/me/NAAb/build/naab-lsp"
}
```

## If Nothing Happens

1. Check that the file name ends in `.naab`.
2. Run `naab-lsp` in a terminal. It should print `NAAb LSP Server starting...` and wait. Stop it with Ctrl+C.
3. Open View, Output and choose "NAAb Language Server".

## Working on the Extension

Run `npm run watch`, open this directory in VS Code and press F5.

## Releases

The extension has the version of the NAAb release it belongs to. Changes are in NAAb's [CHANGELOG](https://github.com/b-macker/NAAb/blob/master/CHANGELOG.md).

## License

MIT
