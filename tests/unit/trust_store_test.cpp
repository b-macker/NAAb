// The system key store's own rules (A332): what makes /etc/naab/trusted-keys
// absent, usable or refused. The path and owner are arguments here; the suite
// tests/security/test_system_key_store.sh judges the real path in a namespace.
#include "naab/trust_store.h"

#include <gtest/gtest.h>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using naab::security::detail::SystemStoreState;
using naab::security::detail::inspectSystemStore;

namespace {
class SystemStore : public ::testing::Test {
protected:
    void SetUp() override {
        char tmpl[] = "/tmp/naab_ts_XXXXXX";
        ASSERT_NE(mkdtemp(tmpl), nullptr);
        root_ = tmpl;
        parent_ = root_ + "/naab";
        store_ = parent_ + "/trusted-keys";
        fs::create_directories(store_);
        chmod(parent_.c_str(), 0755);
        chmod(store_.c_str(), 0755);
    }
    void TearDown() override { std::error_code ec; fs::remove_all(root_, ec); }
    void file(const std::string& name, mode_t mode = 0644) {
        std::ofstream(store_ + "/" + name) << "x";
        chmod((store_ + "/" + name).c_str(), mode);
    }
    SystemStoreState state(unsigned owner = getuid()) {
        problem_.clear();
        return inspectSystemStore(store_, owner, problem_);
    }
    std::string root_, parent_, store_, problem_;
};
}  // namespace

// A339: once the store's place is settled, neither the environment nor the
// working directory moves it. In a child process, because it is settled for the
// life of one; exit 7 is a machine whose system store decides instead.
TEST(TrustStorePlace, StaysWhereItWasWhenSettled) {
    auto place = [](bool settle) {
        if (!naab::security::TrustStore::systemStoreProblem().empty()) _exit(7);
        setenv("NAAB_TRUST_STORE_DIR", "rel/keys", 1);
        const std::string here = fs::current_path().string() + "/rel/keys";
        if (naab::security::TrustStore::getStorePath() != "rel/keys") _exit(7);
        if (settle) naab::security::TrustStore::pinStorePath();
        setenv("NAAB_TRUST_STORE_DIR", "/elsewhere", 1);
        setenv("HOME", "/elsewhere-too", 1);
        if (chdir("/") != 0) _exit(8);
        naab::security::TrustStore::pinStorePath();  // again: changes nothing once settled
        const std::string now = naab::security::TrustStore::getStorePath();
        _exit(now == here ? 0 : now == "/elsewhere" ? 1 : 2);
    };
    EXPECT_EXIT(place(true), ::testing::ExitedWithCode(0), "");
    EXPECT_EXIT(place(false), ::testing::ExitedWithCode(1), "");  // control: not settled, it moves
}

TEST_F(SystemStore, MissingOrWithoutAKeyIsAbsent) {
    EXPECT_EQ(state(), SystemStoreState::Absent);           // exists, no key
    file("README");
    EXPECT_EQ(state(), SystemStoreState::Absent);
    store_ += "-nowhere";
    EXPECT_EQ(state(), SystemStoreState::Absent);
    EXPECT_EQ(problem_, "");
}

TEST_F(SystemStore, OwnedAndClosedWithAKeyIsActive) {
    file("a.pub");
    file("a.meta.json");
    EXPECT_EQ(state(), SystemStoreState::Active) << problem_;
}

TEST_F(SystemStore, AnythingAnotherUserCouldWriteIsUnusable) {
    file("a.pub");
    for (const std::string& p : {store_, parent_, store_ + "/a.pub"}) {
        const mode_t was = fs::is_directory(p) ? 0755 : 0644;
        for (mode_t extra : {0020, 0002}) {
            chmod(p.c_str(), was | extra);
            EXPECT_EQ(state(), SystemStoreState::Unusable) << p << " " << std::oct << extra;
            EXPECT_NE(problem_.find(p), std::string::npos) << problem_;
        }
        chmod(p.c_str(), was);
    }
    file("a.meta.json", 0666);   // what the key may sign is read from here
    EXPECT_EQ(state(), SystemStoreState::Unusable);
    chmod((store_ + "/a.meta.json").c_str(), 0644);
    EXPECT_EQ(state(), SystemStoreState::Active) << problem_;
}

TEST_F(SystemStore, AnotherOwnerIsUnusable) {
    file("a.pub");
    EXPECT_EQ(state(getuid() + 1), SystemStoreState::Unusable);
    EXPECT_NE(problem_, "");
}

TEST_F(SystemStore, ALinkIsUnusable) {
    file("a.pub");
    const std::string real = parent_ + "/real";
    fs::rename(store_, real);
    fs::create_directory_symlink(real, store_);
    EXPECT_EQ(state(), SystemStoreState::Unusable) << "the store is a link";
    fs::remove(store_);
    fs::rename(real, store_);
    fs::rename(store_ + "/a.pub", root_ + "/a.pub");
    fs::create_symlink(root_ + "/a.pub", store_ + "/a.pub");
    EXPECT_EQ(state(), SystemStoreState::Unusable) << "a key is a link";
}
#endif  // !_WIN32
