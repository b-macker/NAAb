// A281 (Bundle 22 PR 4): embedded Python asked for on a thread that holds no
// governance engine of its own runs on a confined partner thread with the
// run's engine -- the fallback the audit hook already makes for a thread a
// block starts (A85) -- not on the caller, unconfined.
//
// No route in naab-lang reaches a thread without the engine today (traced:
// the VM, VM async workers and the agent pool carry it), so this is the only
// test of the branch. Each arm runs in its own process (a death-test child,
// "threadsafe" style re-executes the binary): confining a thread cannot be
// undone, and once any thread is confined the audit hook refuses ctypes and
// outside extension modules process-wide, which must not reach the other tests.
//
// Kill table (naab_unit_tests rebuilt; observed 2026-12-11):
//   P-M1  the getProcessCurrent() fallback removed -> NoEngineThreadRunsConfined
//         red ("WHERE=10": the block ran on the caller, unconfined);
//         UngovernedProcessRunsOnCaller stays green, as it must.
// UngovernedProcessRunsOnCaller is the control: a process that never made an
// engine current confines nothing, so a fallback that confined everything
// would fail it.
//
// UNMEASURABLE (skipped, said so) without Landlock: the governed-thread
// control would not confine either, and an arm that cannot confine anything
// measures nothing.

#include "naab/governance.h"
#include "naab/landlock.h"
#include "naab/python_confinement.h"
#include "naab/python_interpreter_manager.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <thread>

using naab::governance::GovernanceEngine;

namespace {

constexpr const char* kEnforce =
    R"({"version": "3.0", "mode": "enforce",
        "capabilities": {"filesystem": {"mode": "write"}, "shell": {"enabled": false}}})";

// Where did `work` run, relative to the thread that asked?
enum Where { kOnCaller = 10, kOnPartner = 11, kDidNotRun = 12 };

int runFrom(std::thread::id caller) {
    std::thread::id ran;
    bool did = false;
    naab::pyconf::runEmbeddedPython([&] {
        ran = std::this_thread::get_id();
        did = true;
    });
    if (!did) return kDidNotRun;
    return ran == caller ? kOnCaller : kOnPartner;
}

// Child body: the control on a governed thread, then the subject on a thread
// with no engine of its own. Exits with a code the parent reads.
[[noreturn]] void childNoEngineThread() {
    naab::runtime::PythonInterpreterManager::initialize();
    GovernanceEngine engine;
    if (!engine.loadFromString(kEnforce)) std::_Exit(2);
    GovernanceEngine::setCurrent(&engine);

    // Control: the governed main thread's block runs on a partner.
    const unsigned long before = naab::pyconf::partnersStarted();
    if (runFrom(std::this_thread::get_id()) != kOnPartner ||
        naab::pyconf::partnersStarted() == before) {
        std::fprintf(stderr, "CONTROL: a governed thread's block did not run confined\n");
        std::_Exit(3);
    }

    // Subject: a thread that never had an engine made current.
    int where = 0;
    std::thread t([&] {
        if (GovernanceEngine::getCurrent() != nullptr) { where = 4; return; }
        where = runFrom(std::this_thread::get_id());
    });
    t.join();
    std::fprintf(stderr, "WHERE=%d\n", where);
    std::_Exit(where == kOnPartner ? 0 : 1);
}

// Child body: a process where no engine was ever made current runs the block
// on the caller -- the fallback has nothing to fall back to, and an
// ungoverned process confines nothing.
[[noreturn]] void childUngovernedProcess() {
    naab::runtime::PythonInterpreterManager::initialize();
    if (GovernanceEngine::getProcessCurrent() != nullptr) std::_Exit(4);
    const int where = runFrom(std::this_thread::get_id());
    std::fprintf(stderr, "WHERE=%d\n", where);
    std::_Exit(where == kOnCaller ? 0 : 1);
}

bool landlockHere() { return naab::oscage::support().abi >= 1; }

}  // namespace

TEST(PythonConfinement, NoEngineThreadRunsConfined) {
    if (!landlockHere())
        GTEST_SKIP() << "UNMEASURABLE: no Landlock here ("
                     << naab::oscage::support().reason << ")";
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_EXIT(childNoEngineThread(), ::testing::ExitedWithCode(0), "WHERE=11");
}

TEST(PythonConfinement, UngovernedProcessRunsOnCaller) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_EXIT(childUngovernedProcess(), ::testing::ExitedWithCode(0), "WHERE=10");
}
