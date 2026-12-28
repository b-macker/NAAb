#pragma once

// NAAb Python Executor Adapter
// Adapts PythonCExecutor to the Executor interface for the language registry

#include "naab/language_registry.h"
#include "naab/python_c_executor.h"
#include <memory>
#include <mutex>
#include <string>

namespace naab {
namespace runtime {

// Adapter class that wraps PythonCExecutor for the language registry
class PyExecutorAdapter : public Executor {
public:
    PyExecutorAdapter();
    ~PyExecutorAdapter() override = default;

    // Execute code and store in runtime context
    bool execute(const std::string& code) override;

    // Phase 2.3: Execute code and return the result value
    interpreter::NaabVal executeWithReturn(
        const std::string& code) override;

    // Call a function in the executor
    interpreter::NaabVal callFunction(
        const std::string& function_name,
        const std::vector<interpreter::NaabVal>& args
    ) override;

    // Check if executor is initialized
    bool isInitialized() const override;

    // Get language name
    std::string getLanguage() const override { return "python"; }

    // Get captured output
    std::string getCapturedOutput() override;

    // Get runtime version (e.g., "Python 3.11.2")
    std::string getRuntimeVersion() const override;
    bool runsInProcess() const override;

private:
    void ensureReady();

    mutable std::mutex init_mutex_;
    bool ready_ = false;
    std::unique_ptr<PythonCExecutor> executor_;
    std::unique_ptr<Executor> subprocess_fallback_;
    // The registry holds one adapter, and every thread that finishes a block
    // asks for the version (VM::run()'s polyglot audit record), so the cache
    // is read and written under a lock.
    mutable std::mutex version_mutex_;
    mutable std::string cached_version_;
};

} // namespace runtime
} // namespace naab

