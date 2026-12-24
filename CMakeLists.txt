cmake_minimum_required(VERSION 3.15)

# Project with semantic versioning
project(naab_lang
    VERSION 2.0.3
    DESCRIPTION "NAAb Block Assembly Language"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 17)

find_package(Threads REQUIRED)
include(GNUInstallDirs)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
    add_compile_options(/W3 /permissive- /utf-8
        /wd4101   # unreferenced local variable (common in catch blocks)
        /wd4244   # conversion, possible loss of data (common with int/size_t)
        /wd4267   # conversion from size_t to smaller type
        /wd4996   # deprecated POSIX function names
    )
else()
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra")
endif()

if(WIN32)
    add_compile_definitions(_WIN32_WINNT=0x0A00 NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# Required for building libnaab as a SHARED library: all static libs must be
# compiled with -fPIC so their code can be linked into a position-independent DSO.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ============================================================================
# Sanitizer Build Options (Week 1: Security Hardening Sprint)
# ============================================================================
option(ENABLE_ASAN "Enable AddressSanitizer" OFF)
option(ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer" OFF)
option(ENABLE_MSAN "Enable MemorySanitizer" OFF)
option(ENABLE_TSAN "Enable ThreadSanitizer" OFF)

# AddressSanitizer (memory errors: use-after-free, buffer overflow, leaks)
if(ENABLE_ASAN)
    add_compile_options(-fsanitize=address -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=address)
    message(STATUS "🔍 AddressSanitizer enabled")
endif()

# UndefinedBehaviorSanitizer (undefined behavior: null deref, integer overflow, etc.)
if(ENABLE_UBSAN)
    add_compile_options(-fsanitize=undefined -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=undefined)
    message(STATUS "🔍 UndefinedBehaviorSanitizer enabled")
endif()

# MemorySanitizer (uninitialized reads)
if(ENABLE_MSAN)
    add_compile_options(-fsanitize=memory -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=memory)
    message(STATUS "🔍 MemorySanitizer enabled")
endif()

# ThreadSanitizer (data races)
if(ENABLE_TSAN)
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=thread)
    message(STATUS "🔍 ThreadSanitizer enabled")
endif()

# MEASUREMENT BUILD ONLY: gcov instrumentation for `codemap coverage` (which
# test executes which function). Build it in its own directory, never in build/:
#   cmake -S . -B build-cov -DNAAB_COVERAGE=ON && make -C build-cov naab-lang naab-gov -j4
# Placed before every target: add_*_options reach only targets defined after
# them. _exit/_Exit are wrapped so the counters are written before a HARD block's
# _exit(3) -- see src/testing/coverage_exit.c. GCC only (libgcov's __gcov_dump).
option(NAAB_COVERAGE "Measurement-only: gcov instrumentation for codemap coverage" OFF)
if(NAAB_COVERAGE)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        message(FATAL_ERROR "NAAB_COVERAGE needs GCC (gcov, __gcov_dump); this compiler is ${CMAKE_CXX_COMPILER_ID}")
    endif()
    message(WARNING "NAAB_COVERAGE is ON: an instrumented, slower build for codemap coverage only")
    add_compile_options(--coverage -O0 -g)
    add_link_options(--coverage)
    # the _exit wrap is linked into naab-lang and naab-gov only (after their
    # definitions, below): a shared library linked with --wrap would need
    # __wrap__exit from whatever process loads it (the Python binding's does not)
endif()

# ============================================================================
# Advanced Security Options (Phase 1: Path to 97%)
# ============================================================================
option(ENABLE_CFI "Enable Control Flow Integrity" OFF)
option(ENABLE_HARDENING "Enable additional hardening flags" ON)

# Control Flow Integrity (CFI) - prevents control flow hijacking
if(ENABLE_CFI)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        add_compile_options(-fsanitize=cfi -flto -fvisibility=hidden)
        add_link_options(-fsanitize=cfi -flto)
        message(STATUS "🛡️  Control Flow Integrity (CFI) enabled")
    else()
        message(WARNING "CFI requires Clang compiler")
    endif()
endif()

# Hardening flags (enabled by default, GCC/Clang only)
if(ENABLE_HARDENING AND NOT MSVC)
    # Stack protection
    add_compile_options(-fstack-protector-strong)

    # Position-independent code for ASLR
    # CMAKE_POSITION_INDEPENDENT_CODE=ON (line 33) already adds -fPIC globally,
    # which is a superset of -fPIE. We only need -pie for the linker on executables
    # (-pie conflicts with -shared, so we scope it to CMAKE_EXE_LINKER_FLAGS).
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -pie")

    # Fortify source (buffer overflow detection) — requires -O1+, inactive in Debug
    if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
        add_compile_definitions(_FORTIFY_SOURCE=2)
    endif()

    # Integer conversion warnings
    add_compile_options(
        -Wconversion
        -Wsign-conversion
        -Wnarrowing
    )

    # Additional security warnings
    add_compile_options(
        -Wformat=2
        -Wformat-security
        -Werror=format-security
    )

    message(STATUS "🛡️  Hardening flags enabled (stack protection, PIE, fortify, conversion warnings)")
endif()

# Extract git information for build metadata
execute_process(
    COMMAND git rev-parse --short HEAD
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE GIT_COMMIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)

execute_process(
    COMMAND git describe --tags --always --dirty
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE GIT_DESCRIBE
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)

# Provide defaults if git is not available
if(NOT GIT_COMMIT_HASH)
    set(GIT_COMMIT_HASH "unknown")
endif()

if(NOT GIT_DESCRIBE)
    set(GIT_DESCRIBE "v${PROJECT_VERSION}")
endif()

# Build timestamp (UTC)
string(TIMESTAMP BUILD_TIMESTAMP "%Y%m%d.%H%M%S" UTC)

# Version variables
set(NAAB_VERSION_MAJOR ${PROJECT_VERSION_MAJOR})
set(NAAB_VERSION_MINOR ${PROJECT_VERSION_MINOR})
set(NAAB_VERSION_PATCH ${PROJECT_VERSION_PATCH})
set(NAAB_VERSION_STRING "${PROJECT_VERSION}")
set(NAAB_GIT_HASH "${GIT_COMMIT_HASH}")
set(NAAB_BUILD_TIMESTAMP "${BUILD_TIMESTAMP}")
set(NAAB_VERSION_FULL "${PROJECT_VERSION}+${BUILD_TIMESTAMP}.${GIT_COMMIT_HASH}")

message(STATUS "======================================")
message(STATUS "NAAb Block Assembly Language")
message(STATUS "Version: ${NAAB_VERSION_STRING}")
message(STATUS "Git: ${NAAB_GIT_HASH}")
message(STATUS "Build: ${NAAB_BUILD_TIMESTAMP}")
message(STATUS "======================================")

# Add external libraries from blocks
message(STATUS "Adding external dependencies...")

# Abseil (from blocks)
add_subdirectory(external/abseil-cpp EXCLUDE_FROM_ALL)
message(STATUS "  ✓ Abseil C++ library")

# RE2 (pinned submodule, BSD-3): linear-time matching for naab::rx (A89). It
# finds the abseil above as targets, so no find_package; its install and test
# targets are off -- it is linked statically into naab_rx only.
set(RE2_INSTALL OFF CACHE BOOL "" FORCE)
set(RE2_BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory(external/re2 EXCLUDE_FROM_ALL)
# The default build sets no build type, so RE2 would compile at -O0, and its
# pattern compiler then dominates a governed run: every process compiles the
# engine's pattern tables once, and test_langconform.sh, which starts thousands
# of processes, took 616 s against master's 366 s locally; with this, 161 s
# (A89). Optimise this one
# vendored library in that build; NAAb's own code keeps its flags, and a build
# that names a type (Release, Debug) is left as it asked.
if(NOT CMAKE_BUILD_TYPE AND NOT MSVC)
    target_compile_options(re2 PRIVATE -O2)
endif()
message(STATUS "  ✓ RE2 regular expressions")

# fmt (from blocks)
add_subdirectory(external/fmt EXCLUDE_FROM_ALL)
message(STATUS "  ✓ fmt formatting library")

# spdlog (from blocks)
add_subdirectory(external/spdlog EXCLUDE_FROM_ALL)
message(STATUS "  ✓ spdlog logging library")

# toml++ (for formatter configuration)
add_subdirectory(external/tomlplusplus EXCLUDE_FROM_ALL)
message(STATUS "  ✓ toml++ TOML parser")

# SQLite3 for block registry
find_package(SQLite3 REQUIRED)
if(SQLite3_FOUND)
    # CMake 4.3+ provides SQLite3::SQLite3; older versions only have SQLite::SQLite3
    if(NOT TARGET SQLite3::SQLite3 AND TARGET SQLite::SQLite3)
        add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
    endif()
    message(STATUS "  ✓ SQLite3 (block registry support)")
else()
    message(FATAL_ERROR "SQLite3 required for block loading")
endif()

# Python3 for Python block execution
find_package(Python3 COMPONENTS Interpreter Development QUIET)
if(Python3_FOUND)
    message(STATUS "  ✓ Python ${Python3_VERSION} (Python block execution)")
    include_directories(${Python3_INCLUDE_DIRS})

    # Check for pybind11
    execute_process(
        COMMAND ${Python3_EXECUTABLE} -m pybind11 --includes
        OUTPUT_VARIABLE PYBIND11_INCLUDES
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE PYBIND11_RESULT
    )
    if(PYBIND11_RESULT EQUAL 0)
        message(STATUS "  ✓ pybind11 (C++/Python binding)")
        # Parse include flags
        string(REPLACE " " ";" PYBIND11_INCLUDE_LIST ${PYBIND11_INCLUDES})
        foreach(INCLUDE_FLAG ${PYBIND11_INCLUDE_LIST})
            string(REPLACE "-I" "" INCLUDE_DIR ${INCLUDE_FLAG})
            include_directories(${INCLUDE_DIR})
        endforeach()
        set(HAVE_PYBIND11 TRUE)
    else()
        message(STATUS "  ⚠ pybind11 not found (a <<python>> block runs as a separate python3)")
        set(HAVE_PYBIND11 FALSE)
    endif()
else()
    message(STATUS "  ⚠ Python3 not found (a <<python>> block runs as a separate python3)")
    set(HAVE_PYBIND11 FALSE)
endif()

# OpenSSL for crypto functions
find_package(CURL QUIET)
if(CURL_FOUND)
    set(NAAB_CURL_LIB CURL::libcurl)
    message(STATUS "  ✓ CURL ${CURL_VERSION_STRING}")
else()
    set(NAAB_CURL_LIB curl)
    message(STATUS "  ⚠ CURL package not found, trying -lcurl")
endif()

find_package(OpenSSL QUIET)
if(OPENSSL_FOUND)
    message(STATUS "  ✓ OpenSSL ${OPENSSL_VERSION} (crypto stdlib functions)")
else()
    message(STATUS "  ⚠ OpenSSL not found (crypto hash functions disabled)")
endif()

# libffi for dynamic C++ function calling
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(FFI QUIET libffi)
    if(FFI_FOUND)
        message(STATUS "  ✓ libffi ${FFI_VERSION} (dynamic C++ function calling)")
    else()
        message(STATUS "  ⚠ libffi not found (C++ executor limited to hardcoded signatures)")
    endif()
else()
    message(STATUS "  ⚠ pkg-config not found (cannot detect libffi)")
endif()

# Rust for Rust block execution (Phase 3.1-3.3)
# Enable Rust support unconditionally (FFI implemented, executor ready)
set(HAVE_RUST TRUE)
message(STATUS "  ✓ Rust FFI implemented (Rust block execution enabled)")

# Include directories
include_directories(include)
include_directories(external/abseil-cpp)
include_directories(external/fmt/include)
include_directories(external/spdlog/include)
include_directories(external/cpp-httplib)

# Configuration for block paths — platform-aware
if(WIN32)
    set(NAAB_BLOCKS_PATH "$ENV{APPDATA}/.naab/blocks/library")
    set(NAAB_DATABASE_PATH "$ENV{APPDATA}/.naab/data/naab.db")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Android" OR DEFINED ENV{ANDROID_ROOT})
    set(NAAB_BLOCKS_PATH "/storage/emulated/0/Download/.naab/naab/blocks/library")
    set(NAAB_DATABASE_PATH "/storage/emulated/0/Download/.naab/naab/data/naab.db")
else()
    set(NAAB_BLOCKS_PATH "$ENV{HOME}/.naab/blocks/library")
    set(NAAB_DATABASE_PATH "$ENV{HOME}/.naab/data/naab.db")
endif()

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/include/naab/config.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/include/naab/config.h"
)
include_directories("${CMAKE_CURRENT_BINARY_DIR}/include")

message(STATUS "Building NAAb interpreter components...")

# Lexer library
add_library(naab_lexer
    src/lexer/lexer.cpp
)
target_link_libraries(naab_lexer
    absl::strings
    absl::flat_hash_map
)
message(STATUS "  ✓ Lexer library")

# Parser library (assemble from LLVM blocks)
add_library(naab_parser
    src/parser/parser.cpp
    src/parser/ast_nodes.cpp
    src/parser/error_hints.cpp
    src/parser/contract_expr.cpp    # contracts.<fn>.requires/ensures: parse + purity whitelist
)
target_link_libraries(naab_parser
    naab_lexer
    absl::flat_hash_map
    absl::statusor
)
message(STATUS "  ✓ Parser library (from LLVM blocks)")
message(STATUS "  ✓ Parser error hints (Phase 4.2)")

# Semantic analyzer (use Clang type checker blocks)
add_library(naab_semantic
    src/semantic/symbol_table.cpp
    src/semantic/type_checker.cpp
    src/semantic/type_system.cpp  # Type system implementation
    src/semantic/error_reporter.cpp
    src/semantic/error_helpers.cpp
    src/semantic/suggestion_system.cpp  # Phase 4.1: Enhanced error suggestions
    src/semantic/composition_validator.cpp  # Phase 4.3: Validation command
)
target_link_libraries(naab_semantic
    naab_parser
    absl::flat_hash_map
    fmt::fmt
)
message(STATUS "  ✓ Semantic analyzer (from Clang blocks)")
message(STATUS "  ✓ Type checker")
message(STATUS "  ✓ Error reporter")
message(STATUS "  ✓ Error helpers (fuzzy matching)")

# Analyzer library (Polyglot Optimization System)
add_library(naab_analyzer
    src/analyzer/lexical_detector.cpp
    src/analyzer/syntactic_analyzer.cpp
    src/analyzer/semantic_analyzer.cpp
    src/analyzer/detection_types.cpp
    src/analyzer/language_mismatch_detector.cpp
    src/analyzer/language_scorer.cpp
    src/analyzer/task_pattern_detector.cpp
    # src/analyzer/performance_optimizer.cpp  # Dead code: 0 external references (audit round 2)
)
target_link_libraries(naab_analyzer
    fmt::fmt
)
message(STATUS "  ✓ Code analyzer (polyglot optimization + performance)")

# Formatter library (Phase 4.2: Auto-formatter)
add_library(naab_formatter
    src/formatter/formatter.cpp
    src/formatter/style_config.cpp
)
target_link_libraries(naab_formatter
    naab_parser
    naab_lexer
    fmt::fmt
    tomlplusplus::tomlplusplus
)
message(STATUS "  ✓ Formatter library (auto-formatter)")

# Linter library (Phase 4.2: Code quality hints)
add_library(naab_linter
    src/linter/llm_patterns.cpp
    src/linter/quality_hints.cpp
)
target_link_libraries(naab_linter
    naab_parser
    fmt::fmt
)
message(STATUS "  ✓ Linter library (quality hints)")

# Debugger library
add_library(naab_debugger
    src/debugger/debugger.cpp
)
target_link_libraries(naab_debugger
    absl::flat_hash_map
    fmt::fmt
)
message(STATUS "  ✓ Debugger")

# Security library (Phase 1: Security Hardening + Phase 3: Sandboxing)
add_library(naab_security
    src/runtime/resource_limits.cpp
    src/runtime/input_validator.cpp
    src/runtime/crypto_utils.cpp
    src/runtime/audit_logger.cpp
    src/runtime/sandbox.cpp
    src/runtime/governance_engine.cpp        # Governance engine core (init, enforce, recordPass)
    src/runtime/governance_config.cpp       # Governance config (loadFromJson, applyEnvironment)
    src/runtime/governance_checks.cpp       # Governance checks (checkFileAccess, etc.)
    src/runtime/capability_manifest.cpp     # The signed capability manifest's file format (Bundle 11)
    src/runtime/policy_probes.cpp           # Requests judged by the gates (ratchet harness, naab-gov diff)
    src/runtime/language_descriptors.cpp    # The one language table (aliases, comment syntax)
    src/runtime/code_spelling.cpp           # One name in every fixed spelling a language reads (ban lists)
    src/runtime/score_accumulator.cpp      # ScoreAccumulator — script-facing scoring math
    src/runtime/agent_provider.cpp         # Shared LLM API calling layer (Gemini/Anthropic)
    src/runtime/finding_parser.cpp         # Shared FINDING/VERDICT line parser
    src/runtime/agent_review.cpp           # Agent review engine (detection → validation → scoring)
    src/runtime/governance_reports.cpp      # Governance reports (audit, hooks, plugins)
    src/runtime/telemetry_forwarder.cpp    # Telemetry webhook/SIEM forwarder
    src/runtime/env_snapshot.cpp           # The one load-time environment snapshot (env_snapshot.h)
    src/runtime/curl_egress.cpp            # Shared curl proxy/CA/SSRF settings for every outbound connection
    src/runtime/project_context.cpp          # Project context awareness (LLM files, linters, manifests)
    src/runtime/governance_guidance.cpp      # Live guidance (docs/plan-live-guidance.md)
    src/runtime/os_confinement.cpp           # OS confinement of child processes: the policy (Bundle 24 PR 3)
    src/runtime/landlock.cpp                 # Linux Landlock mechanics (naab/landlock.h)
    src/runtime/run_history.cpp              # Run history (Bundle 20): what earlier runs refused
    src/runtime/guidance_efficacy.cpp        # Guidance efficacy (Bundle 20 PR 4), read after the run
    src/runtime/utf8_text.cpp                # Evidence text is valid UTF-8 (A207)
    src/runtime/claim_reader.cpp             # The claim reader shared by S19 and S24 (Bundle 20 PR 5)
    src/runtime/shape.cpp                    # Pipeline shapes: the pure core (Bundle 23 PR 2)
    src/utils/safe_regex.cpp                # Phase 1 Item 7: Regex timeout protection
    src/runtime/tamper_evident_logger.cpp    # Phase 1 Item 8: Tamper-evident logging
    src/runtime/ffi_callback_validator.cpp   # Phase 1 Item 9: FFI callback safety
    src/runtime/ffi_async_callback.cpp       # Phase 1 Item 10: FFI async callback safety
    src/runtime/error_sanitizer.cpp          # V-ERR-002: error message redaction (wired R11)
    src/runtime/trust_store.cpp              # V-SC-009: Ed25519 trust store for governance signing
    src/runtime/behavioral_sequence.cpp      # BSD + CDD: Behavioral Sequence Detection & Context Drift
)
target_include_directories(naab_security PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include
)
target_link_libraries(naab_security
    naab_analyzer
    naab_parser    # governance_config.cpp parses contract clauses (contract_expr.h)
    naab_runtime   # governance_engine.cpp calls writeFileSecure (secure_file.cpp).
                   # Cyclic with naab_runtime -> naab_security; CMake resolves
                   # static-lib cycles by repeating archives on the link line.
                   # Without this edge, targets that don't happen to list a
                   # workable order explicitly (naab-repl*) fail to link.
    fmt::fmt
    SQLite3::SQLite3   # governance_guidance.cpp: read-only sqlite guidance sources
)
# Link OpenSSL if available
if(OPENSSL_FOUND)
    target_link_libraries(naab_security OpenSSL::SSL OpenSSL::Crypto)
endif()
message(STATUS "  ✓ Security (timeouts, validation, integrity, audit, sandbox)")

# Interpreter
add_library(naab_interpreter
    src/interpreter/interpreter.cpp
    src/interpreter/type_system.cpp
    src/interpreter/governance_taint.cpp
    src/interpreter/taint_flow.cpp      # Bundle 12: the static information-flow analysis (naab-gov taint)
    src/interpreter/modules.cpp
    src/interpreter/expressions.cpp
    src/interpreter/polyglot.cpp
    src/interpreter/call_dispatch.cpp
    src/interpreter/environment.cpp
    src/interpreter/cycle_detector.cpp  # Phase 3.2: Garbage collection
    src/interpreter/error_context.cpp   # Phase 4.2: Enhanced error reporting
    src/interpreter/debugger.cpp        # Phase 4.2: Interactive debugger
    src/interpreter/polyglot_dependency_analyzer.cpp  # Parallel polyglot execution
    src/interpreter/naab_val.cpp  # Task 19: NaN-boxed value representation
)
target_link_libraries(naab_interpreter
    naab_parser
    naab_semantic
    naab_stdlib
    naab_debugger
    naab_scanner
    absl::flat_hash_map
    fmt::fmt
)
# libpython only where Python is embedded (A364). A build with the Python
# headers and no pybind11 -- each release archive but the Windows zip -- linked
# it too, so naab-lang started only where that exact version was installed.
if(HAVE_PYBIND11)
    target_link_libraries(naab_interpreter ${Python3_LIBRARIES})
endif()
message(STATUS "  ✓ Interpreter")
message(STATUS "  ✓ Runtime error enhancement (Phase 4.2)")

# Bytecode VM (Task 47: Bytecode VM for NAAb)
add_library(naab_vm
    src/vm/vm.cpp
    src/vm/compiler.cpp
)
target_include_directories(naab_vm PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include   # --contract-search cases and report
)
target_link_libraries(naab_vm
    naab_parser
    naab_stdlib
    naab_debugger
    naab_profiling
    fmt::fmt
)
message(STATUS "  ✓ Bytecode VM (compiler + virtual machine)")

# QuickJS library for JavaScript execution
# Build from source if pre-built .a doesn't exist (e.g., CI on different architecture)
set(QUICKJS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/quickjs-2021-03-27")
# QuickJS uses POSIX APIs (sys/time.h, etc.) and cannot compile under MSVC.
if(NOT MSVC)
    # The QuickJS make build generates a file named `version` (no extension) containing
    # the raw date string "2021-03-27".  On Windows that file ends up in an include-path
    # directory and some translation units try to compile it as C++, producing:
    #   version:1:1: error: expected unqualified-id before numeric constant
    # Overwrite it with a valid C comment so compilation always succeeds.
    file(WRITE "${QUICKJS_DIR}/version" "/* QuickJS version: 2021-03-27 */\n")
    if(EXISTS "${QUICKJS_DIR}/libquickjs.a")
        add_library(quickjs STATIC IMPORTED)
        set_target_properties(quickjs PROPERTIES
            IMPORTED_LOCATION "${QUICKJS_DIR}/libquickjs.a"
        )
        target_include_directories(quickjs INTERFACE "${QUICKJS_DIR}")
    else()
        add_library(quickjs STATIC
            ${QUICKJS_DIR}/quickjs.c
            ${QUICKJS_DIR}/quickjs-libc.c
            ${QUICKJS_DIR}/libregexp.c
            ${QUICKJS_DIR}/libunicode.c
            ${QUICKJS_DIR}/cutils.c
            ${QUICKJS_DIR}/libbf.c
        )
        target_include_directories(quickjs PUBLIC "${QUICKJS_DIR}")
        target_compile_definitions(quickjs PRIVATE
            _GNU_SOURCE
            CONFIG_VERSION="2021-03-27"
            CONFIG_BIGNUM
        )
        # Suppress warnings from third-party C code
        target_compile_options(quickjs PRIVATE -w)
    endif()
    set(HAVE_QUICKJS TRUE)
    message(STATUS "  ✓ QuickJS library")
else()
    set(HAVE_QUICKJS FALSE)
    message(STATUS "  ✗ QuickJS library (skipped on MSVC — POSIX-only)")
endif()

# Runtime + block loader
set(NAAB_RUNTIME_SOURCES
    src/runtime/block_loader.cpp
    src/runtime/block_registry.cpp
    src/runtime/block_search_index.cpp
    src/runtime/cpp_executor.cpp
    src/runtime/type_marshaller.cpp
    src/runtime/semver.cpp
    src/runtime/js_executor.cpp
    src/runtime/sql_executor.cpp  # <<sql>> blocks: in-process, in-memory SQLite
    src/runtime/language_registry.cpp
    src/runtime/thread_vm.cpp  # A93: which VM a tool runs on
    src/runtime/cpp_executor_adapter.cpp
    src/runtime/js_executor_adapter.cpp
    src/runtime/shell_executor.cpp  # Polyglot: Shell executor
    src/runtime/generic_subprocess_executor.cpp  # Polyglot: Generic subprocess executor
    src/runtime/subprocess_helpers.cpp  # Polyglot: Subprocess utility functions
    src/runtime/child_groups.cpp  # Bundle 24 PR 5: process groups for the program's children, run signal handlers
    # src/runtime/cross_language_bridge.cpp  # Dead code: 0 external references (audit round 2)
    src/runtime/module_resolver.cpp  # Phase 3.1: Module system
    src/runtime/module_system.cpp    # Phase 4.0: Module system (Rust-style)
    src/runtime/struct_registry.cpp  # Struct support
    src/runtime/cpp_block_interface.cpp  # C FFI for struct support
    src/runtime/rust_ffi_bridge.cpp  # Phase 3.1: Rust FFI bridge
    src/runtime/rust_executor.cpp  # Phase 3.1: Rust executor
    src/runtime/csharp_executor.cpp  # Phase 11: C# executor
    src/runtime/go_executor.cpp  # Issue #3: Go executor
    src/runtime/nim_executor.cpp  # Nim executor
    src/runtime/zig_executor.cpp  # Zig executor
    src/runtime/julia_executor.cpp  # Julia executor
    src/runtime/stack_tracer.cpp  # Phase 4.2: Cross-language stack traces
    src/runtime/stack_formatter.cpp  # Phase 4.2.6: Enhanced stack trace formatting
    src/runtime/inline_code_cache.cpp  # Phase 3.3.1: Inline code caching
    src/runtime/polyglot_async_executor.cpp  # Phase 1 Item 10 Day 5: Polyglot async execution
    src/runtime/logger.cpp  # Logging infrastructure
    src/runtime/thread_pool.cpp  # Thread pool for async execution
    src/runtime/source_mapper.cpp  # Phase 12: Polyglot error mapping
    src/runtime/json_result_parser.cpp  # Phase 12: JSON sovereign pipe
    src/runtime/persistent_process_executor.cpp  # Task 18: Persistent polyglot runtimes
    src/runtime/persistent_shell_executor.cpp    # Task 18: Persistent shell executor
    src/runtime/node_persistent_executor.cpp     # Task 18: Persistent Node.js executor
    src/runtime/persistent_ruby_executor.cpp     # Task 18: Persistent Ruby executor
    src/utils/paths.cpp  # Portable path resolution
    src/runtime/lockfile.cpp  # Phase 8.4: Lockfile for deterministic builds
    src/runtime/secure_file.cpp  # R24 V-SC-005: symlink-resistant file writes
    src/runtime/bounded_read.cpp # R24 V-RT-014: size-capped, symlink-rejecting reads
    # Phase 7.3: Platform abstraction — source selected at configure time

)

# QuickJS-dependent sources (JS executor, cross-language bridge)
if(NOT HAVE_QUICKJS)
    list(REMOVE_ITEM NAAB_RUNTIME_SOURCES
        src/runtime/js_executor.cpp
        src/runtime/js_executor_adapter.cpp
        # src/runtime/cross_language_bridge.cpp  # Dead code (audit round 2)
    )
endif()

# Add Python executor if pybind11 is available
if(HAVE_PYBIND11)
    list(APPEND NAAB_RUNTIME_SOURCES src/runtime/python_c_wrapper.c)  # Pure C API wrapper (5x faster, no CFI crashes)
    list(APPEND NAAB_RUNTIME_SOURCES src/runtime/python_c_executor.cpp)  # C++ adapter for C wrapper
    list(APPEND NAAB_RUNTIME_SOURCES src/runtime/python_confinement.cpp)  # the confined Python thread (Bundle 24 PR 4)
    list(APPEND NAAB_RUNTIME_SOURCES src/runtime/python_interpreter_manager.cpp)  # Phase 2: Global Python interpreter
    # list(APPEND NAAB_RUNTIME_SOURCES src/runtime/python_executor.cpp)  # REMOVED: Using pure C API now, no pybind11
    list(APPEND NAAB_RUNTIME_SOURCES src/runtime/python_executor_adapter.cpp)
endif()

# POSIX-only executor sources (use fork/execvp/mkdtemp/dlfcn — no Windows equivalent)
if(WIN32)
    list(REMOVE_ITEM NAAB_RUNTIME_SOURCES
        src/runtime/cpp_executor.cpp          # dlfcn.h, mkdtemp, chmod
        src/runtime/cpp_executor_adapter.cpp   # depends on cpp_executor
        src/runtime/cpp_block_interface.cpp    # POSIX FFI (dlfcn)
        src/runtime/csharp_executor.cpp        # mkdtemp, chmod, unistd.h
        src/runtime/go_executor.cpp            # mkdtemp, chmod, unistd.h
        src/runtime/julia_executor.cpp         # mkdtemp, chmod, unistd.h
        src/runtime/nim_executor.cpp           # mkdtemp, chmod, unistd.h
        src/runtime/rust_executor.cpp          # dlfcn.h, mkdtemp, chmod
        src/runtime/rust_ffi_bridge.cpp        # POSIX dynamic loader
        src/runtime/zig_executor.cpp           # mkdtemp, chmod, unistd.h
        src/runtime/shell_executor.cpp         # fork, execvp, pipe
        src/runtime/persistent_process_executor.cpp  # fork, execvp, waitpid, poll
        src/runtime/persistent_shell_executor.cpp    # depends on persistent_process_executor
        src/runtime/node_persistent_executor.cpp     # depends on persistent_process_executor
        src/runtime/persistent_ruby_executor.cpp     # depends on persistent_process_executor
        src/runtime/polyglot_async_executor.cpp      # POSIX thread/process model
    )
    # Keep subprocess_helpers.cpp — it has a Windows CreateProcess implementation
    # Keep generic_subprocess_executor.cpp — no POSIX deps, delegates to subprocess_helpers
endif()

# Platform implementation (POSIX vs Windows)
if(WIN32)
    list(APPEND NAAB_RUNTIME_SOURCES src/platform/platform_win32.cpp)
    message(STATUS "  ✓ Platform: Windows (platform_win32.cpp)")
else()
    list(APPEND NAAB_RUNTIME_SOURCES src/platform/platform_posix.cpp)
    message(STATUS "  ✓ Platform: POSIX (platform_posix.cpp)")
endif()

add_library(naab_runtime ${NAAB_RUNTIME_SOURCES})
target_link_libraries(naab_runtime
    absl::flat_hash_map
    absl::statusor
    fmt::fmt
    SQLite3::SQLite3
    naab_security        # Phase 1: Security hardening
    tomlplusplus::tomlplusplus
    ${NAAB_CURL_LIB}
)
if(HAVE_QUICKJS)
    target_link_libraries(naab_runtime quickjs)
    target_compile_definitions(naab_runtime PRIVATE HAVE_QUICKJS=1)
    # runtime_versions pins: the vendored QuickJS release, from its directory name.
    string(REGEX MATCH "[0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]" NAAB_QUICKJS_VERSION "${QUICKJS_DIR}")
    target_compile_definitions(naab_runtime PRIVATE NAAB_QUICKJS_VERSION="${NAAB_QUICKJS_VERSION}")
endif()
if(WIN32)
    target_link_libraries(naab_runtime ws2_32 shell32)
else()
    target_link_libraries(naab_runtime dl Threads::Threads m)
endif()

# Add libffi if available
if(FFI_FOUND)
    target_include_directories(naab_runtime PRIVATE ${FFI_INCLUDE_DIRS})
    target_link_libraries(naab_runtime ${FFI_LIBRARIES})
    target_compile_definitions(naab_runtime PRIVATE HAVE_LIBFFI=1)
endif()

# Add Python libraries if pybind11 is available
if(HAVE_PYBIND11)
    target_link_libraries(naab_runtime ${Python3_LIBRARIES})
    target_compile_definitions(naab_runtime PUBLIC HAVE_PYBIND11=1)
endif()

# Add Rust support (Phase 3.1-3.3)
if(HAVE_RUST)
    target_compile_definitions(naab_runtime PRIVATE HAVE_RUST=1)
endif()

# V-RT-004: add OpenSSL to naab_runtime for block integrity SHA-256 checks
if(OPENSSL_FOUND)
    target_link_libraries(naab_runtime OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(naab_runtime PRIVATE HAVE_OPENSSL=1)
endif()

target_include_directories(naab_runtime PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include
)
# Portable path compile definitions
target_compile_definitions(naab_runtime PRIVATE
    NAAB_INCLUDE_DIR="${CMAKE_SOURCE_DIR}/include"
)
if(Python3_FOUND)
    target_compile_definitions(naab_runtime PRIVATE
        NAAB_PYTHON_INCLUDE_DIR="${Python3_INCLUDE_DIRS}"
    )
endif()
# naab_block_enricher is defined later in CMakeLists.txt but linked here.
# It is an implementation-only (private) dep — not needed by consumers of naab_runtime.
# Wrapped in BUILD_INTERFACE to keep it out of the install export's INTERFACE_LINK_LIBRARIES.
target_link_libraries(naab_runtime "$<BUILD_INTERFACE:naab_block_enricher>")
message(STATUS "  ✓ Runtime & block loader (SQLite3)")

# Manifest system
add_library(naab_manifest
    src/manifest/manifest_loader.cpp
)
target_link_libraries(naab_manifest
    fmt::fmt
    tomlplusplus::tomlplusplus
)
message(STATUS "  ✓ Manifest system")

# Package manager
add_library(naab_packages
    src/packages/package_manager.cpp
)
target_include_directories(naab_packages PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/external
    ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include
    ${PYTHON_INCLUDE_DIRS}
)
target_link_libraries(naab_packages
    fmt::fmt
    tomlplusplus::tomlplusplus
    ${NAAB_CURL_LIB}
)
if(OPENSSL_FOUND)  # H10 fix: was OpenSSL_FOUND (wrong case)
    target_link_libraries(naab_packages OpenSSL::SSL OpenSSL::Crypto)
endif()
message(STATUS "  ✓ Package manager")

# Standard library
add_library(naab_stdlib
    src/stdlib/json_impl.cpp
    src/stdlib/http_impl.cpp
    src/stdlib/stdlib.cpp
    # New stdlib modules
    src/stdlib/string_impl.cpp
    src/stdlib/array_impl.cpp
    src/stdlib/math_impl.cpp
    src/stdlib/time_impl.cpp
    src/stdlib/env_impl.cpp
    src/stdlib/csv_impl.cpp
    src/stdlib/regex_impl.cpp
    src/stdlib/crypto_impl.cpp
    src/stdlib/file_impl.cpp
    src/stdlib/debug_impl.cpp
    src/stdlib/bolo_impl.cpp
    src/stdlib/path_impl.cpp
    src/stdlib/dict_impl.cpp
    src/stdlib/log_impl.cpp
    src/stdlib/uuid_impl.cpp
    src/stdlib/validate_impl.cpp
    src/stdlib/process_impl.cpp
    src/stdlib/agent_impl.cpp
    src/stdlib/codegen_impl.cpp
    src/stdlib/governance_impl.cpp
    src/stdlib/orchestra_impl.cpp
    # Utility modules
    src/utils/error_formatter.cpp
    src/utils/string_utils.cpp
)
target_include_directories(naab_stdlib PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/external/json/include
)
target_link_libraries(naab_stdlib
    fmt::fmt
    spdlog::spdlog
    absl::strings
    ${NAAB_CURL_LIB}
    naab_security  # For SafeRegex ReDoS protection
    naab_runtime   # For process module subprocess execution
)
if(OPENSSL_FOUND)
    target_link_libraries(naab_stdlib OpenSSL::SSL OpenSSL::Crypto)
endif()
message(STATUS "  ✓ Standard library")

# REST API (Phase 4.7)
# A governed program in a fresh `naab-lang run` worker process (worker.h):
# REST /execute, the MCP server and `naab-gov contracts` share it.
add_library(naab_worker STATIC src/api/worker.cpp)
target_link_libraries(naab_worker Threads::Threads)

add_library(naab_rest_api
    src/api/rest_api.cpp
    src/api/mcp_server.cpp
)
target_include_directories(naab_rest_api PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include
    ${CMAKE_CURRENT_SOURCE_DIR}/external/cpp-httplib
)
target_link_libraries(naab_rest_api
    naab_worker
    naab_interpreter
    naab_runtime
    fmt::fmt
    spdlog::spdlog
    Threads::Threads
)
message(STATUS "  ✓ REST API library (Phase 4.7)")
# HTTPS for `naab-lang api` (api.tls_cert / api.tls_key). cpp-httplib's TLS
# server needs OpenSSL 3. rest_api.cpp is the only file that includes
# httplib.h, so the definition is private to this library; another file that
# included it without the definition would see different class layouts. A
# build without it refuses a config that sets either key (rest_api.cpp), and
# `naab-lang version` says which this build is.
if(OPENSSL_FOUND AND OPENSSL_VERSION VERSION_GREATER_EQUAL "3.0")
    target_compile_definitions(naab_rest_api PRIVATE CPPHTTPLIB_OPENSSL_SUPPORT NAAB_API_TLS=1)
    target_link_libraries(naab_rest_api OpenSSL::SSL OpenSSL::Crypto)
    if(WIN32)
        target_link_libraries(naab_rest_api crypt32)  # httplib's Windows certificate store
    endif()
    message(STATUS "  ✓ HTTPS for naab-lang api (OpenSSL ${OPENSSL_VERSION})")
else()
    message(STATUS "  ⚠ HTTPS for naab-lang api not built (needs OpenSSL 3): a config with api.tls_cert or api.tls_key refuses to start")
endif()

# (naab_testing, the BlockTester library, was linked into no binary and is gone: A58.)

# Profiling framework
add_library(naab_profiling
    src/profiling/profiler.cpp
)
target_link_libraries(naab_profiling
    fmt::fmt
)
message(STATUS "  ✓ Profiling framework")

# Scanner engine (native --scan feature)
add_library(naab_scanner
    src/scanner/scanner.cpp
    src/scanner/checks_redundancy.cpp
    src/scanner/checks_code_quality.cpp
    src/scanner/checks_complexity.cpp
    src/scanner/checks_style.cpp
    src/scanner/checks_security.cpp
    src/scanner/checks_lang_python.cpp
    src/scanner/checks_lang_javascript.cpp
    src/scanner/checks_lang_cpp.cpp
    src/scanner/checks_lang_go.cpp
    src/scanner/checks_lang_rust.cpp
    src/scanner/checks_lang_naab.cpp
)
target_include_directories(naab_scanner PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include
)
target_link_libraries(naab_scanner fmt::fmt)
message(STATUS "  ✓ Scanner engine (naab_scanner)")

# naab::rx -- the engine's regular expressions (A89, include/naab/rx.h).
# libstdc++'s std::regex recurses once per character, so a long enough input
# crashed the governor. naab::rx matches with RE2 (linear time); a pattern RE2
# cannot run (lookaround, backreferences, ECMAScript-only escapes) falls back
# to QuickJS's libregexp, which backtracks on the heap -- or, without QuickJS
# (MSVC), to std::regex.
add_library(naab_rx STATIC src/utils/rx.cpp)
target_link_libraries(naab_rx PUBLIC re2::re2)
target_compile_definitions(naab_rx PRIVATE NAAB_RX_RE2=1)
if(HAVE_QUICKJS)
    target_link_libraries(naab_rx PUBLIC quickjs)
    target_compile_definitions(naab_rx PRIVATE NAAB_RX_LIBREGEXP=1)
endif()
# TEST builds only: every search also runs std::regex (inputs under 4 KB) and
# any disagreement is appended to $NAAB_REGEX_DIFF_LOG.
option(NAAB_REGEX_DIFFERENTIAL "Test builds only: compare naab::rx with std::regex" OFF)
if(NAAB_REGEX_DIFFERENTIAL)
    target_compile_definitions(naab_rx PRIVATE NAAB_REGEX_DIFFERENTIAL=1)
endif()
foreach(_rx_user naab_security naab_analyzer naab_runtime naab_stdlib naab_scanner)
    target_link_libraries(${_rx_user} naab_rx)
endforeach()

# Main executable
# The commit and time `naab-lang version` prints, written on every build (X1).
set(NAAB_BUILD_INFO "${CMAKE_CURRENT_BINARY_DIR}/generated/naab_build_info.inc")
add_custom_target(naab_build_info
    COMMAND ${CMAKE_COMMAND} "-DSRC=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUT=${NAAB_BUILD_INFO}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_info.cmake"
    BYPRODUCTS "${NAAB_BUILD_INFO}"
    COMMENT "" VERBATIM)
add_executable(naab-lang
    src/cli/build_info.cpp
    src/cli/main.cpp
    src/cli/repl.cpp
    src/cli/governance_init.cpp
)
add_dependencies(naab-lang naab_build_info)
target_include_directories(naab-lang PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_include_directories(naab-lang PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include
)
target_link_libraries(naab-lang
    naab_lexer
    naab_parser
    naab_semantic
    naab_formatter
    naab_linter
    naab_interpreter
    naab_vm
    naab_runtime
    naab_stdlib
    naab_rest_api
    naab_manifest
    naab_packages
    naab_scanner
    naab_profiling
    fmt::fmt
    spdlog::spdlog
)
if(HAVE_QUICKJS)
    target_compile_definitions(naab-lang PRIVATE HAVE_QUICKJS=1)
endif()
if(HAVE_PYBIND11)
    target_compile_definitions(naab-lang PRIVATE HAVE_PYBIND11=1)
endif()
if(HAVE_RUST)
    target_compile_definitions(naab-lang PRIVATE HAVE_RUST=1)
endif()
message(STATUS "  ✓ Main executable (naab-lang)")

# libnaab — Embeddable library (Phase 8.1)
# Built as STATIC on platforms where static libs lack -fPIC (e.g. Termux ARM64).
# Downstream embedders link libnaab.a + its transitive deps.
# Switch to SHARED when all static deps are compiled with -fPIC (CMAKE_POSITION_INDEPENDENT_CODE ON + clean rebuild).
add_library(libnaab STATIC src/interpreter/context.cpp)
set_target_properties(libnaab PROPERTIES
    OUTPUT_NAME "naab"
)
target_compile_definitions(libnaab PRIVATE NAAB_BUILDING_DLL=1)
target_include_directories(libnaab
    PUBLIC  include/naab/public
    PRIVATE include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include
)
target_link_libraries(libnaab
    naab_interpreter
    naab_vm
    naab_runtime
    naab_stdlib
    fmt::fmt
)
install(TARGETS libnaab
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
message(STATUS "  ✓ libnaab shared library (Phase 8.1)")

# naab-gov — Standalone governance + scanning CLI (Phase 8.2)
add_executable(naab-gov src/cli/gov_main.cpp src/cli/gov_contracts.cpp src/cli/gov_manifest.cpp src/cli/gov_taint.cpp src/cli/gov_diff.cpp src/cli/gov_replay.cpp src/cli/gov_explain.cpp src/cli/gov_patch_check.cpp src/cli/gov_heal.cpp src/cli/gov_history.cpp src/cli/gov_efficacy.cpp src/cli/gov_claims.cpp src/cli/gov_context.cpp)
target_include_directories(naab-gov PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(naab-gov
    naab_worker        # contracts: the search runs in a naab-lang worker
    naab_vm            # lint compiles the file so the per-function checks run
    naab_lexer
    naab_parser
    naab_interpreter   # governance_engine.cpp references g_current_interpreter
    naab_security
    naab_interpreter   # repeated: naab_security back-references NaabVal
    naab_scanner
    naab_semantic
    naab_stdlib
    spdlog::spdlog
    naab_runtime
    fmt::fmt
)
install(TARGETS naab-gov DESTINATION ${CMAKE_INSTALL_BINDIR})
message(STATUS "  ✓ naab-gov (standalone governance CLI, Phase 8.2)")

# libnaab-governance — C API library for agent governance (Phase 8.3)
# ARM64 Android (bionic): thread_local uses local-exec TLS which is incompatible
# with shared libraries. Build as STATIC on bionic, SHARED everywhere else.
#
# The condition is the TOOLCHAIN's answer, never a stat() of the build machine.
# This used to also test EXISTS "/data/data/com.termux", and the project's own
# test scripts created that directory on ordinary Linux boxes: run-naab29.sh
# and friends did mkdir -p on "${TMPDIR:-/data/data/com.termux/files/usr/tmp}/...",
# which with TMPDIR unset builds the whole phantom tree. Any configure after
# that produced libnaab-governance.a instead of .so -- losing SOVERSION, losing
# hidden symbol visibility, and losing the shared object the Go/Rust/Java/C#/
# Python bindings load. CI never saw it because CI configures before any test
# runs. A Termux build IS an Android build, so CMAKE_SYSTEM_NAME already knows;
# a directory is something anyone can create.
if(CMAKE_SYSTEM_NAME STREQUAL "Android")
    add_library(naab_governance STATIC src/api/governance_c_api.cpp)
    set_target_properties(naab_governance PROPERTIES OUTPUT_NAME "naab-governance")
else()
    add_library(naab_governance SHARED src/api/governance_c_api.cpp)
    set_target_properties(naab_governance PROPERTIES
        OUTPUT_NAME "naab-governance"
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR}
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
    )
endif()
target_compile_definitions(naab_governance PRIVATE NAAB_GOV_BUILDING_DLL=1)
target_include_directories(naab_governance
    PUBLIC  include/naab/public
    PRIVATE include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include
)
target_link_libraries(naab_governance
    naab_security
    naab_interpreter
    naab_scanner
    naab_semantic
    naab_lexer
    naab_parser
    naab_stdlib
    naab_runtime
    spdlog::spdlog
    fmt::fmt
)
install(TARGETS naab_governance
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
# Python package: install .so alongside the Python bindings
install(TARGETS naab_governance
    COMPONENT python_lib
    LIBRARY DESTINATION bindings/python
    RUNTIME DESTINATION bindings/python
)
install(FILES include/naab/public/naab_governance.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/naab
)
message(STATUS "  ✓ libnaab-governance (C API shared library, Phase 8.3)")

# C API integration test
# "Governance only tightens", checked over generated configs (Bundle 8):
# tests/governance_v4/test_ratchet_property.sh runs it, and CI runs a larger
# budget. Links what naab-gov links: it drives the engine in-process.
add_executable(naab_ratchet_property tests/property/ratchet_property.cpp)
target_include_directories(naab_ratchet_property PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(naab_ratchet_property
    naab_vm
    naab_lexer
    naab_parser
    naab_interpreter
    naab_security
    naab_interpreter
    naab_scanner
    naab_semantic
    naab_stdlib
    spdlog::spdlog
    naab_runtime
    fmt::fmt
)

add_executable(test_governance_c_api tests/api/test_governance_c_api.c)
target_include_directories(test_governance_c_api PRIVATE include/naab/public)
target_link_libraries(test_governance_c_api naab_governance)
add_test(NAME governance_c_api COMMAND test_governance_c_api)

# Governance performance benchmarks
add_executable(bench_governance benchmarks/governance/bench_governance.cpp)
target_include_directories(bench_governance PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include
)
target_link_libraries(bench_governance
    naab_security
    naab_interpreter
    naab_scanner
    naab_semantic
    naab_lexer
    naab_parser
    naab_stdlib
    naab_runtime
    spdlog::spdlog
    fmt::fmt
)
message(STATUS "  ✓ Governance benchmarks (bench_governance)")

# REPL executable
add_executable(naab-repl
    src/repl/repl.cpp
    src/repl/repl_commands.cpp
)
target_link_libraries(naab-repl
    naab_interpreter
    naab_runtime
    naab_stdlib
    fmt::fmt
    spdlog::spdlog
)
message(STATUS "  ✓ REPL executable (naab-repl)")

# Optimized REPL executable (O(1) incremental execution)
add_executable(naab-repl-opt
    src/repl/repl_optimized.cpp
)
target_link_libraries(naab-repl-opt
    naab_interpreter
    naab_runtime
    naab_stdlib
    fmt::fmt
    spdlog::spdlog
)
message(STATUS "  ✓ Optimized REPL executable (naab-repl-opt)")

# Linenoise library for readline support
add_library(linenoise STATIC
    external/linenoise.c
)
set_target_properties(linenoise PROPERTIES LINKER_LANGUAGE C)
target_include_directories(linenoise PUBLIC external)
message(STATUS "  ✓ Linenoise library")

# REPL with readline support (linenoise)
add_executable(naab-repl-rl
    src/repl/repl_readline.cpp
)
target_link_libraries(naab-repl-rl
    naab_interpreter
    naab_runtime
    naab_stdlib
    linenoise
    fmt::fmt
    spdlog::spdlog
)
message(STATUS "  ✓ Readline REPL executable (naab-repl-rl)")

# Documentation generator library
add_library(naab_doc_generator
    src/doc/doc_generator.cpp
)
target_link_libraries(naab_doc_generator
    fmt::fmt
)
message(STATUS "  ✓ Documentation generator library")

# Documentation generator CLI tool
add_executable(naab-doc
    src/cli/doc_main.cpp
)
target_link_libraries(naab-doc
    naab_doc_generator
    fmt::fmt
)
message(STATUS "  ✓ Documentation generator tool (naab-doc)")

# Phase 1 Item 8: Tamper-evident log verification tool
add_executable(naab-verify-audit
    src/cli/verify_audit.cpp
)
target_include_directories(naab-verify-audit PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include
)
target_link_libraries(naab-verify-audit
    naab_security
    fmt::fmt
)
if(OPENSSL_FOUND)
    target_link_libraries(naab-verify-audit OpenSSL::SSL OpenSSL::Crypto)
endif()
message(STATUS "  ✓ Tamper-evident log verification tool (naab-verify-audit)")

# Phase 4.1: LSP Server
add_executable(naab-lsp
    tools/naab-lsp/main.cpp
    tools/naab-lsp/lsp_server.cpp
    tools/naab-lsp/json_rpc.cpp
    tools/naab-lsp/document_manager.cpp
    tools/naab-lsp/symbol_provider.cpp
    tools/naab-lsp/hover_provider.cpp
    tools/naab-lsp/completion_provider.cpp
    tools/naab-lsp/definition_provider.cpp
    tools/naab-lsp/code_action_provider.cpp  # Phase 8.3: codeAction/workspaceSymbol/rename
)

target_include_directories(naab-lsp PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/external/json/single_include
)

target_link_libraries(naab-lsp PRIVATE
    naab_parser
    naab_semantic
    fmt::fmt
)

install(TARGETS naab-lang DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS naab-lsp  DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/naab/
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/naab
        FILES_MATCHING PATTERN "*.h")

# ============================================================================
# find_package(NaabLang) support (Sprint 6 / Phase 7.2)
# Beta: for development use.
# Usage: find_package(NaabLang 0.7 REQUIRED)
#        target_link_libraries(my_app NaabLang::naab_interpreter)
# NOTE: fmt, absl, and spdlog are bundled subprojects. Downstream projects
#       must link them separately (or install them as system packages).
# ============================================================================

# Wrap bundled external deps in BUILD_INTERFACE so they are not part of the
# installed INTERFACE_LINK_LIBRARIES. fmt/absl/spdlog are add_subdirectory
# subprojects — they cannot be in any install(EXPORT) set.
set(_naab_export_targets
    naab_lexer naab_parser naab_semantic naab_analyzer
    naab_debugger naab_scanner naab_stdlib naab_security naab_interpreter
    naab_runtime naab_rx)
foreach(_tgt ${_naab_export_targets})
    get_target_property(_iface ${_tgt} INTERFACE_LINK_LIBRARIES)
    if(_iface)
        set(_new_iface "")
        foreach(_item IN LISTS _iface)
            if(_item MATCHES "^naab_" OR _item MATCHES "^\\$<")
                list(APPEND _new_iface "${_item}")
            else()
                list(APPEND _new_iface "$<BUILD_INTERFACE:${_item}>")
            endif()
        endforeach()
        set_target_properties(${_tgt} PROPERTIES
            INTERFACE_LINK_LIBRARIES "${_new_iface}")
    endif()
endforeach()
unset(_naab_export_targets)
unset(_tgt)
unset(_iface)
unset(_new_iface)
unset(_item)

# Export all naab_* targets including internal transitive deps
install(TARGETS
    naab_interpreter naab_security naab_stdlib naab_parser naab_lexer
    naab_semantic naab_debugger naab_scanner naab_analyzer naab_runtime
    naab_rx
    EXPORT NaabLangTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)

install(EXPORT NaabLangTargets
    FILE NaabLangTargets.cmake
    NAMESPACE NaabLang::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/NaabLang
)

# Install stable public API headers
install(DIRECTORY include/naab/public/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/naab/public
    FILES_MATCHING PATTERN "*.h"
)

# Generate and install package config files
include(CMakePackageConfigHelpers)

configure_package_config_file(
    "${CMAKE_SOURCE_DIR}/cmake/NaabLangConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/NaabLangConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/NaabLang"
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/NaabLangConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/NaabLangConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NaabLangConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/NaabLang"
)

message(STATUS "  ✓ find_package(NaabLang) support (NaabLangConfig.cmake)")
message(STATUS "  ✓ LSP Server (naab-lsp)")

# Block Enricher library
add_library(naab_block_enricher
    tools/block_enricher.cpp
)
target_link_libraries(naab_block_enricher
    fmt::fmt
)
target_include_directories(naab_block_enricher PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include
)
message(STATUS "  ✓ Block enricher library")

# Block Enrichment tool
add_executable(enrich_tool
    tools/enrich_tool.cpp
)
target_link_libraries(enrich_tool
    naab_block_enricher
    fmt::fmt
)
target_include_directories(enrich_tool PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include
)
message(STATUS "  ✓ Block enrichment tool (enrich_tool)")

# A58: test_profiler, test_block_registry, test_enhanced_metadata,
# test_search_index, test_error_reporting and test_examples were standalone
# programs nothing ran. The profiler, registry and search index checks are
# GoogleTest cases in naab_unit_tests now; the rest tested missing fixtures,
# a stub or pre-main-block syntax, and are gone.

# LSP Integration Test (Phase 4.1 - Week 1)
# M1 fix: guard with GoogleTest availability check
if(EXISTS "${CMAKE_SOURCE_DIR}/external/googletest/CMakeLists.txt")
add_executable(lsp_integration_test
    tests/lsp/lsp_integration_test.cpp
    tools/naab-lsp/json_rpc.cpp
    tools/naab-lsp/document_manager.cpp
    tools/naab-lsp/symbol_provider.cpp
    tools/naab-lsp/hover_provider.cpp
    tools/naab-lsp/completion_provider.cpp
    tools/naab-lsp/definition_provider.cpp
)
target_include_directories(lsp_integration_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/tools/naab-lsp
    ${CMAKE_SOURCE_DIR}/external/json/single_include
)
target_link_libraries(lsp_integration_test PRIVATE
    gtest
    gtest_main
    naab_parser
    naab_semantic
    fmt::fmt
)
add_test(NAME LSPIntegrationTest COMMAND lsp_integration_test)
message(STATUS "  ✓ LSP integration test (Phase 4.1)")
endif()

# Composition Validator Test (Phase 2.4 - Comprehensive)
# DISABLED: Test file requires refactoring - BlockLoader/BlockRegistry are not mockable
#           without adding virtual interfaces. Test file was untracked in git.
# add_executable(test_composition_validator
#     tests/unit/test_composition_validator.cpp
#     src/semantic/type_system.cpp
#     src/semantic/composition_validator.cpp
# )
# target_link_libraries(test_composition_validator
#     naab_runtime
#     fmt::fmt
#     spdlog::spdlog
# )
message(STATUS "  ⚠ Composition validator test (Phase 2.4) - DISABLED (needs refactoring)")

# A58: the four cross-language test programs were placeholders
# (int main() { return 0; }) after their code was deleted as stale (7e52ae7e),
# and are gone.

# End-to-End Example 1: Web Scraper (Disabled - file missing)
# add_executable(example_web_scraper
#     tests/example_web_scraper.cpp
# )
# target_link_libraries(example_web_scraper
#     naab_runtime
#     naab_interpreter
#     fmt::fmt
# )
# if(HAVE_PYBIND11)
#     target_link_libraries(example_web_scraper ${Python3_LIBRARIES})
#     target_include_directories(example_web_scraper PRIVATE ${Python3_INCLUDE_DIRS})
#     target_compile_definitions(example_web_scraper PRIVATE HAVE_PYBIND11=1)
# endif()
# message(STATUS "  ✓ Example 1: Web Scraper (Python → C++ → JS)")

# End-to-End Example 2: Data Pipeline (Disabled - file missing)
# add_executable(example_data_pipeline
#     tests/example_data_pipeline.cpp
# )
# target_link_libraries(example_data_pipeline
#     naab_runtime
#     naab_interpreter
#     fmt::fmt
# )
# if(HAVE_PYBIND11)
#     target_link_libraries(example_data_pipeline ${Python3_LIBRARIES})
#     target_include_directories(example_data_pipeline PRIVATE ${Python3_INCLUDE_DIRS})
#     target_compile_definitions(example_data_pipeline PRIVATE HAVE_PYBIND11=1)
# endif()
# message(STATUS "  ✓ Example 2: Data Pipeline (Python → C++ → JS)")

# End-to-End Example 3: API Server (Disabled - file missing)
# add_executable(example_api_server
#     tests/example_api_server.cpp
# )
# target_link_libraries(example_api_server
#     naab_runtime
#     naab_interpreter
#     fmt::fmt
# )
# if(HAVE_PYBIND11)
#     target_link_libraries(example_api_server ${Python3_LIBRARIES})
#     target_include_directories(example_api_server PRIVATE ${Python3_INCLUDE_DIRS})
#     target_compile_definitions(example_api_server PRIVATE HAVE_PYBIND11=1)
# endif()
# message(STATUS "  ✓ Example 3: API Server (Python → C++ → JS)")

# Simple Working Pipeline Example (Disabled - file missing)
# add_executable(example_simple_pipeline
#     tests/example_simple_pipeline.cpp
# )
# target_link_libraries(example_simple_pipeline
#     naab_runtime
#     naab_interpreter
#     fmt::fmt
# )
# if(HAVE_PYBIND11)
#     target_link_libraries(example_simple_pipeline ${Python3_LIBRARIES})
#     target_include_directories(example_simple_pipeline PRIVATE ${Python3_INCLUDE_DIRS})
#     target_compile_definitions(example_simple_pipeline PRIVATE HAVE_PYBIND11=1)
# endif()
# message(STATUS "  ✓ Simple Pipeline Example (Working)")

# Tests
enable_testing()

# Unit tests (will add later)
# add_subdirectory(tests)

message(STATUS "======================================")
message(STATUS "NAAb build configuration complete!")
message(STATUS "")
message(STATUS "To build:")
message(STATUS "  mkdir -p build && cd build")
message(STATUS "  cmake ..")
message(STATUS "  make -j$(nproc)")
message(STATUS "")
message(STATUS "To run:")
message(STATUS "  ./naab-lang run ../examples/hello_world.naab")
message(STATUS "  ./naab-repl")
message(STATUS "======================================")

# A58: test_library_detection (a missing fixture and a stubbed subject) and
# test_exception_handling (pre-main-block syntax) are gone.

# ============================================================================
# GoogleTest Integration
# ============================================================================
message(STATUS "Configuring GoogleTest...")

# Add GoogleTest (optional - submodule may not be initialized)
if(EXISTS "${CMAKE_SOURCE_DIR}/external/googletest/CMakeLists.txt")
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    add_subdirectory(external/googletest EXCLUDE_FROM_ALL)
    set(HAVE_GOOGLETEST ON)
    enable_testing()
else()
    message(STATUS "  ⚠ GoogleTest not found (unit tests disabled)")
    set(HAVE_GOOGLETEST OFF)
endif()

# ============================================================================
# Unit Tests with GoogleTest
# ============================================================================
if(HAVE_GOOGLETEST)
    message(STATUS "Configuring unit tests...")

    # Create test executable
    add_executable(naab_unit_tests
        # FIRST: the block registry is a singleton other tests can initialise
        # lazily; its test asserts it runs before them (A58).
        tests/unit/formatter_fidelity_test.cpp  # A247: naab-lang fmt's fidelity check
        tests/unit/safe_math_portable_test.cpp  # safe_math.h's portable overflow checks against the builtins (MSVC)
        tests/unit/block_library_test.cpp       # BlockRegistry and BlockSearchIndex on the fixture (A58)
        tests/unit/python_confinement_test.cpp  # A281: a thread with no engine runs Python confined, with the run's engine
        tests/unit/polyglot_output_test.cpp     # A226: a block's printed output keeps its last newline
        tests/unit/lexer_test.cpp
        tests/unit/parser_test.cpp
        tests/unit/interpreter_test.cpp
        tests/unit/type_system_test.cpp
        tests/unit/stdlib_test.cpp
        tests/unit/struct_test.cpp
        tests/unit/interpreter_struct_test.cpp
        tests/unit/parser_struct_test.cpp
        tests/unit/rust_ffi_test.cpp
        tests/unit/error_categories_test.cpp
        tests/unit/suggestion_system_test.cpp
        tests/unit/stack_tracer_test.cpp
        tests/unit/safe_time_test.cpp
        tests/unit/secure_string_test.cpp
        tests/unit/safe_regex_test.cpp  # Phase 1 Item 7: Regex timeout tests
        tests/unit/tamper_evident_logger_test.cpp  # Phase 1 Item 8: Tamper-evident logging tests
        tests/unit/ffi_callback_validator_test.cpp  # Phase 1 Item 9: FFI callback safety tests
        tests/unit/ffi_async_callback_test.cpp  # Phase 1 Item 10 Day 4: FFI async callback safety tests
        tests/unit/polyglot_async_test.cpp  # Phase 1 Item 10 Day 5: Polyglot async integration tests
        tests/unit/inline_code_cache_test.cpp  # cache files are installed atomically (fork + reader)
        tests/unit/net_proxy_snapshot_test.cpp  # agent/telemetry proxy+CA fixed at load, not live env
        tests/unit/http_body_test.cpp  # http.post/put/patch send a list or dict as JSON (A352)
        tests/unit/declaration_source_test.cpp  # governance checks read the parsed text, both engines (A45)
        tests/unit/bsd_stdlib_events_test.cpp  # the BSD stdlib event table vs the compiled modules (A22)
        # A58: seven standalone test programs in the default target stopped
        # compiling at the NaabVal migration and nothing built or ran them;
        # what they checked is here now, where CI runs it.
        tests/unit/js_executor_test.cpp         # QuickJS executor; adapter across threads (A61)
        tests/unit/cpp_executor_test.cpp        # C++ blocks, library detection, the registry
        tests/unit/trust_store_test.cpp         # The system key store's rules (A332)
        tests/unit/code_spelling_test.cpp       # One name in every fixed spelling (ban lists)
        tests/unit/string_functions_test.cpp    # string module, about five cases per function
        tests/unit/rx_test.cpp                  # naab::rx, the engine's regular expressions (A89)
        tests/unit/stdlib_modules_test.cpp      # one call into each of ten stdlib modules
        tests/unit/gc_engine_activity_test.cpp  # the collector runs only when its engine is alone (A92)
        tests/unit/thread_vm_test.cpp           # which VM a tool runs on; a lent VM entered one at a time (A93)
        tests/unit/report_snapshot_test.cpp     # a report written while other threads record (A86)
        tests/unit/refusal_phase_test.cpp       # what a refusal record says it stopped (A297)
        tests/unit/check_result_cap_test.cpp    # the check-result cap: compaction, tally, telemetry resume (A177, A107, A193)
        tests/unit/code_provenance_test.cpp     # the provenance ledger: bound, eviction, derived text (Bundle 14)
        tests/unit/bounded_jsonl_test.cpp       # the bounded line reader for untrusted evidence files (Bundle 14)
        tests/unit/guidance_efficacy_test.cpp   # the guidance efficacy judge, holdout draw and tallies (Bundle 20 PR 4)
        tests/unit/utf8_text_test.cpp           # evidence text is valid UTF-8 (A207)
        tests/unit/contract_expr_test.cpp       # requires/ensures clauses: the purity whitelist (Bundle 11)
        tests/unit/shape_test.cpp               # pipeline shapes: validator, load checks, record, transitions, F1-F4 (Bundle 23)
        tests/unit/clause_compile_golden_test.cpp # contract clause bytecode pinned across the clause compiler's factoring (Bundle 23)
        tests/unit/extends_inheritance_test.cpp # an extends child keeps its parent's settings in the sections the merge never named (A315)
        tests/unit/extends_floor_rest_test.cpp # an extends child keeps its parent's CDD, breaker, agent, style, pattern and webhook settings (A327)
        tests/unit/capability_manifest_test.cpp # the capability manifest's file format (Bundle 11 PR 2)
        tests/unit/taint_rule_test.cpp          # the static taint rule: an unknown kind is tainted (Bundle 12)
        tests/unit/profiler_test.cpp            # the profiler behind --profile (A58)
    )

    # Link GoogleTest and NAAb libraries
    target_link_libraries(naab_unit_tests
        gtest_main
        gtest
        naab_lexer
        naab_parser
        naab_interpreter
        naab_vm        # Compiler: declaration_source_test
        naab_runtime
        naab_stdlib
        naab_semantic
        naab_security  # For SafeRegex tests
        naab_manifest  # For manifest loader
        naab_block_enricher  # BlockEnricher library detection: cpp_executor_test
        naab_profiling       # profiler_test
        naab_formatter       # formatter_fidelity_test (A247)
        fmt::fmt
        spdlog::spdlog
    )
    # utf8_text_test builds nlohmann documents (the evidence writers' helper).
    # clause_compile_golden_test.cpp reads its golden from the source tree.
    target_compile_definitions(naab_unit_tests PRIVATE NAAB_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_include_directories(naab_unit_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/external/json/single_include)

    # Add test discovery
    # Note: gtest_discover_tests disabled due to Termux permission issues
    # include(GoogleTest)
    # gtest_discover_tests(naab_unit_tests)

    message(STATUS "  ✓ Unit tests configured")
    message(STATUS "  Run tests with: ./build/naab_unit_tests")
endif()

# ============================================================================
# Fuzzing Infrastructure (libFuzzer + ASAN + UBSAN)
# ============================================================================
option(ENABLE_FUZZING "Enable libFuzzer fuzz targets (requires Clang)" OFF)

# NAAB_COVERAGE (declared at the top): the two CLIs the suite runs get the
# _exit/_Exit wrap that writes gcov's counters first (src/testing/coverage_exit.c).
if(NAAB_COVERAGE)
    foreach(naab_cov_target naab-lang naab-gov)
        target_sources(${naab_cov_target} PRIVATE src/testing/coverage_exit.c)
        target_link_options(${naab_cov_target} PRIVATE -Wl,--wrap=_exit -Wl,--wrap=_Exit)
    endforeach()
endif()

# TEST BUILD ONLY: lets NAAB_DROP_SETTING remove one governance setting from
# every loaded config (tools/testrunner/setting_drop.py). Never enable it in a
# build anyone runs for real -- an environment variable that deletes a governance
# setting is a bypass. See loadFromJson in src/runtime/governance_config.cpp.
option(NAAB_CONFIG_MUTATION "Test-only: NAAB_DROP_SETTING deletes a governance setting at load" OFF)
if(NAAB_CONFIG_MUTATION)
    message(WARNING "NAAB_CONFIG_MUTATION is ON: this build honours NAAB_DROP_SETTING and is for setting-liveness tests only")
    add_compile_definitions(NAAB_CONFIG_MUTATION=1)
endif()
add_subdirectory(fuzz)

# ============================================================================
# clang-tidy Static Analysis
# ============================================================================
find_program(CLANG_TIDY clang-tidy)
if(CLANG_TIDY)
    add_custom_target(clang-tidy
        COMMAND ${CMAKE_SOURCE_DIR}/scripts/run-clang-tidy.sh
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        COMMENT "Running clang-tidy on governance-critical files"
    )
    message(STATUS "  clang-tidy found: ${CLANG_TIDY}")
    message(STATUS "  Run with: make clang-tidy")
endif()

