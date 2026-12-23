// What http.post(), put() and patch() send for their data argument (A352).
// tests/stdlib/test_http_body.sh sees the same on the wire, where the system
// allows a network namespace; this pins the text on every platform.
#include <gtest/gtest.h>
#include "naab/stdlib.h"
#include "naab/interpreter.h"

using naab::interpreter::NaabVal;
using naab::stdlib::httpBodyText;

TEST(HttpBody, DictionaryIsJson) {
    std::unordered_map<std::string, NaabVal> d;
    d["name"] = NaabVal::makeString("tea \"green\"");
    EXPECT_EQ(httpBodyText(NaabVal::makeDict(d)), "{\"name\":\"tea \\\"green\\\"\"}");
    EXPECT_EQ(httpBodyText(NaabVal::makeDict({})), "{}");
}

TEST(HttpBody, ListAndNestedValuesAreJson) {
    std::unordered_map<std::string, NaabVal> inner;
    inner["on"] = NaabVal::makeBool(true);
    std::vector<NaabVal> l{NaabVal::makeString("a"), NaabVal::makeInt(1), NaabVal::makeNull(),
                           NaabVal::makeDict(inner)};
    EXPECT_EQ(httpBodyText(NaabVal::makeList(l)), "[\"a\",1,null,{\"on\":true}]");
}

// A string is the body itself: it may already be JSON, or not JSON at all.
TEST(HttpBody, StringIsSentAsItIs) {
    EXPECT_EQ(httpBodyText(NaabVal::makeString("{\"raw\":  1}")), "{\"raw\":  1}");
    EXPECT_EQ(httpBodyText(NaabVal::makeString("a=1&b=2")), "a=1&b=2");
    EXPECT_EQ(httpBodyText(NaabVal::makeInt(7)), "7");
}

// The same text json.stringify() returns: one function writes both.
TEST(HttpBody, SameTextAsStringify) {
    std::unordered_map<std::string, NaabVal> d;
    d["n"] = NaabVal::makeDouble(1.5);
    NaabVal v = NaabVal::makeDict(d);
    std::vector<NaabVal> args{v};
    naab::stdlib::JSONModule json;
    EXPECT_EQ(httpBodyText(v), json.call("stringify", args).asString());
}
