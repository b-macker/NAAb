#pragma once

namespace naab {

// The commit this binary was compiled from ("<hash>", "<hash>-dirty" when the
// compiled sources differ from it, or "unknown") and when that source was first
// built. Stamped on every build by cmake/build_info.cmake.
const char* buildCommit();
const char* buildTime();

}  // namespace naab
