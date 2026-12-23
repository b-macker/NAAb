# Chapter 10: The Block Registry

A registry block is a stored piece of code with an identifier, such as `BLOCK-PY-00001`, that a program loads by name. This was NAAb's first way of reusing code. It works only on the older engine:

*   `use BLOCK-...` needs `naab-lang --tree-walk`. The default engine refuses it.
*   The tree-walker does not run under an enforced `govern.json`, so a governed project cannot use registry blocks.
*   NAAb ships no block library. The registry holds the blocks you index yourself.

For new code, use a module ([Chapter 4](chapter04.md)) or a package ([Chapter 16](chapter16.md)). Both run on the default engine, under governance.

## 10.1 Commands

```bash
naab-lang blocks index DIR        # index a directory of block files
naab-lang blocks list             # how many blocks are indexed
naab-lang blocks search "json"    # find a block by its description
naab-lang blocks info BLOCK-ID    # show one block
naab-lang validate "ID1,ID2"      # do the types of a chain of blocks fit?
```

## 10.2 A Block File

Each block is a JSON file:

```json
{
  "id": "BLOCK-PY-00001",
  "language": "python",
  "code": "def slugify(text): ...",
  "input_type": "string",
  "output_type": "string"
}
```

**Next Chapter:** [Chapter 11](chapter11.md) chains functions in several languages into one pipeline.
