#pragma once
// The value of a <<python>> block that runs through python3 instead of inside
// NAAb (python_api.h says when). The rule is the embedded executor's, so a
// program gives the same result either way: the block's last expression, else
// the text it printed, else null.

#include "naab/naab_val.h"
#include <string>

namespace naab {
namespace runtime {

// Python source, run as `python3 RUNNER BLOCK_FILE MARKER`. It runs the block
// as __main__, then writes a newline, MARKER, the last expression's value as
// one line of JSON and a newline to standard output.
extern const char* const kPythonBlockRunner;

// Takes that line out of `output`, leaving exactly what the block wrote, and
// returns the value. Null when the block ended before its value (sys.exit()),
// or ends in a statement. Throws for a value that cannot leave Python.
interpreter::NaabVal takePythonBlockValue(std::string& output, const std::string& marker);

// Both routes refuse a value nested deeper than 64 levels, in these words.
extern const char* const kPolyglotValueTooDeep;

} // namespace runtime
} // namespace naab
