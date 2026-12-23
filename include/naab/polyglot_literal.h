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
//
// A list or dict is written here too (literal()). codegen.run_with_args kept
// its own copy, NaabVal::toString(), which puts no quotes on the text inside
// one: a list holding "6*7" reached Python, Ruby, PHP and shell code as 42, so
// a model's reply passed in a list ran as code, under enforce (A349).
#include "naab/naab_val.h"
#include <cstdio>
#include <stdexcept>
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

inline void checkBindingDepth(int depth) {
    // V-VM-002: no unbounded recursion on deeply nested structures.
    if (depth > 64) {
        throw std::runtime_error(
            "Serialization error: nested structure exceeds maximum depth (64).\n\n"
            "  Polyglot blocks cannot serialize structures nested more than 64 levels.\n"
            "  Flatten the structure before passing it to a polyglot block.\n"
        );
    }
}

inline std::string doubleLiteral(double d) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.15g", d);
    return buf;
}

// `v` as JSON text.
inline std::string jsonText(const interpreter::NaabVal& v, int depth = 0) {
    checkBindingDepth(depth);
    const auto text = [](const std::string& s) {
        std::string out = "\"";
        for (char c : s) {
            if (c == '"' || c == '\\') { out += '\\'; out += c; }
            else if (static_cast<unsigned char>(c) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else out += c;
        }
        return out + "\"";
    };
    if (v.isInt()) return std::to_string(v.asInt());
    if (v.isDouble()) return doubleLiteral(v.asDouble());
    if (v.isBool()) return v.asBool() ? "true" : "false";
    if (v.isString()) return text(v.asString());
    std::string out;
    if (v.isList()) {
        for (const auto& item : v.asListConst()) {
            out += (out.empty() ? "" : ", ") + jsonText(item, depth + 1);
        }
        return "[" + out + "]";
    }
    if (v.isDict()) {
        for (const auto& [key, val] : v.asDictConst()) {
            out += (out.empty() ? "" : ", ") + text(key) + ": " + jsonText(val, depth + 1);
        }
        return "{" + out + "}";
    }
    return "null";
}

// A bound value as an expression of `language`. Shell has no list or dict: it
// gets the JSON text, as one word.
inline std::string literal(const interpreter::NaabVal& v, const std::string& language, int depth = 0) {
    checkBindingDepth(depth);
    const bool shell = isShellLanguage(language);
    if (v.isNull()) {
        if (language == "python") return "None";
        if (language == "go" || language == "ruby") return "nil";
        if (language == "nim" || shell) return "\"\"";
        return "null";
    }
    if (v.isInt()) return std::to_string(v.asInt());
    if (v.isDouble()) return doubleLiteral(v.asDouble());
    if (v.isString()) return quoteString(v.asString(), language);
    if (v.isBool()) {
        if (language == "python") return v.asBool() ? "True" : "False";
        if (shell) return v.asBool() ? "1" : "0";
        return v.asBool() ? "true" : "false";
    }
    if (shell && (v.isList() || v.isDict())) return quoteString(jsonText(v), language);
    std::string out;
    if (v.isList()) {
        for (const auto& item : v.asListConst()) {
            out += (out.empty() ? "" : ", ") + literal(item, language, depth + 1);
        }
        if (language == "php") return "array(" + out + ")";
        if (language == "rust") return "vec![" + out + "]";
        if (language == "go") return "[]interface{}{" + out + "}";
        if (language == "nim") return "@[" + out + "]";
        return "[" + out + "]";
    }
    if (v.isDict()) {
        // A key is a string literal too (A294); PHP and Ruby pair with "=>".
        const char* pair = (language == "ruby" || language == "php") ? " => " : ": ";
        for (const auto& [key, val] : v.asDictConst()) {
            out += (out.empty() ? "" : ", ") + quoteString(key, language) + pair +
                   literal(val, language, depth + 1);
        }
        if (language == "php") return "array(" + out + ")";
        if (language == "go") return "map[string]interface{}{" + out + "}";
        return "{" + out + "}";
    }
    return "null";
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
