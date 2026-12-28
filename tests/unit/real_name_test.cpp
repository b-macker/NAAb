// platform::realName() and pathFrom(): the one name the rules know a file by
// (A396). What Windows and a Mac add is measured there, by
// tests/security/test_one_file_many_names.sh.
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "naab/platform.h"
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
#endif

TEST_F(RealNameTest, ARelativePathStartsInTheFolderGiven) {
    EXPECT_EQ(realName(pathFrom(at("work/inner"), "file.txt")), at("work/inner/file.txt"));
    EXPECT_EQ(pathFrom("/elsewhere", at("work")), at("work"));
}

}  // namespace
