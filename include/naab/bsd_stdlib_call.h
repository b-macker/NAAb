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
// This header classifies only; each engine calls checkPreExecution() and
// emitEvent() itself, and ends the pre-execution scope (GovernanceEngine::
// endPreExecutionScope()) once the call has returned or thrown.

#include "naab/bsd_stdlib_events.h"
#include "naab/governance.h"

#include <optional>
#include <string>

namespace naab {
namespace governance {

inline bool bsdStdlibEnabled(GovernanceEngine* gov) {
    return gov && gov->isActive() && gov->getRules().behavioral_sequences.enabled;
}

// One stdlib call's event: its type and detail.
struct StdlibBsdEvent {
    RuntimeEventType type;
    std::string detail;
};

// The event a call is checked as BEFORE it runs (checkPreExecution), if any.
// The caller makes the engine call in its own file, so the pre-dispatch
// enumeration (tools/codemap/predispatch_checks.txt) sees each dispatcher
// run the check.
inline std::optional<StdlibBsdEvent> bsdStdlibPreCheckEvent(
        const std::string& mod, const std::string& method, const std::string& first_arg) {
    const StdlibEventClass* c = stdlibEventClass(mod, method);
    if (!c || c->source == StdlibEventSource::None || !preCheckedEventType(c->type))
        return std::nullopt;
    return StdlibBsdEvent{c->type, stdlibEventDetail(*c, mod + "." + method, first_arg)};
}

// The event recorded once the call has returned (emitEvent), if any. A call
// whose module records its own event (agent.send) is left to the module.
inline std::optional<StdlibBsdEvent> bsdStdlibRecordEvent(
        const std::string& mod, const std::string& method, const std::string& first_arg) {
    const StdlibEventClass* c = stdlibEventClass(mod, method);
    if (!c || c->source != StdlibEventSource::Vm) return std::nullopt;
    return StdlibBsdEvent{c->type, stdlibEventDetail(*c, mod + "." + method, first_arg)};
}

}  // namespace governance
}  // namespace naab
