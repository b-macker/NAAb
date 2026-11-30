#pragma once
// What agent.run_shape asks the VM running the program (Bundle 23 PR 2).
//
// The agent module is stdlib and cannot name the VM class, so the VM
// registers these once per process (as it does the debug hooks) and
// agent.run_shape calls them with naab::runtime::currentThreadVM().vm.
//
//   clause  -- evaluate one requires/ensures clause of a shape stage. The
//              clause was compiled with the entry program (Compiler::compile)
//              over the shape's field names, sorted; scope holds each field's
//              JSON text ("null" for an unset field). Only a clause that
//              evaluated to exactly true holds.
//   fn      -- call the entry program's DECLARED top-level function `name`
//              with one argument (JSON text), the way a native callback is
//              called. Never the globals table, never a module's table, never
//              a value the program passes (P1). The returned value must be
//              data (null, bool, int, float, string, list, dict); its JSON
//              text and taint come back. An empty arg_json only asks whether
//              the function exists and takes one argument (nothing runs).
//   entry   -- does this VM run the entry program itself? False for an
//              async fn's VM and a module's VM: their functions are copies
//              (or another file's), so a shape cannot bind to them there.
//   args_tainted -- is any argument of the stdlib call now running on this
//              VM tainted? (The VM's own record of it, callback_args_tainted_.)
//              run_shape's inputs take this taint.
//
// An exception the function or clause raises (a NAAb throw, a HARD block)
// propagates to the caller; nothing is caught here.

#include "naab/shape.h"

#include <map>
#include <string>

namespace naab {
namespace shape {

struct FnActorResult {
    enum class Status { Ok, NotFound, NotCallable, NotData };
    Status status = Status::NotFound;
    std::string json;      // canonical JSON text of the returned value (Ok)
    bool tainted = false;  // the returned value carries taint
    std::string detail;    // why not (NotCallable, NotData)
};

using ClauseHook = ClauseVerdict (*)(void* vm, const std::string& shape_name,
                                     const std::string& clause_text,
                                     const std::map<std::string, std::string>& scope);
using FnActorHook = FnActorResult (*)(void* vm, const std::string& fn_name,
                                      const std::string& arg_json, bool arg_tainted);
using EntryProgramHook = bool (*)(void* vm);
using ArgsTaintedHook = bool (*)(void* vm);

void setVMHooks(ClauseHook clause, FnActorHook fn, EntryProgramHook entry,
                ArgsTaintedHook args_tainted);
ClauseHook clauseHook();
FnActorHook fnActorHook();
EntryProgramHook entryProgramHook();
ArgsTaintedHook argsTaintedHook();

// The key a compiled stage clause is stored under.
inline std::string clauseKey(const std::string& shape_name, const std::string& clause_text) {
    return shape_name + '\x1f' + clause_text;
}

}  // namespace shape
}  // namespace naab
