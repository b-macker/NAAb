#pragma once
// One name, however the language lets it be spelled.
//
// The ban lists (languages.per_language.<lang>.banned_* and
// capabilities.shell.blocked_commands) compare text, and a language reads many
// texts as one name: Python folds `oſ` to os, JavaScript reads `global\u0054his`
// as globalThis, C++ and Rust allow spaces around `::`, a shell reads
// `e\cho  x` as `echo x` (the playbook's X19-X23, the owner's decision of
// 2026-12-22: every fixed spelling). These functions rewrite a text into the
// plain spelling; a check reads the plain text BESIDE the text as written, so
// they can only find more. What depends on a value -- `echo x$EMPTY`,
// `${X:-rm}`, a name joined at run time -- is not a spelling and is not seen.

#include <cstdint>
#include <string>

namespace naab {
namespace spelling {

// The ASCII letters, digits and underscores the code point folds to under
// NFKC, or nullptr (src/runtime/nfkc_ascii.inc, tools/nfkc_ascii_table.py).
const char* nfkcAscii(uint32_t code_point);

// \uXXXX and \u{...} naming a letter, digit, `_` or `$`, decoded: JavaScript,
// TypeScript and C# read them inside a name. Other languages: unchanged.
std::string decodeIdentifierEscapes(const std::string& code, const std::string& canonical_lang);

// `code` (its string literals already removed) with comments blanked and no
// space around `.`, around `::` where the language scopes with it, or before
// `(`, and continued lines joined: `std /**/ :: getenv (` reads `std::getenv(`.
// Give it text whose lines are as written: once a line that starts with `.` has
// been moved up behind a comment, the comment takes it along.
std::string plainNames(const std::string& code, const std::string& canonical_lang);

// The text a shell reads once quotes and backslashes have done their work, one
// space between words: `e\cho  "x"` and `$'\x65cho' x` read `echo x`. For
// another language the text is first read as that language's string escapes
// read it, because its commands sit inside strings (`os.system("echo\tx")`).
std::string plainCommands(const std::string& code, const std::string& canonical_lang);

// Shell text with each command's own name spelled plainly and quoted arguments
// left out except for the variables in them: `'eval' "a $x"` reads `eval $x`,
// while `echo "eval"` reads `echo`, because an argument is data.
std::string plainShellNames(const std::string& code);

}  // namespace spelling
}  // namespace naab
