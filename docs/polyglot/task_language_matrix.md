# Task and Language Scores

These are the scores in [`govern-template.json`](../../govern-template.json), under `polyglot_optimization.task_language_matrix`. They are opinions about how well a language suits a kind of work, not measurements. Copy the rows you agree with into your `govern.json` and change the numbers.

NAAb uses only the table your `govern.json` holds. Without one, the [language-choice check](optimization_guide.md) says nothing.

| Task | `python` | `nim` | `go` | `javascript` | `shell` | `ruby` |
|---|---:|---:|---:|---:|---:|---:|
| `numerical_operations` | 85 | 90 | 50 | 35 | 10 | 40 |
| `string_processing` | 100 | 85 | 65 | 80 | 70 | 95 |
| `file_operations` | 80 | 75 | 70 | 40 | 100 | 70 |
| `web_apis` | 90 | 65 | 85 | 100 | 50 | 75 |
| `json_processing` | 95 | 80 | 85 | 100 | 30 | 75 |
| `concurrency` | 50 | 70 | 100 | 75 | 55 | 40 |
| `cli_tools` | 85 | 70 | 80 | 45 | 100 | 65 |

Your file does not need every row or column. A language without a score counts as 50, and is never suggested.
