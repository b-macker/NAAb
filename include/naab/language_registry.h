#pragma once

// NAAb Language Registry
// Centralized registry for language-specific block executors

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "naab/naab_val.h"

namespace naab {
namespace runtime {

// Abstract base class for language executors
class Executor {
public:
    virtual ~Executor() = default;

    // Execute code and store in runtime context
    virtual bool execute(const std::string& code) = 0;

    // Execute code and return the result value
    virtual interpreter::NaabVal executeWithReturn(
        const std::string& code) = 0;

    // Start what the first block would start, on the calling thread
    // (LanguageRegistry::prepare()). Most executors start nothing ahead.
    virtual void prepare() {}

    // Call a function in the executor
    virtual interpreter::NaabVal callFunction(
        const std::string& function_name,
        const std::vector<interpreter::NaabVal>& args
    ) = 0;

    // Check if executor is initialized
    virtual bool isInitialized() const = 0;

    // Get language name
    virtual std::string getLanguage() const = 0;

    // Get captured stdout/stderr from the executor
    virtual std::string getCapturedOutput() = 0;

    // What a block printed before it failed, for a caller that caught its
    // error to print at that point (A348(a)). Left in the buffer it would come
    // out with the language's next block.
    virtual std::string takeOutputOfFailedBlock() { return getCapturedOutput(); }

    // What the last block printed, when that text became its value. An engine
    // shows it for a block whose value the program does not use; beside a value
    // that is used it would appear twice.
    virtual std::string takeTextGivenAsValue() { return ""; }

    // Get runtime version string (e.g., "Python 3.11.2")
    // Default returns empty string. Override in concrete executors.
    virtual std::string getRuntimeVersion() const { return ""; }

    // Get exit code from last subprocess execution (pass 2 audit)
    virtual int getLastExitCode() const { return 0; }

    // True only for a runtime hosted INSIDE this process (embedded CPython,
    // QuickJS, SQLite), where the engine sees and decides every operation the
    // block attempts. Everything else is a separate program -- a compiler, an
    // interpreter, a built binary -- that can start commands no in-process
    // hook observes, so getExecutor() refuses it when the project disables
    // shell. The default is FALSE on purpose: a newly registered executor is
    // gated until someone shows it runs in-process, not the other way round.
    virtual bool runsInProcess() const { return false; }
};

// A276 (Bundle 24 PR 6). A runtime's `.exec()` whose text both engines read
// as a statement (a prefix list: `if `, `for `, `let `, `def `, ...) runs
// through execute(), which reports a failure only by returning false: the
// subprocess executors catch the error themselves. Both engines ignored that
// result, so a statement that failed returned null as if it had run, while the
// same failure as an expression raised. They now raise this text instead.
inline std::string statementExecFailure(const Executor& ex) {
    const int code = ex.getLastExitCode();
    return code != 0 ? "the statement did not run successfully (exit code " + std::to_string(code) + ")"
                     : std::string("the statement did not run successfully");
}

// Language Registry - manages language-specific executors
class LanguageRegistry {
public:
    LanguageRegistry();
    ~LanguageRegistry() = default;

    // Register a language executor
    void registerExecutor(const std::string& language,
                          std::unique_ptr<Executor> executor);

    // Get executor for a language (returns nullptr if not found)
    Executor* getExecutor(const std::string& language);

    // Start a language's runtime ahead of its first block, which may come on a
    // side thread: CPython belongs to the thread that starts it. Runs no block
    // and refuses nothing; what fails here fails again at the block, which
    // reports it.
    void prepare(const std::string& language);

    // Check if a language is supported
    bool isSupported(const std::string& language) const;

    // The executor a block tag names (A301): the tag itself when an executor
    // is registered under it (`sh`, `node` and `cs` have their own), else the
    // runtime the language table names it as an alias of (`py` -> python,
    // `js` -> javascript, `rb` -> ruby, `cxx` -> cpp), else the tag unchanged.
    // Each engine resolves a block's tag with this where it first reads it, so
    // every later step sees the name an executor is registered under; the
    // governance checks already judge an alias as its language.
    std::string resolveTag(const std::string& tag) const;

    // The version string the executor that would run `language` reports
    // ("" when it reports none, or no executor is registered). Hands out no
    // executor, so it needs no capability gate -- runtime pins ask this.
    std::string runtimeVersion(const std::string& language) const;

    // Get list of supported languages
    std::vector<std::string> supportedLanguages() const;

    // Remove a language executor
    void unregisterExecutor(const std::string& language);

    // Get singleton instance
    static LanguageRegistry& instance();

private:
    std::unordered_map<std::string, std::unique_ptr<Executor>> executors_;
};

} // namespace runtime
} // namespace naab

