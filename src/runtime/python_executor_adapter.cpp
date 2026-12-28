// NAAb Python Executor Adapter Implementation
// Adapts PythonCExecutor to the Executor interface

#include "naab/interpreter.h"  // Phase 2.3: MUST be first for Value definition
#include "naab/python_executor_adapter.h"
#include "naab/generic_subprocess_executor.h"
#include "naab/governance.h"
#include "naab/polyglot_async_executor.h"
#include "naab/project_files.h"
#include "naab/python_api.h"
#include "naab/python_interpreter_manager.h"
#include <fmt/core.h>
#include "naab/safe_print.h"

namespace naab {
namespace runtime {

PyExecutorAdapter::PyExecutorAdapter() {
    // Lazy initialization (WS1.2): do not dlopen libpython or call
    // Py_Initialize() at process startup. Programs without <<python>> blocks
    // never load Python, and programs with <<python>> blocks initialize Python
    // only after governance and ScopedSandbox are active.
}

void PyExecutorAdapter::ensureReady() {
    if (ready_.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lock(init_mutex_);
    if (ready_.load(std::memory_order_relaxed)) return;

    if (project::inApp() && !project::appNeedsPython()) {
        throw std::runtime_error("Security: Python execution is not permitted in this app");
    }

    if (auto* gov = governance::GovernanceEngine::getCurrent(); gov && gov->isActive()) {
        const std::string& fs_mode = gov->getRules().capabilities.filesystem.mode;
        if (fs_mode == "read" || fs_mode == "none") {
            naabPythonSetDisallowBytecode(1);
        }
    }

    if (naabPythonLoad()) {
        PythonInterpreterManager::initialize();
        naab::polyglot::initializePolyglotThreadPool();
        executor_ = std::make_unique<PythonCExecutor>();
    } else {
        subprocess_fallback_ = std::make_unique<GenericSubprocessExecutor>(
            "python", "python3 {}", ".py");
    }
    ready_.store(true, std::memory_order_release);
}

bool PyExecutorAdapter::runsInProcess() const {
    if (project::inApp() && !project::appNeedsPython()) {
        return false;
    }
    return naabPythonLoad() != 0;
}

bool PyExecutorAdapter::execute(const std::string& code) {
    ensureReady();
    if (subprocess_fallback_) {
        return subprocess_fallback_->execute(code);
    }
    // PythonCExecutor handles GIL acquisition internally
    try {
        executor_->execute(code);
        return true;
    } catch (const governance::GovernanceHardError&) {
        throw;  // decision 25: a HARD refusal stays one (not a catchable error)
    } catch (const std::exception& e) {
        std::string error_msg = std::string("Python execution error: ") + e.what();
        throw std::runtime_error(error_msg);
    }
}

// Phase 2.3: Execute code and return result value
interpreter::NaabVal PyExecutorAdapter::executeWithReturn(
    const std::string& code) {
    ensureReady();
    if (subprocess_fallback_) {
        return subprocess_fallback_->executeWithReturn(code);
    }
    // PythonCExecutor handles GIL acquisition internally
    try {
        auto result = executor_->executeWithReturn(code);
        return result;
    } catch (const governance::GovernanceHardError&) {
        throw;  // decision 25: a HARD refusal stays one (not a catchable error)
    } catch (const std::exception& e) {
        std::string error_msg = e.what();
        naab::safePrint(stderr, "[PY ADAPTER ERROR] {}\n", error_msg);

        // Add hints for common Python-in-polyglot errors
        if (error_msg.find("expected an indented block") != std::string::npos) {
            naab::safePrint(stderr, "\n  Hint: Python indentation error inside polyglot block.\n"
                       "  NAAb strips common indentation from <<python blocks.\n"
                       "  Ensure your Python code has consistent indentation:\n"
                       "    ✗ Wrong (mixed indent levels relative to NAAb code):\n"
                       "      let x = <<python\n"
                       "      if True:\n"
                       "      print('yes')  // not indented relative to 'if'\n"
                       "      >>\n"
                       "    ✓ Right (consistent Python indentation):\n"
                       "      let x = <<python\n"
                       "      if True:\n"
                       "          print('yes')  // indented under 'if'\n"
                       "      >>\n\n");
        } else if (error_msg.find("ModuleNotFoundError") != std::string::npos ||
                   error_msg.find("No module named") != std::string::npos) {
            naab::safePrint(stderr, "\n  Hint: Python module not found inside polyglot block.\n"
                       "  - Install missing packages: pip install <package>\n"
                       "  - For complex Python logic, consider using an external .py script\n"
                       "    and calling it via <<sh: python3 script.py\n\n");
        } else if (error_msg.find("FileNotFoundError") != std::string::npos ||
                   error_msg.find("No such file or directory") != std::string::npos) {
            naab::safePrint(stderr, "\n  Hint: File not found in Python polyglot block.\n"
                       "  - Paths in <<python blocks are relative to the working directory\n"
                       "    where naab-lang was invoked, NOT the .naab file location.\n"
                       "  - Use os.path.abspath() to verify the resolved path.\n"
                       "  - NAAb sets NAAB_INTERPRETER_PATH and NAAB_LANGUAGE_DIR env vars.\n"
                       "    Access them with: os.environ['NAAB_INTERPRETER_PATH']\n\n");
        } else if (error_msg.find("SyntaxError") != std::string::npos) {
            naab::safePrint(stderr, "\n  Hint: Python syntax error in polyglot block.\n"
                       "  - Line numbers in the error may be OFFSET by variable bindings.\n"
                       "    NAAb prepends bound variables (e.g. <<python[var1]) as Python\n"
                       "    assignments before your code. If the error line doesn't match\n"
                       "    your code, subtract the number of bound variables.\n"
                       "  - If binding a large JSON string, the serialized value may contain\n"
                       "    characters that break Python parsing. Try json.loads() instead\n"
                       "    of binding complex data directly.\n"
                       "  - Check for NAAb string interpolation conflicts ($ characters)\n"
                       "  - For complex Python, use an external .py script via <<sh\n\n");
        } else if (error_msg.find("NameError") != std::string::npos) {
            naab::safePrint(stderr, "\n  Hint: Python variable not defined.\n"
                       "  - Bound variables from NAAb use <<python[var1, var2] syntax\n"
                       "  - Variables are injected as Python locals at the top of the block\n"
                       "  - Check spelling and that the variable is listed in the binding list\n\n");
        }

        // Re-throw so NAAb try/catch can handle it
        throw std::runtime_error(std::string("Python execution error: ") + error_msg);
    }
}

interpreter::NaabVal PyExecutorAdapter::callFunction(
    const std::string& function_name,
    const std::vector<interpreter::NaabVal>& args) {
    ensureReady();
    if (subprocess_fallback_) {
        return subprocess_fallback_->callFunction(function_name, args);
    }
    // PythonCExecutor handles GIL acquisition internally
    auto result = executor_->callFunction(function_name, args);
    return result;
}

bool PyExecutorAdapter::isInitialized() const {
    return true;
}

std::string PyExecutorAdapter::getCapturedOutput() {
    if (Executor* p = separatePython()) return p->getCapturedOutput();
    if (ready_.load(std::memory_order_acquire) && executor_) {
        return executor_->getCapturedOutput();
    }
    return "";
}

std::string PyExecutorAdapter::takeOutputOfFailedBlock() {
    if (Executor* p = separatePython()) return p->takeOutputOfFailedBlock();
    return Executor::takeOutputOfFailedBlock();
}

std::string PyExecutorAdapter::takeTextGivenAsValue() {
    if (Executor* p = separatePython()) return p->takeTextGivenAsValue();
    return Executor::takeTextGivenAsValue();
}

int PyExecutorAdapter::getLastExitCode() const {
    if (const Executor* p = separatePython()) return p->getLastExitCode();
    return Executor::getLastExitCode();
}

// The EMBEDDED interpreter's version. This used to run `python3 --version`,
// which reports whatever python3 is first on PATH -- not the libpython this
// binary links and runs <<python>> blocks on, so a pin could pass or fail on
// the wrong interpreter. Formatted "Python X.Y.Z", as `python3 --version`
// prints it, so lockfiles written before this change compare unchanged when
// the two interpreters agree.
std::string PyExecutorAdapter::getRuntimeVersion() const {
    std::lock_guard<std::mutex> lock(version_mutex_);
    if (!cached_version_.empty()) return cached_version_;
    if (const Executor* p = separatePython()) {
        cached_version_ = p->getRuntimeVersion();
        return cached_version_;
    }
    if (naabPythonLoad()) {
        std::string v = python_c_version();
        v = v.substr(0, v.find(' '));
        if (!v.empty()) cached_version_ = "Python " + v;
    } else {
        // Asked before any block ran (a version pin, --lock): python3 is what
        // a block will run through, so its version is the answer.
        cached_version_ = GenericSubprocessExecutor("python", "python3 {}", ".py").getRuntimeVersion();
    }
    return cached_version_;
}

} // namespace runtime
} // namespace naab
