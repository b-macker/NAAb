// Apart from its callers so that a new commit recompiles this file alone.
#include "naab/build_info.h"
#include "naab_build_info.inc"

namespace naab {

const char* buildCommit() { return NAAB_BUILD_COMMIT; }
const char* buildTime() { return NAAB_BUILD_TIME; }

}  // namespace naab
