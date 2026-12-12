#pragma once
// Behavioural sequence detection for one stdlib call, shared by BOTH engines.
//
// The VM's method-call and member routes and the tree-walker's stdlib call
// each run the same two steps around the call: a pre-execution check that
// refuses the call when it would complete a pattern, and a record once it has
// returned. Both read one classification, include/naab/bsd_stdlib_events.h.
// These were the VM's alone (vm.cpp, anonymous namespace), so the tree-walker
// recorded no stdlib event and ten of the sixteen built-in patterns could
// never fire there, config_tampering -- the one HARD built-in -- among them
// (B11, F22).
//
// The caller ends the pre-execution scope (GovernanceEngine::
// endPreExecutionScope()) once the call has returned or thrown.

#include "naab/bsd_stdlib_events.h"
#include "naab/governance.h"

#include <string>

namespace naab {
namespace governance {

inline bool bsdStdlibEnabled(GovernanceEngine* gov) {
    return gov && gov->isActive() && gov->getRules().behavioral_sequences.enabled;
}

// The refusal message (a blocking refusal throws from enforce() first), or ""
// when the call may run.
inline std::string bsdStdlibPreCheck(GovernanceEngine* gov, const std::string& mod,
                                     const std::string& method, const std::string& first_arg,
                                     const std::string& file, int line) {
    if (!bsdStdlibEnabled(gov)) return "";
    const StdlibEventClass* c = stdlibEventClass(mod, method);
    if (!c || c->source == StdlibEventSource::None || !preCheckedEventType(c->type)) return "";
    return gov->checkPreExecution(c->type,
        stdlibEventDetail(*c, mod + "." + method, first_arg), file, line);
}

// Records the call once it has returned. A call whose module records its own
// event (agent.send) is left to the module.
inline void bsdStdlibRecord(GovernanceEngine* gov, const std::string& mod,
                            const std::string& method, const std::string& first_arg,
                            const std::string& file, int line) {
    if (!bsdStdlibEnabled(gov)) return;
    const StdlibEventClass* c = stdlibEventClass(mod, method);
    if (!c || c->source != StdlibEventSource::Vm) return;
    gov->emitEvent(c->type, stdlibEventDetail(*c, mod + "." + method, first_arg), file, line);
}

}  // namespace governance
}  // namespace naab
