#pragma once

// Feature flags
#define NAAB_ENABLE_STRUCT_TYPES 1

// Version strings. This file is included ahead of the header CMake generates
// from config.h.in, so a commit or build time written here is what every binary
// printed ("dev", the last release's date). Those are in naab/build_info.h.
#define NAAB_VERSION_STRING "2.0.2"
#define NAAB_API_VERSION "1.0"
#define NAAB_DATABASE_PATH "naab.db"

