// The one reader of the files a run is made of (include/naab/project_files.h,
// A372 in docs/open-investigations.md). The engine's use of it -- the rules that
// run are the rules whose signature was checked -- is
// tests/security/test_rules_read_once.sh, which needs named pipes and so does
// not run on Windows; these do.

#include "naab/project_files.h"

#include "naab/governance.h"
#include "naab/scoped_temp_dir.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace {

namespace fs = std::filesystem;
using naab::project::ReadOnce;
using naab::project::readBytes;
using naab::project::readModule;
using naab::project::readText;

class ProjectFiles : public ::testing::Test {
protected:
    naab::runtime::ScopedTempDir dir_{fs::temp_directory_path(), "naab_projfiles_"};
    std::string at(const std::string& name) { return (dir_.path() / name).string(); }
    std::string write(const std::string& name, const std::string& bytes) {
        std::ofstream(at(name), std::ios::binary) << bytes;
        return at(name);
    }
};

TEST_F(ProjectFiles, ReadsTheBytesAndSaysWhenThereIsNoFile) {
    const std::string bytes("a\r\nb\0c\n", 7);
    EXPECT_EQ(readBytes(write("f", bytes)), bytes);
    EXPECT_EQ(readBytes(write("empty", "")), "");
    EXPECT_EQ(readBytes(at("missing")), std::nullopt);
    EXPECT_EQ(readText(at("missing")), std::nullopt);
}

TEST_F(ProjectFiles, TextHasOneLineEndingOnWindowsAndIsTheBytesElsewhere) {
    const std::string p = write("f", "a\r\nb\rc\n\r");
#ifdef _WIN32
    EXPECT_EQ(readText(p), "a\nb\rc\n\r");
#else
    EXPECT_EQ(readText(p), "a\r\nb\rc\n\r");
#endif
}

TEST_F(ProjectFiles, StopsAtTheLimit) {
    const std::string big(200000, 'x');
    const std::string p = write("f", big);
    EXPECT_EQ(readBytes(p, 4096), big.substr(0, 4096));
    EXPECT_EQ(readBytes(p, 70000), big.substr(0, 70000));  // across the read's own block size
    EXPECT_EQ(readBytes(p, 200000), big);
    EXPECT_EQ(readBytes(p), big);
}

TEST_F(ProjectFiles, AFolderIsNotAnEmptyFile) {
    fs::create_directory(at("d"));
#ifdef _WIN32
    EXPECT_EQ(readBytes(at("d")), std::nullopt);
#else
    EXPECT_THROW(readBytes(at("d")), std::ios_base::failure);
#endif
}

TEST_F(ProjectFiles, OutsideAReadOnceEveryReadIsFresh) {
    const std::string p = write("f", "one");
    EXPECT_EQ(readText(p), "one");
    write("f", "two");
    EXPECT_EQ(readText(p), "two");
}

TEST_F(ProjectFiles, InsideAReadOnceAFileKeepsItsFirstBytes) {
    const std::string p = write("f", "one");
    {
        const ReadOnce once;
        EXPECT_EQ(readText(p), "one");
        EXPECT_EQ(readText(at("later")), std::nullopt);
        write("f", "two");
        write("later", "now here");
        EXPECT_EQ(readText(p), "one");
        EXPECT_EQ(readBytes(p), "one");
        EXPECT_EQ(readText(at("later")), std::nullopt) << "a file that was not there stays so";
        {
            const ReadOnce inner;
            EXPECT_EQ(readText(p), "one") << "one inside another keeps the outer one's bytes";
        }
        EXPECT_EQ(readText(p), "one") << "and does not end it";
    }
    EXPECT_EQ(readText(p), "two");
    EXPECT_EQ(readText(at("later")), "now here");
}

TEST_F(ProjectFiles, AReadOnceIsItsOwnThreads) {
    const std::string p = write("f", "one");
    const ReadOnce once;
    EXPECT_EQ(readText(p), "one");
    write("f", "two");
    std::optional<std::string> other;
    std::thread([&] { other = readText(p); }).join();
    EXPECT_EQ(other, "two");
}

TEST_F(ProjectFiles, ASignedFileOverTheLimitIsNotRead) {
    // One byte over: refused whole, never cut, because a cut text could verify
    // against a signature of the cut text. The file is sparse.
    using naab::governance::GovernanceEngine;
    const std::string p = write("f", "{}");
    std::string text = "untouched";
    ASSERT_TRUE(GovernanceEngine::readSignedFile(p, text));
    EXPECT_EQ(text, "{}");
    fs::resize_file(p, naab::project::kMaxRulesBytes + 1);
    text = "untouched";
    EXPECT_FALSE(GovernanceEngine::readSignedFile(p, text));
    EXPECT_EQ(text, "untouched");
}

TEST_F(ProjectFiles, SignedMeansASignatureFileIsThere) {
    const std::string p = write("govern.json", "{}");
    EXPECT_FALSE(naab::project::isSigned(p));
    write("govern.json.sig", "anything");
    EXPECT_TRUE(naab::project::isSigned(p));
}

TEST_F(ProjectFiles, AModuleIsNotReadThroughALink) {
    const std::string p = write("m.naab", "export fn f() { return 1 }");
    EXPECT_EQ(readModule(p), "export fn f() { return 1 }");
    EXPECT_EQ(readModule(at("none.naab")), std::nullopt);
    std::error_code ec;
    fs::create_symlink(p, at("link.naab"), ec);
    if (ec) GTEST_SKIP() << "no symbolic links here";
#ifndef _WIN32
    EXPECT_EQ(readModule(at("link.naab")), std::nullopt);
#endif
}

}  // namespace
