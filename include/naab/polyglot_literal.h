#pragma once
// The one place a NAAb string becomes a string literal in a block's language,
// and the one place PHP bindings are put after the block's opener.
//
// Every engine route that binds a NAAb value into a polyglot block as source
// text (the VM's bound variables, the tree-walker's, codegen.run_with_args)
// quotes strings here. Before, each had its own copy, and all three wrote a
// plain double-quoted literal for every language but shell. In Ruby, PHP and
// Julia a double-quoted literal INTERPOLATES: a bound "#{...}" ran as Ruby, and
// "{${...}}" or "$name" as PHP or Julia -- so a value from outside the program
// (a web response, a model's reply) bound into such a block ran as code
// (observed on master aa7330b4: "x#{6*7}y" arrived in Ruby as "x42y" on both
// engines, and "[{$c('hi')}]" with c = "strtoupper" arrived in PHP as "[HI]" on
// the tree-walker -- the bound text called a function; A294). Julia's "$(...)"
// is the same rule by the language's definition (traced; no julia here).
#include <string>

namespace naab {
namespace poly {

inline bool isShellLanguage(const std::string& language) {
    return language == "shell" || language == "sh" || language == "bash";
}

// `s` as a string literal of `language`, quotes included. Shell takes a single-
// quoted literal (no expansion at all); every other language a double-quoted
// one, with the characters that language would interpolate escaped.
inline std::string quoteString(const std::string& s, const std::string& language) {
    if (isShellLanguage(language)) {
        std::string out = "'";
        for (char c : s) {
            if (c == '\'') out += "'\\''";
            else out += c;
        }
        out += "'";
        return out;
    }
    // A double-quoted Ruby literal evaluates "#{...}" ("\#" is a literal '#');
    // PHP and Julia evaluate "$name", "{$...}" and "$(...)" ("\$" is a literal '$').
    const bool escape_hash = (language == "ruby");
    const bool escape_dollar = (language == "php" || language == "julia");
    std::string out = "\"";
    out.reserve(s.size() + 2);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\0': out += (language == "go") ? "\\x00" : "\\0"; break;
            case '#':  out += escape_hash ? "\\#" : "#"; break;
            case '$':  out += escape_dollar ? "\\$" : "$"; break;
            default:   out += c; break;
        }
    }
    out += "\"";
    return out;
}

// PHP's opener. A block's own "<?php" (anywhere -- text before it is a PHP
// template) keeps its place and the bindings go right after it; with none, the
// opener is written here, before the bindings. A binding written before the
// block's own opener was printed as text, and a second opener was a parse
// error (both engines, before this).
inline std::string injectPhpBindings(const std::string& decls, const std::string& code) {
    if (decls.empty()) return code;
    const std::string tag = "<?php";
    const auto pos = code.find(tag);
    if (pos == std::string::npos) return tag + "\n" + decls + code;
    const auto after = pos + tag.size();
    return code.substr(0, after) + "\n" + decls + code.substr(after);
}

}  // namespace poly
}  // namespace naab
