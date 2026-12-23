// naab/code_spelling.h: the plain spelling of a name or command. The behaviour
// (the language runs it, the ban refuses it) is test_ban_spellings.sh.
#include "naab/code_spelling.h"

#include <gtest/gtest.h>

#include <string>

using namespace naab::spelling;

TEST(CodeSpelling, NfkcFoldsWhatPythonFolds) {
    EXPECT_STREQ(nfkcAscii(0x17F), "s");       // long s
    EXPECT_STREQ(nfkcAscii(0x2134), "o");      // script small o, outside the 1D400 block
    EXPECT_STREQ(nfkcAscii(0x1D564), "s");     // double-struck
    EXPECT_STREQ(nfkcAscii(0xFF41), "a");      // fullwidth
    EXPECT_STREQ(nfkcAscii(0xFB01), "fi");     // one character, two letters
    EXPECT_EQ(nfkcAscii(0x0441), nullptr);     // Cyrillic es: a lookalike, not a folding
    EXPECT_EQ(nfkcAscii('a'), nullptr);
    EXPECT_EQ(nfkcAscii(0x10FFFF), nullptr);
}

TEST(CodeSpelling, IdentifierEscapesOnlyWhereTheLanguageHasThem) {
    EXPECT_EQ(decodeIdentifierEscapes("global\\u0054his", "javascript"), "globalThis");
    EXPECT_EQ(decodeIdentifierEscapes("a\\u{54}\\u{000054}", "typescript"), "aTT");
    EXPECT_EQ(decodeIdentifierEscapes("\\u0050rocess", "csharp"), "Process");
    EXPECT_EQ(decodeIdentifierEscapes("\\u0054", "python"), "\\u0054");
    // A quote or a newline stays an escape: decoding it would end a string.
    EXPECT_EQ(decodeIdentifierEscapes("\"\\u0022 \\u000a\"", "javascript"), "\"\\u0022 \\u000a\"");
    // An escaped backslash is not the start of one.
    EXPECT_EQ(decodeIdentifierEscapes("\"\\\\u0054\"", "javascript"), "\"\\\\u0054\"");
    EXPECT_EQ(decodeIdentifierEscapes("\\u00", "javascript"), "\\u00");
    EXPECT_EQ(decodeIdentifierEscapes("\\u{54", "javascript"), "\\u{54");
    EXPECT_EQ(decodeIdentifierEscapes("x\\", "javascript"), "x\\");
}

TEST(CodeSpelling, PlainNames) {
    EXPECT_EQ(plainNames("std /* c */ :: getenv (x)", "cpp"), "std::getenv(x)");
    EXPECT_EQ(plainNames("os\\\n.path", "python"), "os.path");
    EXPECT_EQ(plainNames("os\\\r\n.path", "python"), "os.path");
    EXPECT_EQ(plainNames("(os # c\n .path)", "python"), "(os.path)");
    EXPECT_EQ(plainNames("a :: b", "python"), "a :: b");   // no scope operator there
    EXPECT_EQ(plainNames("x = (1)", "python"), "x = (1)");
}

TEST(CodeSpelling, PlainCommands) {
    for (const char* s : {"echo  x", "echo\tx", "e\\cho x", "'echo' \"x\"", "ec\"\"ho x", "echo \\\nx",
                          "$'\\x65cho' x", "$'\\145cho' x", "{echo,x}"})
        EXPECT_EQ(plainCommands(s, "shell"), "echo x") << s;
    EXPECT_EQ(plainCommands("sh -c \"echo  x\"", "shell"), "sh -c echo x");
    EXPECT_EQ(plainCommands("os.system(\"echo\\tx\")", "python"), "os.system(echo x)");
    EXPECT_EQ(plainCommands("echo\nx", "shell"), "echo\nx");           // two commands
    EXPECT_EQ(plainCommands("echo x$EMPTY", "shell"), "echo x$EMPTY"); // depends on a value
    EXPECT_EQ(plainCommands("f() { a,b; }", "shell"), "f() { a,b; }");
    EXPECT_EQ(plainCommands("\\", "shell"), "");
    EXPECT_EQ(plainCommands("$'", "shell"), "");
}

TEST(CodeSpelling, PlainShellNames) {
    EXPECT_EQ(plainShellNames("'eval' \"x\""), "eval ");
    EXPECT_EQ(plainShellNames("echo \"eval\" 'eval'"), "echo  ");
    EXPECT_EQ(plainShellNames("true && e\\val x"), "true && eval x");
    EXPECT_EQ(plainShellNames("A=1 \"eval\" x"), "A=1 eval x");
    EXPECT_EQ(plainShellNames("A='eval' B=\"eval $C\" 'eval' x"), "A= B=$C  eval x");
    EXPECT_EQ(plainShellNames("if \"eval\" x; then 'eval' y; fi"), "if eval x; then eval y; fi");
    EXPECT_EQ(plainShellNames("> 'eval' echo x"), ">  echo x");        // a file named eval
    EXPECT_EQ(plainShellNames("echo \"a $G ${H:-1} \\$I\""), "echo $G $H ");
    EXPECT_EQ(plainShellNames("echo x # eval"), "echo x ");
    for (const char* s : {"\"", "'", "$'", "\\", "`", "\"\\", "\"$", "\"${"}) plainShellNames(s);
}
