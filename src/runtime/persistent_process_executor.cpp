// NAAb Persistent Process Executor Implementation
// Manages long-lived interpreter processes via stdin/stdout pipes with sentinel protocol

#include "naab/persistent_process_executor.h"
#include "naab/interpreter.h"  // For Value definition
#include "naab/sandbox.h"      // For security sandbox
#include "naab/resource_limits.h"
#include "naab/subprocess_helpers.h"
#include "naab/child_groups.h"   // Bundle 24 PR 5: the child's process group
#include <memory>
#include <map>
#include <filesystem>
#include "naab/scoped_temp_dir.h"
#include "naab/exit_cleanup.h"  // the private TMPDIR outlives this object at _exit()
#include "naab/paths.h"
#include "naab/governance.h"  // buildChildEnvironment(), execCandidates(), currentEnvScrubPolicy()
#include <cstring>       // For strerror
#include <cerrno>        // For errno
#include <climits>       // For INT_MIN, INT_MAX
#include <stdexcept>
#include <fmt/core.h>
#ifndef _WIN32
#include <csignal>       // For kill, SIGTERM, SIGKILL
#include <fcntl.h>       // For fcntl, F_SETFL, O_NONBLOCK
#include <poll.h>        // For poll
#include <sys/wait.h>    // For waitpid
#ifdef __APPLE__
#include <crt_externs.h> // For _NSGetEnviron on macOS
#define environ (*_NSGetEnviron())
#else
extern "C" { extern char **environ; }
#endif
#endif

namespace naab {
namespace runtime {

PersistentProcessExecutor::PersistentProcessExecutor(
    std::string language_id,
    std::string command,
    std::vector<std::string> args)
    : language_id_(std::move(language_id)),
      command_(std::move(command)),
      args_(std::move(args)) {
}

PersistentProcessExecutor::~PersistentProcessExecutor() {
    naab::forgetDirAtExit(child_tmp_dir_);  // child_tmp_'s destructor removes it
    // NOTE: Do NOT call stop() here — it calls getExitCommand() which is
    // pure virtual. By the time the base destructor runs, the derived class
    // is already destroyed. Derived classes must call stop() in their own
    // destructors while their vtable is still intact.
#ifndef _WIN32
    // Best-effort cleanup: close fds and kill process without virtual calls
    if (stdin_pipe_fd_ >= 0) { close(stdin_pipe_fd_); stdin_pipe_fd_ = -1; }
    if (stdout_pipe_fd_ >= 0) { close(stdout_pipe_fd_); stdout_pipe_fd_ = -1; }
    if (stderr_pipe_fd_ >= 0) { close(stderr_pipe_fd_); stderr_pipe_fd_ = -1; }
    if (child_pid_ > 0) {
        naab::childgroups::signalChild(child_pid_, own_group_, SIGTERM);
        usleep(50000);
        int st = 0;
        (void)naab::childgroups::pollChild(child_pid_, &st);
    }
#endif
}

bool PersistentProcessExecutor::start() {
#ifdef _WIN32
    throw std::runtime_error(fmt::format(
        "Persistent {} executor: fork/pipe not supported on Windows", language_id_));
#else
    if (started_ && isAlive()) {
        return true;
    }

    // OS confinement (Bundle 24 PR 3): built here, applied in the child below.
    // This child serves every block of the run, and Landlock cannot change a
    // running process's rules: its digest is kept, and the child restarted
    // when a later block's rules differ (a file NAAb created where the child
    // holds no right of its own). Built before the pipes exist: a refusal throws
    // with nothing to clean up, and the child is never started.
    naab::forgetDirAtExit(child_tmp_dir_);  // removed by the reset below
    child_tmp_.reset();
    child_tmp_dir_.clear();
    SubprocessContainment confine_spec;
    if (childConfinementApplies()) {
        auto* engine = governance::GovernanceEngine::getCurrent();
        const std::string base_tmp = naab::paths::temp_dir();
        if (engine && !engine->childMayCreateIn(base_tmp)) {
            child_tmp_ = std::make_unique<ScopedTempDir>(std::filesystem::path(base_tmp), "naab_ctmp_");
            if (child_tmp_->valid()) {
                child_tmp_dir_ = child_tmp_->path().string();
                confine_spec.confine_write.push_back(child_tmp_dir_);
                // This executor serves the whole run, so it is never destroyed
                // before the CLI's _exit(): the exit path removes the directory.
                naab::removeDirAtExit(child_tmp_dir_);
            }
        }
    }
    PreparedConfinement confinement = prepareChildConfinement(&confine_spec);
    confine_digest_ = confinement.digest;
    const int confine_fd = confinement.ruleset.fd();

    // Create 3 pipes: stdin, stdout, stderr
    int stdin_pipe[2];   // [0]=read (child), [1]=write (parent)
    int stdout_pipe[2];  // [0]=read (parent), [1]=write (child)
    int stderr_pipe[2];  // [0]=read (parent), [1]=write (child)

    if (pipe(stdin_pipe) != 0 || pipe(stdout_pipe) != 0 || pipe(stderr_pipe) != 0) {
        throw std::runtime_error(fmt::format(
            "Persistent {} executor: Failed to create pipes: {}",
            language_id_, strerror(errno)));
    }

    // The child's environment is built HERE, before fork(): the scrub policy
    // (NAAb secrets, blocked_read, the subprocess lists) and the containment
    // layers that edit the environment -- L5 proxy stripping when network is
    // disabled; L1/L6 only when exec is withheld, where this executor refuses
    // to run anyway. The rlimit layers are NOT applied: this child is
    // long-lived and serves every block of the run, so RLIMIT_CPU would kill
    // it mid-run. Scrubbing used to happen in the child after fork(), which
    // allocates and is not async-signal-safe (e5545b38 fixed that shape in
    // execute_subprocess_with_pipes() only), and proxy stripping did not
    // happen at all, so a <<shell>> child saw HTTPS_PROXY with network off.
    const SubprocessContainment env_containment =
        SubprocessContainment::fromCurrentSandbox(command_);
    const EnvScrubPolicy env_policy = currentEnvScrubPolicy(EnvScrubScope::Program);
    // Bundle 24 PR 3: as for a one-shot child, a confined child that cannot
    // create files directly in its TMPDIR (a project inside TMPDIR) gets a
    // private one, which lives as long as the child.
    std::map<std::string, std::string> tmp_override;
    if (!child_tmp_dir_.empty()) tmp_override["TMPDIR"] = child_tmp_dir_;
    const std::vector<std::string> env_strings = buildChildEnvironment(
        env_policy, &env_containment, tmp_override.empty() ? nullptr : &tmp_override);
    // Recorded from the same policy the environment was built from, so a
    // reload landing between the two cannot make them disagree.
    env_policy_key_ = childEnvPolicyKey(env_policy, &env_containment);
    std::vector<char*> envp;
    envp.reserve(env_strings.size() + 1);
    for (const auto& kv : env_strings) envp.push_back(const_cast<char*>(kv.c_str()));
    envp.push_back(nullptr);
    const std::vector<std::string> exec_candidates = execCandidates(command_, env_strings);
    // argv for execve: argv[0] = command, argv[1..n] = args_, argv[n+1] = nullptr
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(command_.c_str()));
    for (const auto& arg : args_) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);

    // Decision 25: as for a one-shot child, a child that cannot apply its
    // ruleset reports the errno on a close-on-exec pipe before it exits 126.
    int confine_status[2] = {-1, -1};
    if (confine_fd >= 0) (void)naab::oscage::openStatusPipe(confine_status);

    // Bundle 24 PR 5 (A251): a group of its own, decided and reserved before
    // fork(), so the deadline, stop() and naab-lang's signal handlers kill
    // everything the child starts (decisions 5, 29, 30).
    naab::childgroups::Spawn group;

    pid_t pid = fork();
    if (pid < 0) {
        // Fork failed — close all pipe fds
        if (confine_status[0] >= 0) { close(confine_status[0]); close(confine_status[1]); }
        close(stdin_pipe[0]); close(stdin_pipe[1]);
        close(stdout_pipe[0]); close(stdout_pipe[1]);
        close(stderr_pipe[0]); close(stderr_pipe[1]);
        throw std::runtime_error(fmt::format(
            "Persistent {} executor: fork() failed: {}",
            language_id_, strerror(errno)));
    }

    if (pid == 0) {
        // === Child process ===
        // Environment: built in the parent (envp above); nothing here touches it.
        group.inChild();   // setpgid, signal dispositions, the mask

        // Close unused pipe ends
        close(stdin_pipe[1]);   // Parent's write end
        close(stdout_pipe[0]);  // Parent's read end
        close(stderr_pipe[0]);  // Parent's read end

        // Redirect stdin/stdout/stderr to pipes
        dup2(stdin_pipe[0], STDIN_FILENO);
        dup2(stdout_pipe[1], STDOUT_FILENO);
        dup2(stderr_pipe[1], STDERR_FILENO);

        // Close original fds after dup2
        close(stdin_pipe[0]);
        close(stdout_pipe[1]);
        close(stderr_pipe[1]);

        if (confine_fd >= 0) {
            if (confine_status[0] >= 0) close(confine_status[0]);
            const int lerr = naab::oscage::applyInChild(confine_fd);
            if (lerr != 0) naab::oscage::exitUnconfined(lerr, confine_status[1]);
        }

        // As execvp() would, but with the environment built above: try each
        // PATH candidate in turn (argv/envp were prepared before fork()).
        for (const auto& cand : exec_candidates) {
            execve(cand.c_str(), argv.data(), envp.data());
        }

        // If we get here, exec failed
        // Write error to stderr (which parent can read)
        std::string err = fmt::format("exec failed: {}: {}\n", command_, strerror(errno));
        (void)write(STDERR_FILENO, err.c_str(), err.size());
        _exit(127);
    }

    // === Parent process ===
    const bool own_group = group.ownGroup();   // before inParent() fills the slot
    group.inParent(pid);
    // Close unused pipe ends
    close(stdin_pipe[0]);   // Child's read end
    close(stdout_pipe[1]);  // Child's write end
    close(stderr_pipe[1]);  // Child's write end

    // Decision 25: did the child fail to confine itself? Blocks only until the
    // child execs or exits.
    if (confine_status[0] >= 0) {
        close(confine_status[1]);
        int child_err = 0;
        ssize_t got;
        do {
            got = ::read(confine_status[0], &child_err, sizeof(child_err));
        } while (got < 0 && errno == EINTR);
        close(confine_status[0]);
        if (got == static_cast<ssize_t>(sizeof(child_err))) {
            int ignored = 0;
            naab::childgroups::reap(pid, &ignored);
            close(stdin_pipe[1]);
            close(stdout_pipe[0]);
            close(stderr_pipe[0]);
            refuseUnconfinedChild(nullptr, naab::oscage::restrictFailureReason(child_err));
        }
    }

    child_pid_ = pid;
    own_group_ = own_group;
    stdin_pipe_fd_ = stdin_pipe[1];
    stdout_pipe_fd_ = stdout_pipe[0];
    stderr_pipe_fd_ = stderr_pipe[0];

    // Set stdout and stderr to non-blocking for polling
    setNonBlocking(stdout_pipe_fd_);
    setNonBlocking(stderr_pipe_fd_);

    started_ = true;

    // Send startup code and consume initial output
    std::string startup = getStartupCode();
    if (!startup.empty()) {
        if (!writeToChild(startup)) {
            stop();
            throw std::runtime_error(fmt::format(
                "Persistent {} executor: Failed to send startup code (process died immediately)\n\n"
                "  Make sure '{}' is installed and in your PATH.\n",
                language_id_, command_));
        }
        // Read until sentinel to confirm startup succeeded
        std::string startup_stderr;
        try {
            readUntilSentinel(startup_stderr, 10000); // 10s startup timeout
        } catch (const std::exception& e) {
            std::string err_detail = startup_stderr.empty() ? drainStderr() : startup_stderr;
            stop();
            throw std::runtime_error(fmt::format(
                "Persistent {} executor: Startup failed: {}\n{}\n\n"
                "  Make sure '{}' is installed and in your PATH.\n",
                language_id_, e.what(), err_detail, command_));
        }
    }

    return true;
#endif // !_WIN32
}

void PersistentProcessExecutor::stop() {
#ifdef _WIN32
    started_ = false;
    child_pid_ = -1;
#else
    if (!started_ && child_pid_ <= 0) {
        return;
    }

    // Try graceful exit
    if (stdin_pipe_fd_ >= 0) {
        std::string exit_cmd = getExitCommand();
        if (!exit_cmd.empty()) {
            // Ignore write errors — process might already be dead
            (void)write(stdin_pipe_fd_, exit_cmd.c_str(), exit_cmd.size());
        }
    }

    // Brief grace period
    usleep(50000); // 50ms

    // Check if child exited
    if (child_pid_ > 0) {
        // A251: SIGTERM and SIGKILL go to the child's group when it has one.
        // A child that exits on its own leaves the registry before it is
        // reaped, its group not killed (decision 30).
        int status = 0;
        int ret = naab::childgroups::pollChild(child_pid_, &status);
        if (ret == 0) {
            // Still alive — send SIGTERM
            naab::childgroups::signalChild(child_pid_, own_group_, SIGTERM);
            usleep(100000); // 100ms

            ret = naab::childgroups::pollChild(child_pid_, &status);
            if (ret == 0) {
                // Still alive — SIGKILL, then a blocking reap
                naab::childgroups::killAndReap(child_pid_, own_group_, &status);
            }
        }
        // If ret == 1 or ret == -1, child already exited/reaped
    }

    // Close all fds
    if (stdin_pipe_fd_ >= 0) { close(stdin_pipe_fd_); stdin_pipe_fd_ = -1; }
    if (stdout_pipe_fd_ >= 0) { close(stdout_pipe_fd_); stdout_pipe_fd_ = -1; }
    if (stderr_pipe_fd_ >= 0) { close(stderr_pipe_fd_); stderr_pipe_fd_ = -1; }

    child_pid_ = -1;
    own_group_ = false;
    started_ = false;
#endif // !_WIN32
}

bool PersistentProcessExecutor::restart() {
    stop();
    return start();
}

bool PersistentProcessExecutor::isAlive() const {
#ifdef _WIN32
    return false;
#else
    if (child_pid_ <= 0) return false;

    int status = 0;
    // An exited child leaves the registry before it is reaped (decision 30).
    int ret = naab::childgroups::pollChild(child_pid_, &status);
    if (ret == 0) {
        // Child still running
        return true;
    }
    if (ret == 1 || ret == -1) {
        child_pid_ = -1;      // reaped (or not ours): never poll this pid again
        own_group_ = false;
        return false;
    }
    return false;
#endif // !_WIN32
}

bool PersistentProcessExecutor::execute(const std::string& code) {
    try {
        executeWithReturn(code);
        return true;
    } catch (const governance::GovernanceHardError&) {
        throw;  // decision 25: a HARD confinement refusal is not a failed block
    } catch (...) {
        return false;
    }
}

interpreter::NaabVal PersistentProcessExecutor::executeWithReturn(
    const std::string& code) {

    std::lock_guard<std::mutex> lock(process_mutex_);

    // Enterprise Security: Install signal handlers for resource limits (once)
    if (!security::ResourceLimiter::isInitialized()) {
        security::ResourceLimiter::installSignalHandlers();
    }

    // Enterprise Security: FAIL-CLOSED - Check if system command execution is allowed
    auto* sandbox = security::ScopedSandbox::getCurrent();
    bool execution_allowed = false;
    if (sandbox) {
        execution_allowed = sandbox->getConfig().allow_exec &&
                           sandbox->getConfig().hasCapability(security::Capability::SYS_EXEC);
    }

    if (!execution_allowed) {
        throw std::runtime_error(fmt::format(
            "Security: {} execution denied by sandbox\n\n"
            "  Polyglot blocks can execute arbitrary code.\n"
            "  For security, execution is disabled by default.\n\n"
            "  The project owner can adjust the sandbox level in the project configuration.\n",
            language_id_));
    }

    // Get timeout from sandbox config
    unsigned int timeout = 30;
    if (sandbox) {
        timeout = sandbox->getConfig().max_cpu_seconds;
    }
    int timeout_ms = static_cast<int>(timeout) * 1000;
    // The thread's own deadline (the run's --timeout, a block's time limit)
    // bounds the wait too. This loop never asked for it, so a block here ran
    // to its end however short the limit around it was.
    {
        std::chrono::steady_clock::time_point deadline;
        bool script_wide = false;
        if (security::ResourceLimiter::currentDeadline(deadline, script_wide)) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now()).count();
            const int left_ms = left < 1 ? 1 : (left > timeout_ms ? timeout_ms : static_cast<int>(left));
            if (left_ms < timeout_ms) timeout_ms = left_ms;
        }
    }

    // This child's environment was fixed when it was started. Both engines
    // call reloadIfChanged() before every polyglot block (f229dd9b: "so
    // governance tightening takes effect mid-execution"), but a reload that
    // changed the environment policy -- blocked_read, the subprocess scrub
    // lists, network off (proxy stripping) -- never reached a child that was
    // already running: a <<shell>> started before the reload still printed a
    // variable every new child was denied. Restart it so this block runs under
    // the current policy. That discards the state these executors exist to
    // keep (c1d8208d), so it happens only when the policy really changed, and
    // it is announced. An empty key (no engine bound to this thread) is never
    // a reason to restart.
    if (started_ && isAlive()) {
        const SubprocessContainment now_containment =
            SubprocessContainment::fromCurrentSandbox(command_);
        const std::string now_key = childEnvPolicyKey(
            currentEnvScrubPolicy(EnvScrubScope::Program), &now_containment);
        if (!now_key.empty() && now_key != env_policy_key_) {
            fmt::print(stderr,
                       "[governance] Restarted the {} process: the environment policy changed "
                       "during the run, so state kept from earlier {} blocks is gone\n",
                       language_id_, language_id_);
            restart();
        } else if (!now_key.empty()) {
            const std::string now_digest = prepareChildConfinement(nullptr, /*build=*/false).digest;
            if (now_digest != confine_digest_) {
                fmt::print(stderr,
                           "[governance] Restarted the {} process: what it may touch on disk "
                           "changed during the run, so state kept from earlier {} blocks is gone\n",
                           language_id_, language_id_);
                restart();
            }
        }
    }

    // Lazy start
    if (!started_) {
        start();
    }

    // Auto-restart if process died between blocks
    if (!isAlive()) {
        started_ = false;
        restart();
    }

    // Wrap user code with sentinel protocol
    std::string wrapped = wrapCodeForExecution(code);

    // Send wrapped code to child's stdin
    if (!writeToChild(wrapped)) {
        // Process died while writing — restart and retry once
        started_ = false;
        restart();
        if (!writeToChild(wrapped)) {
            throw std::runtime_error(fmt::format(
                "Persistent {} executor: Process died during code submission",
                language_id_));
        }
    }

    // Read output until sentinel
    std::string stderr_text;
    std::string stdout_text;
    try {
        stdout_text = readUntilSentinel(stderr_text, timeout_ms);
    } catch (const std::runtime_error& e) {
        // Process might have crashed — drain any remaining stderr
        std::string extra_err = drainStderr();
        if (!extra_err.empty()) {
            stderr_text += extra_err;
        }
        // If process died, mark as not started for auto-restart on next call
        if (!isAlive()) {
            started_ = false;
        }
        throw std::runtime_error(fmt::format(
            "{} execution error: {}\n{}",
            language_id_, e.what(), stderr_text));
    }

    execution_count_++;

    // The loop reads one buffer of stderr per pass and returns at the sentinel,
    // so a long error's end, the marker with it, could still be in the pipe --
    // and would then have been the next block's.
    stderr_text += drainStderr();

    // The eval loop's report that the block raised (A348(a)). What the block
    // printed before that is its output, not its value.
    const auto failed = stderr_text.find(kBlockErrorMarker);
    if (failed != std::string::npos) {
        std::string message = stderr_text.substr(failed + std::strlen(kBlockErrorMarker));
        while (!message.empty() && message.back() == '\n') message.pop_back();
        stdout_buffer_.append(stdout_text);
        if (failed > 0) stderr_buffer_.append(stderr_text.substr(0, failed));
        throw std::runtime_error(message);
    }

    // Buffer stderr for getCapturedOutput()
    if (!stderr_text.empty()) {
        stderr_buffer_.append(stderr_text);
    }

    return parseOutput(stdout_text, stderr_text, 0);
}

interpreter::NaabVal PersistentProcessExecutor::callFunction(
    const std::string& function_name,
    const std::vector<interpreter::NaabVal>& args) {

    if (function_name == "exec" && !args.empty()) {
        if (args[0].isString()) {
            bool success = execute(args[0].asString());
            return interpreter::NaabVal::makeBool(success);
        }
        if (args[0].isInt()) {
            bool success = execute(std::to_string(args[0].asInt()));
            return interpreter::NaabVal::makeBool(success);
        }
    }

    throw std::runtime_error(fmt::format(
        "Persistent {} executor only supports 'exec(code_string)'",
        language_id_));
}

std::string PersistentProcessExecutor::getCapturedOutput() {
    std::string output = stdout_buffer_.getAndClear();
    std::string error_output = stderr_buffer_.getAndClear();
    if (!error_output.empty()) {
        output += "\n[" + language_id_ + " stderr]: " + error_output;
    }
    return output;
}

bool PersistentProcessExecutor::isInitialized() const {
    return true; // Initialized on first use (lazy start)
}

std::string PersistentProcessExecutor::getLanguage() const {
    return language_id_;
}

// Default output parsing — polyglot output is always returned as a string.
// Do NOT perform implicit type coercion (bool/int/float) — it leads to subtle bugs
// when numeric output is unexpectedly converted (e.g., year "2026" → int, then
// string.trim() fails with "Expected string value"). Users can explicitly convert
// with int(), float(), bool() if needed.
// NOTE: PersistentShellExecutor also overrides parseOutput() with the same no-coercion
// policy. Keep both implementations consistent.
interpreter::NaabVal PersistentProcessExecutor::parseOutput(
    const std::string& stdout_text, const std::string& /* stderr_text */,
    int /* implicit_exit_code */) const {

    // Trim trailing whitespace/newlines
    std::string result = stdout_text;
    while (!result.empty() && (result.back() == '\n' || result.back() == '\r' ||
                                result.back() == ' ' || result.back() == '\t')) {
        result.pop_back();
    }

    // Empty result -> null
    if (result.empty()) {
        return interpreter::NaabVal::makeNull();
    }

    // Return as string (always)
    return interpreter::NaabVal::makeString(result);
}

// === Private methods ===

bool PersistentProcessExecutor::writeToChild(const std::string& data) {
#ifdef _WIN32
    (void)data;
    return false;
#else
    if (stdin_pipe_fd_ < 0) return false;

    size_t total_written = 0;
    while (total_written < data.size()) {
        ssize_t written = write(stdin_pipe_fd_, data.c_str() + total_written,
                                data.size() - total_written);
        if (written < 0) {
            if (errno == EINTR) continue;
            if (errno == EPIPE) return false; // Child dead
            return false;
        }
        total_written += static_cast<size_t>(written);
    }
    return true;
#endif // !_WIN32
}

std::string PersistentProcessExecutor::readUntilSentinel(std::string& stderr_text, int timeout_ms) {
#ifdef _WIN32
    (void)stderr_text; (void)timeout_ms;
    throw std::runtime_error("readUntilSentinel not supported on Windows");
#else
    std::string accumulated;
    std::string sentinel = getSentinel();
    std::string sentinel_line = sentinel + "\n";

    auto start_time = std::chrono::steady_clock::now();

    char buf[4096];

    while (true) {
        // Calculate remaining timeout
        auto now = std::chrono::steady_clock::now();
        int elapsed_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(now - start_time).count());
        int remaining_ms = timeout_ms - elapsed_ms;

        if (remaining_ms <= 0) {
            // Timeout — kill the process
            if (child_pid_ > 0) {
                // A251: the child's whole group, so what it started dies too.
                int status = 0;
                naab::childgroups::killAndReap(child_pid_, own_group_, &status);
                child_pid_ = -1;
                own_group_ = false;
            }
            started_ = false;
            throw std::runtime_error(fmt::format(
                "Persistent {} executor: Timeout after {}ms waiting for output",
                language_id_, timeout_ms));
        }

        // Poll stdout with remaining timeout
        struct pollfd fds[2];
        fds[0].fd = stdout_pipe_fd_;
        fds[0].events = POLLIN;
        fds[1].fd = stderr_pipe_fd_;
        fds[1].events = POLLIN;

        int poll_ret = poll(fds, 2, std::min(remaining_ms, 100)); // Poll at most 100ms at a time

        if (poll_ret < 0) {
            if (errno == EINTR) continue;
            throw std::runtime_error(fmt::format(
                "Persistent {} executor: poll() error: {}",
                language_id_, strerror(errno)));
        }

        // Read stderr (non-blocking, always drain)
        if (fds[1].revents & POLLIN) {
            ssize_t n = read(stderr_pipe_fd_, buf, sizeof(buf) - 1);
            if (n > 0) {
                buf[n] = '\0';
                stderr_text += buf;
            }
        }

        // Read stdout
        if (fds[0].revents & POLLIN) {
            ssize_t n = read(stdout_pipe_fd_, buf, sizeof(buf) - 1);
            if (n > 0) {
                buf[n] = '\0';
                accumulated += buf;

                // Check if sentinel appears on its own line
                // Look for "\n<sentinel>\n" or accumulated starts with "<sentinel>\n"
                std::string::size_type pos = std::string::npos;

                // Check for sentinel at start of accumulated
                if (accumulated.find(sentinel_line) == 0) {
                    pos = 0;
                } else {
                    // Check for sentinel after a newline
                    std::string needle = "\n" + sentinel_line;
                    pos = accumulated.find(needle);
                    if (pos != std::string::npos) {
                        pos += 1; // Skip the leading \n
                    } else {
                        // Check if accumulated ends with "\n<sentinel>" (no trailing \n yet)
                        std::string end_needle = "\n" + sentinel;
                        if (accumulated.size() >= end_needle.size() &&
                            accumulated.compare(accumulated.size() - end_needle.size(),
                                               end_needle.size(), end_needle) == 0) {
                            pos = accumulated.size() - sentinel.size();
                        }
                        // Or starts with sentinel (no leading \n)
                        if (pos == std::string::npos && accumulated == sentinel) {
                            pos = 0;
                        }
                    }
                }

                if (pos != std::string::npos) {
                    // Found sentinel — return everything before it
                    return accumulated.substr(0, pos);
                }
            } else if (n == 0) {
                // EOF — child closed stdout (process died)
                started_ = false;
                if (!accumulated.empty()) {
                    throw std::runtime_error(fmt::format(
                        "Persistent {} executor: Process exited unexpectedly.\nPartial output: {}",
                        language_id_, accumulated));
                }
                throw std::runtime_error(fmt::format(
                    "Persistent {} executor: Process exited unexpectedly",
                    language_id_));
            }
        }

        // Check for HUP/ERR on stdout (process died)
        if (fds[0].revents & (POLLHUP | POLLERR)) {
            // Try one more read to get remaining data
            ssize_t n = read(stdout_pipe_fd_, buf, sizeof(buf) - 1);
            if (n > 0) {
                buf[n] = '\0';
                accumulated += buf;

                // One last sentinel check
                std::string needle = "\n" + sentinel;
                auto pos = accumulated.find(sentinel);
                if (pos != std::string::npos) {
                    // Verify it's on its own line
                    if (pos == 0 || accumulated[pos - 1] == '\n') {
                        return accumulated.substr(0, pos);
                    }
                }
            }

            started_ = false;
            if (!accumulated.empty()) {
                throw std::runtime_error(fmt::format(
                    "Persistent {} executor: Process exited unexpectedly.\nPartial output: {}",
                    language_id_, accumulated));
            }
            throw std::runtime_error(fmt::format(
                "Persistent {} executor: Process exited unexpectedly",
                language_id_));
        }
    }
#endif // !_WIN32
}

std::string PersistentProcessExecutor::drainStderr() {
#ifdef _WIN32
    return "";
#else
    if (stderr_pipe_fd_ < 0) return "";

    std::string result;
    char buf[4096];

    while (true) {
        ssize_t n = read(stderr_pipe_fd_, buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = '\0';
            result += buf;
        } else {
            break; // EAGAIN (no data) or error
        }
    }
    return result;
#endif // !_WIN32
}

void PersistentProcessExecutor::setNonBlocking(int fd) {
#ifndef _WIN32
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
#else
    (void)fd;
#endif
}

std::string PersistentProcessExecutor::getRuntimeVersion() const {
    return probeRuntimeVersion(command_, {"--version"});
}

} // namespace runtime
} // namespace naab
