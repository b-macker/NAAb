// naab::formatter::unfaithfulPoint() -- the check naab-lang fmt runs before it
// writes a file (A247, Bundle 23 PR 3). Each case pairs a source with a
// candidate output; the check must accept exactly the layout changes the
// parser ignores and refuse every other difference. The shell suite
// tests/formatter/idempotence_test.sh drives the formatter itself.

#include "../../src/formatter/formatter.h"

#include <gtest/gtest.h>

#include <string>

using naab::formatter::FormatterOptions;
using naab::formatter::refusalReason;
using naab::formatter::unfaithfulPoint;

namespace {
bool same(const std::string& a, const std::string& b) { return unfaithfulPoint(a, b).empty(); }
}  // namespace

// Accepted: what the parser reads the same way.
TEST(FF, IdenticalIsFaithful) {
    EXPECT_TRUE(same("main {\n    print(1)\n}\n", "main {\n    print(1)\n}\n"));
}
TEST(FF, LayoutIgnored) {
    EXPECT_TRUE(same("main { let x = 1; print(x) }", "main {\n    let x = 1\n    print(x)\n}\n"));
}
TEST(FF, TrailingCommaIgnored) {
    EXPECT_TRUE(same("main { let a = [1, 2] }", "main {\n    let a = [\n        1,\n        2,\n    ]\n}\n"));
}
TEST(FF, SameStringValueDifferentSpelling) {
    // 'x' and "x" lex to the same STRING token.
    EXPECT_TRUE(same("main { print('x') }", "main { print(\"x\") }"));
}

// Refused: every change in what is carried.
TEST(FF, DroppedTokenRefused) {
    const std::string why = unfaithfulPoint("main {\n    let r = (1 + 2) * 3\n}\n",
                                            "main {\n    let r = 1 + 2 * 3\n}\n");
    EXPECT_NE(why.find("Line 2"), std::string::npos) << why;
}
TEST(FF, InnerCommaDroppedRefused) {
    // A comma that does not precede a closer is carried.
    EXPECT_FALSE(same("main { f(a, b) }", "main { f(a b) }"));
}
TEST(FF, ChangedStringRefused) {
    EXPECT_FALSE(same("main { print(\"a\\\"b\") }", "main { print(\"a\" b\") }"));
}
TEST(FF, ExtraTokenRefused) {
    EXPECT_FALSE(same("fn f(x) { return x }", "fn f(x: any?) { return x }"));
}
TEST(FF, MissingTailRefused) {
    EXPECT_FALSE(same("main { print(1)\n print(2) }", "main { print(1) }"));
}
TEST(FF, DocCommentDropped) {
    const std::string why = unfaithfulPoint("/// @intent add\nfn add(a, b) { return a + b }\n",
                                            "fn add(a, b) { return a + b }\n");
    EXPECT_NE(why.find("Line 1"), std::string::npos) << why;
}
TEST(FF, CommentDropped) {
    const std::string why =
        unfaithfulPoint("main {\n    print(1)\n    // keep\n}\n", "main {\n    print(1)\n}\n");
    EXPECT_NE(why.find("Line 3"), std::string::npos) << why;
    EXPECT_NE(why.find("comment"), std::string::npos) << why;
}
TEST(FF, CommentKindsCounted) {
    EXPECT_FALSE(same("main { # hash\n print(1) }", "main { print(1) }"));
    EXPECT_FALSE(same("main { /* block */ print(1) }", "main { print(1) }"));
    // a comment kept is a comment counted on both sides
    EXPECT_TRUE(same("main { # hash\n print(1) }", "main {\n # hash\n print(1)\n}"));
}
TEST(FF, PlaceholderRefused) {
    // What the formatter wrote before A247: a comment over a statement.
    EXPECT_FALSE(same("fn f() {\n fn g() { return 1 }\n return g()\n}\n",
                      "fn f() {\n /* unknown statement */\n return g()\n}\n"));
}
TEST(FF, HashInsideStringIsNotAComment) {
    EXPECT_TRUE(same("main { print(\"# not a comment\") }", "main {\n print(\"# not a comment\")\n}"));
}
TEST(FF, MessageNeverQuotesAString) {
    const std::string why = unfaithfulPoint("main { print(\"SECRET-TOKEN-1\") }",
                                            "main { print(\"SECRET-TOKEN-2\") }");
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(why.find("SECRET-TOKEN"), std::string::npos) << why;
}

// The second layer: same tokens, but the text must parse and print as itself.
TEST(FF, RereadRefusesUnparseable) {
    // A trailing comma in a list: the comma rule passes it, the parser does not.
    const std::string src = "main {\n    let a = [1, 2]\n}\n";
    const std::string out = "main {\n    let a = [1, 2,]\n}\n";
    ASSERT_TRUE(unfaithfulPoint(src, out).empty());
    const std::string why = refusalReason(src, out, FormatterOptions::defaults(), "t.naab");
    EXPECT_NE(why.find("does not parse"), std::string::npos) << why;
}
TEST(FF, RereadAcceptsCanonical) {
    // Control: the printer's own text for a program it prints is accepted.
    const std::string src = "main { print(1) }";
    const std::string out = "main {\n    print(1)\n}\n";
    EXPECT_EQ(refusalReason(src, out, FormatterOptions::defaults(), "t.naab"), "");
}

// A dict key keeps its spelling: the parser reads a bare name before ':' as
// the string key, so {k: 1} and {"k": 1} are one program, and the formatter
// prints each as written (FM-13 in the shell suite drives the CLI).
TEST(FF, BareDictKeyKept) {
    const std::string src = "main {\n    let d = {k: 4, \"q\": 1, type: 2}\n    print(d.get(\"k\"))\n}\n";
    naab::formatter::Formatter f;
    const std::string out = f.format(src);
    EXPECT_FALSE(f.hasError()) << f.getLastError();
    EXPECT_EQ(out, src);
}

TEST(FF, QuotedKeyNotWrittenBare) {
    // A quoted key is a STRING token; the formatter never drops its quotes,
    // and the check refuses an output that does.
    EXPECT_FALSE(same("main {\n    let d = {\"k\": 1}\n}\n", "main {\n    let d = {k: 1}\n}\n"));
    EXPECT_FALSE(same("main {\n    let d = {k: 1}\n}\n", "main {\n    let d = {\"k\": 1}\n}\n"));
}
