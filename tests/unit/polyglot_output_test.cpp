// A226: parsePolyglotOutput() splits a block's stdout into its value (a
// sentinel line, or under `-> JSON` the last JSON line) and the rest, which the
// engines print as the block's own output. It rebuilt the rest by joining the
// lines with "\n" and never added back the newline that ended the last one, so
// a block that printed a line and returned a value had that line run into the
// program's next output ("I0TS=null"). Each kept line now keeps the newline it
// had in the block's output, and only that.
#include <gtest/gtest.h>

#include "naab/json_result_parser.h"

using naab::runtime::parsePolyglotOutput;

TEST(PolyglotOutputTest, LogLinesBeforeTheSentinelKeepTheirNewlines) {
    auto r = parsePolyglotOutput("LOOP\nI0\n__NAAB_RETURN__:null\n", "");
    EXPECT_EQ(r.log_output, "LOOP\nI0\n");
}

TEST(PolyglotOutputTest, ValueLineInTheMiddleKeepsTheLinesAroundIt) {
    auto r = parsePolyglotOutput("a\n__NAAB_RETURN__:7\nb\n", "");
    ASSERT_TRUE(r.return_value.isInt());
    EXPECT_EQ(r.return_value.asInt(), 7);
    EXPECT_EQ(r.log_output, "a\nb\n");
}

TEST(PolyglotOutputTest, AnUnterminatedLastLineStaysUnterminated) {
    // A block that printed without a final newline: nothing is added.
    auto r = parsePolyglotOutput("a\nb", "");
    EXPECT_EQ(r.log_output, "a\nb");
}

TEST(PolyglotOutputTest, NoOutputBesideTheValueIsEmpty) {
    auto r = parsePolyglotOutput("__NAAB_RETURN__:\"x\"\n", "");
    ASSERT_TRUE(r.return_value.isString());
    EXPECT_EQ(r.return_value.asString(), "x");
    EXPECT_EQ(r.log_output, "");
}

TEST(PolyglotOutputTest, JsonValueLineIsTakenAndTheRestKept) {
    auto r = parsePolyglotOutput("note\n{\"k\": 1}\n", "JSON");
    ASSERT_TRUE(r.return_value.isDict());
    EXPECT_EQ(r.log_output, "note\n");
}

TEST(PolyglotOutputTest, BlankLinesAreKept) {
    auto r = parsePolyglotOutput("a\n\nb\n__NAAB_RETURN__:1\n", "");
    EXPECT_EQ(r.log_output, "a\n\nb\n");
}

TEST(PolyglotOutputTest, CrLfLinesKeepTheirCarriageReturns) {
    // The parser splits on '\n' only; a '\r' stays part of its line, as before.
    auto r = parsePolyglotOutput("a\r\n__NAAB_RETURN__:1\r\n", "");
    EXPECT_EQ(r.log_output, "a\r\n");
}
