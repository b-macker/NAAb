// OS confinement of embedded Python (Bundle 24 PR 4). See
// include/naab/python_confinement.h and docs/plan-os-confinement.md,
// decisions 17-22.

#include "naab/python_confinement.h"

#include "naab/governance.h"
#include "naab/landlock.h"
#include "naab/python_c_wrapper.h"
#include "naab/resource_limits.h"
#include "naab/sandbox.h"

#include <atomic>
#include <chrono>
#include <cerrno>
#include <condition_variable>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <pthread.h>
#include <sys/stat.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace naab {
namespace pyconf {

namespace gov = naab::governance;
namespace ol = naab::oscage;

namespace {

std::atomic<bool> g_active{false};
std::atomic<unsigned long> g_partners{0};
thread_local bool t_on_confined = false;

int confinedActiveForHook() { return g_active.load(std::memory_order_acquire) ? 1 : 0; }

// Everything a block reads from its thread, copied from the caller and
// installed on the partner for the job's duration.
struct Job {
    const std::function<void()>* work = nullptr;
    gov::GovernanceEngine* engine = nullptr;
    std::optional<security::SandboxConfig> sandbox;
    std::vector<std::string> function_stack;
    std::string tool_role;
    gov::GovernanceEngine::ThreadCheckContext check_context;
    gov::GovernanceEngine::CheckSubject check_subject;
    gov::GovernanceEngine::CheckLocationSource location_source;
    bool in_agent_turn = false;
    unsigned long owner = 0;
    std::exception_ptr error;
    bool done = false;
};

class Partner {
public:
    // Starts the thread and waits until it has confined itself (or failed);
    // `ruleset` must stay open until then, which it does: it is ours until
    // this constructor returns.
    Partner(ol::Ruleset ruleset, std::string key) : key_(std::move(key)) {
        const int fd = ruleset.fd();
        thread_ = std::thread([this, fd] { run(fd); });
        std::unique_lock<std::mutex> lk(m_);
        cv_.wait(lk, [&] { return started_; });
    }
    ~Partner() {
        {
            std::lock_guard<std::mutex> lk(m_);
            quit_ = true;
        }
        cv_.notify_all();
        if (thread_.joinable()) thread_.join();
    }
    Partner(const Partner&) = delete;
    Partner& operator=(const Partner&) = delete;

    const std::string& key() const { return key_; }
    int startError() const { return start_error_; }

    void submit(Job& job) {
        {
            std::lock_guard<std::mutex> lk(m_);
            job_ = &job;
        }
        cv_.notify_all();
        std::unique_lock<std::mutex> lk(m_);
        cv_.wait(lk, [&] { return job.done; });
    }

private:
    void run(int fd) {
        int err = ol::applyToThisThread(fd);
        void* tstate = nullptr;
        if (err == 0) {
            t_on_confined = true;
            // A thread state of its own, as the async pool's workers have:
            // python_c_gil_acquire() then restores it instead of PyGILState.
            tstate = python_c_create_thread_state();
            if (tstate) python_c_set_thread_state(tstate);
        }
        {
            std::lock_guard<std::mutex> lk(m_);
            start_error_ = err;
            started_ = true;
        }
        cv_.notify_all();
        if (err != 0) return;
        for (;;) {
            Job* job = nullptr;
            {
                std::unique_lock<std::mutex> lk(m_);
                cv_.wait(lk, [&] { return quit_ || job_ != nullptr; });
                if (job_ == nullptr) break;  // quit, nothing pending
                job = job_;
                job_ = nullptr;
            }
            runJob(*job);
            {
                std::lock_guard<std::mutex> lk(m_);
                job->done = true;
            }
            cv_.notify_all();
        }
        if (tstate) python_c_destroy_thread_state(tstate);
    }

    static void runJob(Job& job) {
        using GE = gov::GovernanceEngine;
        GE::setCurrent(job.engine);
        std::optional<security::ScopedSandbox> sandbox;
        if (job.sandbox) sandbox.emplace(*job.sandbox);
        std::vector<std::string> own_stack = job.engine->swapFunctionStack(job.function_stack);
        const std::string own_role = job.engine->pushActiveToolRole(job.tool_role);
        GE::ThreadCheckContext own_ctx = GE::exchangeThreadCheckContext(job.check_context);
        GE::CheckSubject own_subject = GE::exchangeThreadCheckSubject(job.check_subject);
        GE::CheckLocationSource own_source = GE::exchangeCheckLocationSource(job.location_source);
        const bool own_turn = GE::exchangeInAgentTurn(job.in_agent_turn);
        python_c_set_running_owner(job.owner);
        try {
            (*job.work)();
        } catch (...) {
            job.error = std::current_exception();
        }
        python_c_set_running_owner(0);
        GE::exchangeInAgentTurn(own_turn);
        GE::exchangeCheckLocationSource(own_source);
        GE::exchangeThreadCheckSubject(std::move(own_subject));
        GE::exchangeThreadCheckContext(std::move(own_ctx));
        job.engine->popActiveToolRole(own_role);
        job.engine->swapFunctionStack(std::move(own_stack));
        sandbox.reset();
        GE::setCurrent(nullptr);
    }

    std::string key_;
    std::thread thread_;
    std::mutex m_;
    std::condition_variable cv_;
    bool started_ = false;
    int start_error_ = 0;
    bool quit_ = false;
    Job* job_ = nullptr;
};

// One partner per calling thread (decision 17). Destroyed -- quit and joined --
// when the caller exits, or when its ruleset changes (decision 22).
thread_local std::unique_ptr<Partner> t_partner;

// The last plan this caller compiled, and what it was compiled from. The walk
// that compiles one lists directories and decides every entry in them (about
// 20 ms in a small project, observed), so a block whose inputs have not moved
// reuses it: the same rules object (held, so its address cannot be reused),
// the same thread inputs (childConfinementInputs: role, grants, the engine's
// protected-path lists), the same exec decision, and every listed directory
// unchanged on disk (a file created or removed there updates its mtime and
// ctime). Anything else differing compiles the plan again.
struct DirStamp {
    bool present = false;
    dev_t dev = 0;
    ino_t ino = 0;
    struct timespec mtime{};
    struct timespec ctime{};
};

DirStamp stampOf(const std::string& dir) {
    DirStamp d;
    struct stat st{};
    if (::stat(dir.c_str(), &st) != 0) return d;
    d.present = true;
    d.dev = st.st_dev;
    d.ino = st.st_ino;
#ifdef __APPLE__
    d.mtime = st.st_mtimespec;
    d.ctime = st.st_ctimespec;
#else
    d.mtime = st.st_mtim;
    d.ctime = st.st_ctim;
#endif
    return d;
}

bool sameStamp(const DirStamp& a, const DirStamp& b) {
    return a.present == b.present && a.dev == b.dev && a.ino == b.ino &&
           a.mtime.tv_sec == b.mtime.tv_sec && a.mtime.tv_nsec == b.mtime.tv_nsec &&
           a.ctime.tv_sec == b.ctime.tv_sec && a.ctime.tv_nsec == b.ctime.tv_nsec;
}

struct CachedPlan {
    bool valid = false;
    gov::GovernanceEngine* engine = nullptr;
    std::shared_ptr<const gov::GovernanceRules> rules;
    std::string inputs;
    bool exec_ok = false;
    std::vector<std::pair<std::string, DirStamp>> listed;
    std::string key;
};
thread_local CachedPlan t_cached;

bool cachedPlanHolds(gov::GovernanceEngine* engine, const std::shared_ptr<const gov::GovernanceRules>& rules,
                     const std::string& inputs, bool exec_ok) {
    if (!t_cached.valid || t_cached.engine != engine || t_cached.rules != rules ||
        t_cached.inputs != inputs || t_cached.exec_ok != exec_ok)
        return false;
    for (const auto& d : t_cached.listed)
        if (!sameStamp(d.second, stampOf(d.first))) return false;
    return true;
}

// The interpreter's module-search roots that exist: what the confined thread
// must still read to import its modules. A root that does not exist gets no
// rule (a rule needs an open file descriptor).
std::vector<std::string> existingRuntimeRoots() {
    std::vector<std::string> out;
    const char* const* roots = nullptr;
    const int n = python_c_runtime_roots(&roots);
    for (int i = 0; i < n; ++i) {
        if (!roots[i] || !*roots[i]) continue;
        std::error_code ec;
        if (!std::filesystem::exists(roots[i], ec) || ec) continue;
        out.emplace_back(roots[i]);
    }
    return out;
}

void submitTo(Partner& partner, gov::GovernanceEngine* engine, const std::function<void()>& work);

// Decision 25: a block that could not be confined is refused through
// enforce() (rule security.os_confinement): HARD under "required", DETECT
// otherwise, recorded either way. The throw after it is for where enforce()
// returns (it does not under enforce, the only mode that confines): the block
// is never run unconfined.
[[noreturn]] void refuse(gov::GovernanceEngine* engine, const std::string& why) {
    if (engine) engine->refuseConfinement("this Python block", why);
    throw std::runtime_error(
        "Python execution error: this block was not run, because it could not be "
        "confined (" + why + ")\n\n"
        "  Help:\n"
        "  - Under mode: enforce, Python blocks run on a thread the operating system "
        "confines with the project's file rules\n");
}

}  // namespace

// A273, decision 32 (Bundle 24 PR 6): one embedded Python block runs at a
// time in the process. Every block shares __main__'s dictionary -- what
// docs/GOVERNANCE-LIMITS.md 2.3 documents, a variable one block sets being
// visible to later blocks -- so two blocks that overlapped (async fns, while
// one slept or waited on I/O with the GIL released) overwrote each other's
// bound variables: four blocks that should sum to 10 returned 4, 8, 12 or 16.
// The turn is taken on the CALLER's thread, around the hand-off to its
// partner, and released when the block is done. A thread waiting for it
// still answers to its time limit: the waiting counts toward the block's
// limit, and a fired limit ends the wait as a timeout.
namespace {
std::mutex g_turn_mutex;
std::condition_variable g_turn_cv;
bool g_turn_taken = false;
thread_local int t_turn_depth = 0;

class BlockTurn {
public:
    BlockTurn() {
        if (t_turn_depth++ > 0) return;   // this thread already holds the turn
        std::unique_lock<std::mutex> lock(g_turn_mutex);
        while (g_turn_taken) {
            g_turn_cv.wait_for(lock, std::chrono::milliseconds(20));
            if (security::ResourceLimiter::isTimeoutTriggered()) {
                --t_turn_depth;
                throw std::runtime_error(
                    "Python block timeout: the block waited for another Python block past "
                    "its time limit\n\n"
                    "  Help:\n"
                    "  - Embedded Python blocks run one at a time, so time spent waiting for "
                    "another block counts toward this block's limit\n");
            }
        }
        g_turn_taken = true;
        owner_ = true;
    }
    ~BlockTurn() {
        --t_turn_depth;
        if (!owner_) return;
        {
            std::lock_guard<std::mutex> lock(g_turn_mutex);
            g_turn_taken = false;
        }
        g_turn_cv.notify_one();
    }
    BlockTurn(const BlockTurn&) = delete;
    BlockTurn& operator=(const BlockTurn&) = delete;
private:
    bool owner_ = false;
};
}  // namespace

bool onConfinedPythonThread() { return t_on_confined; }

bool confinedPythonActive() { return g_active.load(std::memory_order_acquire); }

unsigned long partnersStarted() { return g_partners.load(std::memory_order_relaxed); }

void runEmbeddedPython(const std::function<void()>& work) {
    // Already on a confined thread (a block that reaches Python again, which
    // nothing does today): run here, inside the domain. The caller's thread
    // holds the turn.
    if (t_on_confined) {
        work();
        return;
    }
    BlockTurn turn;   // A273: one block at a time
    gov::GovernanceEngine* engine = gov::GovernanceEngine::getCurrent();
    // A281: a thread that holds no engine of its own (no route reaches here
    // today; a new one would) takes the run's engine, as the audit hook does
    // for a thread a block spawns (A85). Before, such a block ran on the
    // caller, unconfined, with no message. Only a process that never made an
    // engine current -- an ungoverned run, which confines nothing -- runs here.
    if (!engine) engine = gov::GovernanceEngine::getProcessCurrent();
    if (!engine) {
        work();
        return;
    }
    // Decision 31 (A272): this block's function scope and role join every
    // later judgment the hook and the confined thread make from one.
    engine->notePythonScope();
    // No execute right unless the program may start processes: a fork from
    // the confined thread keeps its domain, and execve then needs EXECUTE.
    const security::SandboxConfig sandbox_now = security::ScopedSandbox::effectiveConfig();
    const bool exec_ok = sandbox_now.allow_exec &&
                         sandbox_now.hasCapability(security::Capability::SYS_EXEC);
    const auto rules_now = engine->getRulesPtr();
    const std::string inputs_now = engine->childConfinementInputs();
    if (t_partner && cachedPlanHolds(engine, rules_now, inputs_now, exec_ok) &&
        t_partner->key() == t_cached.key) {
        submitTo(*t_partner, engine, work);
        return;
    }
    t_cached.valid = false;

    gov::GovernanceEngine::ChildConfinementNeeds needs;
    needs.read = existingRuntimeRoots();
    needs.deny.push_back("/proc");  // decision 21
    needs.every_python_scope = true;  // decision 31
    const auto plan = engine->childConfinementPlan(needs);
    if (!plan.confine) {
        work();
        return;
    }
    if (!plan.unavailable.empty()) {
        const auto rules = engine->getRulesPtr();
        if (rules && rules->os_confinement_config == "required")
            refuse(engine, "this project's governance requires OS confinement, and it is not "
                   "available here: " + plan.unavailable);
        work();  // "auto": the audit hook alone (CONTRA-013 says so at load)
        return;
    }

    // The digest names the rules under the project and the policy; the rules
    // outside it (a protected file's siblings in a shared /tmp) do not restart
    // a persistent child, and do not replace a partner either.
    const std::string key = plan.digest + (exec_ok ? ";exec=1" : ";exec=0");

    if (!t_partner || t_partner->key() != key) {
        t_partner.reset();  // decision 22: the old one is joined, never reused
        ol::Ruleset ruleset;
        std::string err;
        if (!ruleset.create(plan.abi, plan.handled_fs, plan.handled_net, err)) refuse(engine, err);
        for (const auto& rule : plan.rules) {
            uint64_t rights = rule.second;
            if (!exec_ok) rights &= ~ol::fs::EXECUTE;
            if (rights == 0) continue;
            if (!ruleset.addPath(rule.first, rights, err)) refuse(engine, err);
        }
        for (auto port : plan.connect_ports)
            if (!ruleset.addPort(port, ol::net::CONNECT_TCP, err)) refuse(engine, err);
        static std::once_flag hook_once;
        std::call_once(hook_once, [] { python_c_set_confined_active(&confinedActiveForHook); });
        std::unique_ptr<Partner> partner;
        try {
            partner = std::make_unique<Partner>(std::move(ruleset), key);
        } catch (const std::system_error& e) {
            // A non-root process at `standard` while another thread's block
            // holds RLIMIT_NPROC at 0 cannot start a thread: refuse the block
            // rather than run it unconfined.
            refuse(engine, std::string("its thread could not be started: ") + e.what());
        }
        if (const int e = partner->startError()) {
            partner.reset();
            refuse(engine, ol::restrictFailureReason(e));
        }
        g_partners.fetch_add(1, std::memory_order_relaxed);
        g_active.store(true, std::memory_order_release);
        t_partner = std::move(partner);
    }
    t_cached.engine = engine;
    t_cached.rules = rules_now;
    t_cached.inputs = inputs_now;
    t_cached.exec_ok = exec_ok;
    t_cached.listed.clear();
    for (const auto& d : plan.listed) t_cached.listed.emplace_back(d, stampOf(d));
    t_cached.key = key;
    t_cached.valid = true;
    submitTo(*t_partner, engine, work);
}

namespace {
void submitTo(Partner& partner, gov::GovernanceEngine* engine, const std::function<void()>& work) {
    using GE = gov::GovernanceEngine;
    Job job;
    job.work = &work;
    job.engine = engine;
    if (auto* sb = security::ScopedSandbox::getCurrent()) job.sandbox = sb->getConfig();
    // Read the caller's context by swapping it out and straight back.
    job.function_stack = engine->swapFunctionStack({});
    engine->swapFunctionStack(job.function_stack);
    job.tool_role = engine->activeToolRole();
    job.check_context = GE::exchangeThreadCheckContext({});
    GE::exchangeThreadCheckContext(job.check_context);
    job.check_subject = GE::exchangeThreadCheckSubject({});
    GE::exchangeThreadCheckSubject(job.check_subject);
    job.location_source = GE::exchangeCheckLocationSource({});
    GE::exchangeCheckLocationSource(job.location_source);
    job.in_agent_turn = GE::exchangeInAgentTurn(false);
    GE::exchangeInAgentTurn(job.in_agent_turn);
    // The caller's deadline fires with the caller's key (pthread_self, the
    // key python_c_interrupt matches): the confined thread registers under it.
    // A C cast: pthread_t is an integer on Linux and a pointer on macOS.
    job.owner = (unsigned long)pthread_self();
    partner.submit(job);
    if (job.error) std::rethrow_exception(job.error);
}
}  // namespace

}  // namespace pyconf
}  // namespace naab
