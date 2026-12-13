// What a refusal record says it stopped (A297).
//
// A refusal's phase comes from the check that refused (ScopedRefusalPhase, the
// innermost wins); a refusal no check marks takes the run's stage. An engine
// starts UNKNOWN, so an entry point that never says where the program is
// (libnaab's Context::eval, the REPL) can never record a refusal as having
// prevented execution. `naab-lang run` declares the phase before the program
// (BEFORE), then marks it started (UNKNOWN) and finished (AFTER) -- that path is
// pinned by tests/governance_v4/test_refusal_phase.sh; this file pins what no
// CLI run can show: the default, and the scopes' nesting and restore.

#include <gtest/gtest.h>

#include "naab/governance.h"

#include <thread>

using naab::governance::GovernanceEngine;
using naab::governance::RefusalPhase;
using naab::governance::ScopedRefusalPhase;

TEST(RefusalPhase, AnEngineNoEntryPointMarkedReadsUnknown) {
    GovernanceEngine engine;
    EXPECT_EQ(engine.currentRefusalPhase(), RefusalPhase::Unknown);
}

TEST(RefusalPhase, TheStageDecidesAnUnmarkedRefusal) {
    GovernanceEngine engine;
    engine.markBeforeProgram();
    EXPECT_EQ(engine.currentRefusalPhase(), RefusalPhase::Before);
    engine.markProgramStarted();
    EXPECT_EQ(engine.currentRefusalPhase(), RefusalPhase::Unknown);
    engine.markProgramFinished();
    EXPECT_EQ(engine.currentRefusalPhase(), RefusalPhase::After);
}

TEST(RefusalPhase, TheInnermostMarkWinsAndEachScopeRestores) {
    GovernanceEngine engine;
    engine.markProgramStarted();
    {
        ScopedRefusalPhase outer(RefusalPhase::After);
        EXPECT_EQ(engine.currentRefusalPhase(), RefusalPhase::After);
        {
            ScopedRefusalPhase inner(RefusalPhase::Before);
            EXPECT_EQ(engine.currentRefusalPhase(), RefusalPhase::Before);
        }
        EXPECT_EQ(engine.currentRefusalPhase(), RefusalPhase::After);
    }
    EXPECT_EQ(engine.currentRefusalPhase(), RefusalPhase::Unknown);
}

TEST(RefusalPhase, AMarkBelongsToItsOwnThread) {
    GovernanceEngine engine;
    engine.markProgramStarted();
    ScopedRefusalPhase here(RefusalPhase::Before);
    RefusalPhase seen = RefusalPhase::Before;
    std::thread t([&] { seen = engine.currentRefusalPhase(); });
    t.join();
    EXPECT_EQ(seen, RefusalPhase::Unknown);
    EXPECT_EQ(engine.currentRefusalPhase(), RefusalPhase::Before);
}
