// A <<python>> block run through python3 as a separate process (A364): the text
// it printed is its value when it has no other, and takeTextGivenAsValue() hands
// that text back once, to the thread that ran the block.
//
// One executor serves every async function. With one buffer for all of them, a
// block that ended between another's run and its question took that one's text:
// 11 of 32 runs of 256 async blocks lost a line (observed, the buffer made a
// plain static). A NAAb program shows that only by chance, so the order is
// forced here.
#include <gtest/gtest.h>

#include <cstdlib>
#include <string>
#include <thread>

#include "naab/generic_subprocess_executor.h"
#include "naab/governance.h"
#include "naab/sandbox.h"

namespace {

#ifdef _WIN32
constexpr const char* kNoOutput = " >nul 2>&1";
#else
constexpr const char* kNoOutput = " >/dev/null 2>&1";
#endif

bool havePython3() {
    static const bool yes =
        std::system((std::string("python3 -c \"print(1)\"") + kNoOutput).c_str()) == 0;
    return yes;
}

naab::runtime::GenericSubprocessExecutor pythonExecutor() {
    return naab::runtime::GenericSubprocessExecutor("python", "python3 {}", ".py");
}

}  // namespace

TEST(PythonThroughPython3, PrintedTextIsHandedBackOnce) {
    if (!havePython3()) GTEST_SKIP() << "UNMEASURABLE: no python3 on PATH";
    auto ex = pythonExecutor();
    const auto value = ex.executeWithReturn("print('one')");
    ASSERT_TRUE(value.isString());
    EXPECT_EQ(value.asString(), "one");
    EXPECT_EQ(ex.takeTextGivenAsValue(), "one\n");
    EXPECT_EQ(ex.takeTextGivenAsValue(), "");
}

TEST(PythonThroughPython3, ABlockWithAValueLeavesNoTextBehind) {
    if (!havePython3()) GTEST_SKIP() << "UNMEASURABLE: no python3 on PATH";
    auto ex = pythonExecutor();
    ex.executeWithReturn("print('left over')");        // its text is not asked for
    const auto value = ex.executeWithReturn("print('beside')\n5");
    ASSERT_TRUE(value.isInt());
    EXPECT_EQ(value.asInt(), 5);
    EXPECT_EQ(ex.takeTextGivenAsValue(), "");
    EXPECT_NE(ex.getCapturedOutput().find("beside"), std::string::npos);
}

TEST(PythonThroughPython3, AnotherThreadsBlockDoesNotTakeThisOnesText) {
    if (!havePython3()) GTEST_SKIP() << "UNMEASURABLE: no python3 on PATH";
    auto ex = pythonExecutor();
    ex.executeWithReturn("print('mine')");
    std::string theirs;
    std::thread other([&] {
        ex.executeWithReturn("print('theirs')");
        theirs = ex.takeTextGivenAsValue();
    });
    other.join();
    EXPECT_EQ(theirs, "theirs\n");
    EXPECT_EQ(ex.takeTextGivenAsValue(), "mine\n");
}

#ifndef _WIN32
// A block that would be held to less as a separate program is refused under
// enforce. A thread that holds no engine of its own answers to the run's, as
// it does for Python inside NAAb (A281); every route in naab-lang carries the
// engine, so only this shows it.
TEST(PythonThroughPython3, AThreadWithoutAnEngineAnswersToTheRuns) {
    if (!havePython3()) GTEST_SKIP() << "UNMEASURABLE: no python3 on PATH";
    auto askElsewhere = [] {
        std::string said = "ran";
        std::thread other([&] {
            // A sandbox of the thread's own: other tests in this process set
            // the shared one, and the refusal reads the rules from it.
            auto config = naab::security::SandboxConfig::fromPermissionLevel(
                naab::security::PermissionLevel::ELEVATED);
            config.blocked_hosts.push_back("example.com");
            naab::security::ScopedSandbox sandbox(config);
            if (naab::governance::GovernanceEngine::getCurrent()) { said = "has an engine"; return; }
            auto ex = pythonExecutor();
            try { ex.executeWithReturn("40 + 2"); }
            catch (const std::exception& e) { said = e.what(); }
        });
        other.join();
        return said;
    };
    EXPECT_EQ(askElsewhere(), "ran");   // control: no engine in the process
    naab::governance::GovernanceEngine engine;
    ASSERT_TRUE(engine.loadFromString(
        R"({"version": "5.0", "mode": "enforce"})"));
    naab::governance::GovernanceEngine::setCurrent(&engine);
    const std::string said = askElsewhere();
    naab::governance::GovernanceEngine::setCurrent(nullptr);
    EXPECT_NE(said.find("Python is a separate program"), std::string::npos) << said;
}
#endif
