#pragma once
// naab-lang build and naab-lang inspect (src/cli/app_build.cpp).

#include "naab/app_image.h"

#include <string>
#include <vector>

namespace naab::cli {

// The arguments after `build` / `inspect`. The value is the exit status.
int buildApp(const std::vector<std::string>& args);
int inspectApp(const std::vector<std::string>& args);

// What is inside an app and what it runs under, for a person deciding whether to
// run it. Read from the contents alone: nothing is run and no rule is applied. A
// setting is shown as the first rules file that has it wrote it, so where a file
// it extends is stricter the run allows less than this says, never more.
// It names at most `most_files` of the files its program reads.
std::string describeApp(const app::Contents& c, std::size_t most_files = static_cast<std::size_t>(-1));

// The address the app sends its run record to, for the terminal; "" when it
// sends none.
std::string runRecordAddress(const app::Contents& c);

// Static summary of whether a packed app uses Python or external subprocesses,
// computed from its bundled sources (used to skip eager Python loading).
struct AppNeeds {
    bool python = true;
    bool subprocess = true;
};
AppNeeds appNeeds(const app::Contents& c);

}  // namespace naab::cli
