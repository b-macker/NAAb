// platform::realName() and pathFrom(): the one name the rules know a file by
// (A396). What Windows and a Mac add is measured there, by
// tests/security/test_one_file_many_names.sh.
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "naab/platform.h"
#include "naab/safe_fs.h"
#include "naab/scoped_temp_dir.h"

namespace fs = std::filesystem;
using naab::platform::pathFrom;
using naab::platform::realName;

namespace {

class RealNameTest : public ::testing::Test {
protected:
    void SetUp() override {
        before_ = fs::current_path();
        dir_ = fs::canonical(fs::path(temp_.path()));
        fs::create_directories(dir_ / "work" / "inner");
        std::ofstream(dir_ / "work" / "inner" / "file.txt") << "x";
        fs::current_path(dir_ / "work");
    }
    void TearDown() override { fs::current_path(before_); }
    std::string at(const std::string& below) const { return (dir_ / below).generic_string(); }

    naab::runtime::ScopedTempDir temp_{fs::temp_directory_path(), "naab_name_"};
    fs::path before_, dir_;
};

TEST_F(RealNameTest, NoPathHasNoName) { EXPECT_EQ(realName(""), ""); }

TEST_F(RealNameTest, EveryWayToWriteItGivesOneName) {
    for (const std::string& way : {std::string("inner/file.txt"), std::string("./inner//file.txt"),
                                   std::string("inner/../inner/file.txt"), at("work/inner/file.txt")})
        EXPECT_EQ(realName(way), at("work/inner/file.txt")) << way;
}

TEST_F(RealNameTest, WhatIsNotThereYetIsNamedFromTheWorkingFolder) {
    EXPECT_EQ(realName("new.txt"), at("work/new.txt"));
    EXPECT_EQ(realName("gone/new.txt"), at("work/gone/new.txt"));
}

#ifndef _WIN32
TEST_F(RealNameTest, ALinkIsWhereItLeadsUnlessAskedForItself) {
    fs::create_symlink(dir_ / "work" / "inner", dir_ / "work" / "way");
    fs::create_symlink("file.txt", dir_ / "work" / "inner" / "second.txt");
    EXPECT_EQ(realName("way/file.txt"), at("work/inner/file.txt"));
    EXPECT_EQ(realName("way/second.txt"), at("work/inner/file.txt"));
    EXPECT_EQ(realName("way/second.txt", /*follow_last=*/false), at("work/inner/second.txt"));
    EXPECT_EQ(realName("way/file.txt", /*follow_last=*/false), at("work/inner/file.txt"));
}

// One check holds a file against many rules and asks for each name once; the next
// check asks again.
TEST_F(RealNameTest, AnAnswerIsKeptForAsLongAsNamesOnceLives) {
    {
        naab::platform::NamesOnce once;
        EXPECT_EQ(realName("later/file.txt"), at("work/later/file.txt"));
        fs::create_symlink(dir_ / "work" / "inner", dir_ / "work" / "later");
        {
            naab::platform::NamesOnce inner;
        }
        EXPECT_EQ(realName("later/file.txt"), at("work/later/file.txt"));
    }
    EXPECT_EQ(realName("later/file.txt"), at("work/inner/file.txt"));
}
#endif

// Where the disk says "inner" and "INNER" are one folder (most Macs), a file is
// read below an allowed folder by either name; where they are two, by one.
TEST_F(RealNameTest, AnAllowedFolderIsTheSameInOtherLetters) {
    naab::security::safe_fs::ReadOptions allowed;
    allowed.allowed_roots = {at("work/inner")};
    const auto read = [&](const std::string& path) {
        const auto got = naab::security::safe_fs::readRegularFile(path, allowed);
        return got.ok() ? got.content : "refused";
    };
    const bool one = fs::exists(dir_ / "work" / "INNER");
    if (!one) {
        fs::create_directories(dir_ / "work" / "INNER");
        std::ofstream(dir_ / "work" / "INNER" / "FILE.TXT") << "another";
    }
    EXPECT_EQ(read("inner/file.txt"), "x");
    EXPECT_EQ(read("INNER/FILE.TXT"), one ? "x" : "refused");
    EXPECT_EQ(read(at("work/INNER/FILE.TXT")), one ? "x" : "refused");
    std::ofstream(dir_ / "work" / "beside.txt") << "beside";
    EXPECT_EQ(read("INNER/../beside.txt"), "refused");
}

TEST_F(RealNameTest, ARelativePathStartsInTheFolderGiven) {
    EXPECT_EQ(realName(pathFrom(at("work/inner"), "file.txt")), at("work/inner/file.txt"));
    EXPECT_EQ(pathFrom("/elsewhere", at("work")), at("work"));
}

}  // namespace
