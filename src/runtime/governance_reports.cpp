// governance_reports.cpp — GovernanceEngine report generation, audit, plugins
// Extracted from governance.cpp lines 5603-7484

#include "naab/run_history.h"
#include "naab/child_groups.h"
#include "naab/atomic_file.h"
#include "naab/bounded_jsonl.h"
#include "naab/env_snapshot.h"
#include "naab/governance.h"
#include "naab/utf8_text.h"
#include "naab/paths.h"
#include "naab/telemetry_forwarder.h"
#include "naab/error_sanitizer.h"
#include "naab/crypto_utils.h"
#include "naab/project_files.h"
#include "naab/language_registry.h"
#include "naab/interpreter.h"
#include "naab/analyzer/task_pattern_detector.h"
#include "naab/analyzer/syntactic_analyzer.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <regex>
#include "naab/rx.h"
#include <chrono>
#include <functional>
#include <unordered_set>
#ifndef _WIN32
#  include <unistd.h>
#  include <sys/file.h>
#  include <sys/wait.h>
#  include <signal.h>
#  include <fcntl.h>
#else
#  include <windows.h>
#endif
#include "naab/subprocess_helpers.h"
#include <fmt/core.h>

#include "naab/safe_print.h"
// The evidence files' cross-process lock. Every writer of a chained file takes
// it before reading the tail and keeps it until its line is flushed (A164), so
// two processes cannot seal onto one predecessor. POSIX: flock on the writer's
// own descriptor. Windows had none until A165 -- flock was compiled out, and
// processes sharing a telemetry file broke its chain. There the lock is one
// byte far past any real end of file: a Windows range lock is mandatory for
// other handles, and chainPrevLocked() reads the tail through its own handle,
// so locking the file's content would refuse that read. Blocking, like flock.
#ifdef _WIN32
#  include <io.h>
static const DWORD kEvidenceLockOffsetHigh = 0x7FFFFFFF;
#endif
static bool lockEvidenceFile(FILE* f) {
#ifndef _WIN32
    return ::flock(fileno(f), LOCK_EX) == 0;
#else
    HANDLE h = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f)));
    if (h == INVALID_HANDLE_VALUE) return false;
    OVERLAPPED ov{};
    ov.Offset = 0;
    ov.OffsetHigh = kEvidenceLockOffsetHigh;
    return LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &ov) != 0;
#endif
}
// Flush, then unlock: the next writer reads the tail (A164).
static void unlockEvidenceFile(FILE* f) {
    fflush(f);
#ifndef _WIN32
    ::flock(fileno(f), LOCK_UN);
#else
    HANDLE h = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(f)));
    if (h == INVALID_HANDLE_VALUE) return;
    OVERLAPPED ov{};
    ov.Offset = 0;
    ov.OffsetHigh = kEvidenceLockOffsetHigh;
    UnlockFileEx(h, 0, 1, 0, &ov);
#endif
}

// Helper: checked fwrite with failure counter (warns once on first failure)
static bool checkedWrite(FILE* fp, const std::string& line,
                         std::atomic<int>& failure_counter) {
    size_t written = fwrite(line.c_str(), 1, line.size(), fp);
    if (written != line.size()) {
        int prev = failure_counter.fetch_add(1, std::memory_order_relaxed);
        if (prev == 0) {
            fprintf(stderr, "[governance] WARNING: telemetry write failed "
                "(wrote %zu/%zu bytes)\n", written, line.size());
        }
        return false;
    }
    return true;
}

// Forward declarations for symbols defined in other governance translation units
namespace naab {
std::pair<std::vector<std::string>, std::vector<std::string>>
lookupCweOwasp(const std::string& rule_name);  // defined in governance_engine.cpp
} // namespace naab

namespace naab {
namespace governance {
std::string normalizeLanguage(const std::string& language);  // defined in governance_checks.cpp
} // namespace governance
} // namespace naab

namespace naab {
namespace interpreter {
extern thread_local Interpreter* g_current_interpreter;  // defined in interpreter.cpp
} // namespace interpreter
} // namespace naab

namespace naab {
namespace governance {

// Defined below (after computeHash): tail-read of the last chained hash in a
// JSONL file, used to anchor hash chains to the file across runs/processes.
static std::string readLastChainedHash(const std::string& path);

// --- Audit Trail ---
void GovernanceEngine::logAuditEvent(const std::string& event_type,
                                      const std::string& rule_name,
                                      const std::string& message,
                                      const std::string& file, int line) {
    if (rules().audit.level == "none") return;
    std::lock_guard<std::mutex> lock(audit_mutex_);

    std::string output_file = rules().audit.output_file;
    if (output_file.empty()) output_file = ".governance-audit.jsonl";

    // Build entry
    nlohmann::json entry;
    entry["timestamp"] = std::chrono::system_clock::now().time_since_epoch().count();
    entry["event"] = event_type;
    entry["rule"] = rule_name;
    entry["message"] = message;
    if (!file.empty()) entry["file"] = error::ErrorSanitizer::sanitizeFilePaths(file);
    if (line > 0) entry["line"] = line;

    // Include config rationale in audit entries when available
    std::string rationale = lookupRationale(rule_name);
    if (!rationale.empty()) entry["rationale"] = rationale;

    // Tamper-evident hash chain — seed from the file's tail on this process's
    // first audit write so the chain links across runs instead of restarting
    // at genesis (which made whole-run deletion undetectable).
    if (rules().audit.tamper_evidence.enabled) {
        if (last_audit_hash_.empty()) {
            std::string tail = readLastChainedHash(output_file);
            if (!tail.empty()) last_audit_hash_ = tail;
        }
        entry["prev_hash"] = last_audit_hash_.empty()
            ? rules().audit.tamper_evidence.chain_genesis
            : last_audit_hash_;
        last_audit_hash_ = computeAuditHash(naab::text::dumpEvidence(entry));
        entry["hash"] = last_audit_hash_;
    }

    try {
        std::ofstream ofs(output_file, std::ios::app);
        if (ofs.is_open()) {
            ofs << naab::text::dumpEvidence(entry) << "\n";
            if (ofs.fail()) {
                audit_write_failures_.fetch_add(1, std::memory_order_relaxed);
                naab::safePrint(stderr, "[governance] AUDIT WRITE FAILURE: write to {} failed\n",
                           output_file);
            }
        } else {
            audit_write_failures_.fetch_add(1, std::memory_order_relaxed);
            naab::safePrint(stderr, "[governance] AUDIT WRITE FAILURE: cannot open {}\n",
                       output_file);
        }
    } catch (const std::exception& e) {
        audit_write_failures_.fetch_add(1, std::memory_order_relaxed);
        naab::safePrint(stderr, "[governance] AUDIT WRITE FAILURE: {}\n", e.what());
    } catch (...) {
        audit_write_failures_.fetch_add(1, std::memory_order_relaxed);
        naab::safePrint(stderr, "[governance] AUDIT WRITE FAILURE: unknown error\n");
    }
}

void GovernanceEngine::logPolyglotExecution(const std::string& language,
                                              const std::vector<std::string>& bound_vars,
                                              int64_t duration_us,
                                              const std::string& file, int line,
                                              const std::string& runtime_version) {
    if (!rules().audit.log_events.polyglot_executed &&
        !rules().audit.log_events.polyglot_timing) return;

    std::string vars_str;
    for (size_t i = 0; i < bound_vars.size(); ++i) {
        if (i > 0) vars_str += ", ";
        vars_str += bound_vars[i];
    }

    std::string msg = "lang=" + language;
    if (!runtime_version.empty()) msg += " runtime=" + runtime_version;
    if (!vars_str.empty()) msg += " vars=[" + vars_str + "]";
    if (rules().audit.log_events.polyglot_timing) {
        msg += " duration=" + std::to_string(duration_us) + "us";
    }

    logAuditEvent("polyglot_executed", "polyglot", msg, file, line);
}

void GovernanceEngine::logTaintDecision(const std::string& var_name,
                                         const std::string& decision,
                                         const std::string& sink,
                                         const std::string& file, int line) {
    if (!rules().audit.log_events.taint_decisions) return;

    std::string msg = "var=" + var_name + " decision=" + decision;
    if (!sink.empty()) msg += " sink=" + sink;

    logAuditEvent("taint_decision", "taint_tracking", msg, file, line);
}

void GovernanceEngine::logContractCheck(const std::string& func_name,
                                         const std::string& result,
                                         const std::string& detail,
                                         const std::string& file, int line) {
    if (!rules().audit.log_events.contract_checks) return;

    std::string msg = "func=" + func_name + " result=" + result;
    if (!detail.empty()) msg += " " + detail;

    logAuditEvent("contract_check", "contracts", msg, file, line);
}

std::string GovernanceEngine::computeAuditHash(const std::string& data) const {
    return computeHash(data, rules().audit.tamper_evidence);
}

std::string GovernanceEngine::computeHash(const std::string& data,
    const TamperEvidenceConfig& te) const {
    // HMAC-SHA256 when key configured; plain SHA-256 fallback (both cryptographic)
    if (!te.hmac_key.empty()) {
        return security::CryptoUtils::hmacSha256(data, te.hmac_key);
    }
    return security::CryptoUtils::sha256(data);
}

// ISO timestamp for chain anchor events (RunStart/RunEnd)
static std::string isoTimestampNow() {
    auto now = std::chrono::system_clock::now();
    auto t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    char ts_buf[32];
    std::strftime(ts_buf, sizeof(ts_buf), "%Y-%m-%dT%H:%M:%S", &tm_buf);
    return std::string(ts_buf);
}

// Read the hash of the last chained event in a JSONL file. Scans backward at
// most 64KB from the end for the last line carrying a "hash" field. Returns ""
// when the file is missing, empty, or has no chained events in the window.
// Callers hold the file's flock, so the tail is stable during the read.
static std::string readLastChainedHash(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return "";
    ifs.seekg(0, std::ios::end);
    std::streamoff size = ifs.tellg();
    if (size <= 0) return "";
    const std::streamoff kWindow = 64 * 1024;
    std::streamoff start = size > kWindow ? size - kWindow : 0;
    ifs.seekg(start);
    std::string window(static_cast<size_t>(size - start), '\0');
    ifs.read(&window[0], size - start);
    window.resize(static_cast<size_t>(ifs.gcount()));

    size_t pos = window.size();
    while (pos > 0) {
        size_t nl = window.rfind('\n', pos - 1);
        size_t line_start = (nl == std::string::npos) ? 0 : nl + 1;
        std::string line = window.substr(line_start, pos - line_start);
        // Match "hash":" exactly — the leading quote excludes "prev_hash".
        if (line.find("\"hash\":\"") != std::string::npos) {
            try {
                auto ev = nlohmann::json::parse(line);
                if (ev.contains("hash") && ev["hash"].is_string()) {
                    return ev["hash"].get<std::string>();
                }
            } catch (...) {
                // Partial line at the window boundary or corrupt JSON —
                // keep scanning toward the file start.
            }
        }
        if (nl == std::string::npos || nl == 0) break;
        pos = nl;
    }
    return "";
}

// One way to the webhook for every telemetry line. Lock order: callers may
// hold telemetry_hash_mutex_ (the anchors are forwarded from inside the chain
// step); this takes telemetry_fwd_mutex_ and then the forwarder's own lock,
// and nothing takes them in the other order.
void GovernanceEngine::forwardTelemetry(const std::string& json_line) const {
    std::shared_ptr<TelemetryForwarder> fwd;
    {
        std::lock_guard<std::mutex> lock(telemetry_fwd_mutex_);
        fwd = telemetry_forwarder_;
    }
    if (fwd) fwd->enqueue(json_line);
}

// File-anchored chain: prev_hash for the next event comes from the output
// file's tail (authoritative — links across runs and flock-serialized
// concurrent writers), falling back to the in-memory hash, then genesis.
// Lazily writes the RunStart anchor before this process's first chained
// event. Requires telemetry_hash_mutex_ held and fp open + flocked.
std::string GovernanceEngine::chainPrevLocked(FILE* fp) const {
    const auto& te = rules().telemetry_output.tamper_evidence;
    // Flush buffered writes first: batched writers (writeTelemetry's check
    // loop) hold fp across many events, and the tail read below goes to the
    // file on disk — unflushed lines would make it return a stale hash.
    fflush(fp);
    std::string prev = readLastChainedHash(rules().telemetry_output.output_file);
    if (prev.empty()) {
        prev = last_telemetry_hash_.empty() ? te.chain_genesis
                                            : last_telemetry_hash_;
    }
    if (!run_start_emitted_) {
        run_start_emitted_ = true;
        nlohmann::json rs;
        rs["run_id"] = run_id_;
        rs["agent_id"] = agent_id_;
        rs["event_type"] = "RunStart";
        rs["timestamp"] = isoTimestampNow();
        // Run identity. Without these, telemetry cannot say which config
        // produced it: report.py reads src/govern.json, which need not be the
        // file that ran, and the prose-arm verification had to be settled by
        // asking a human which arm had executed.
        //
        // Added before computeHash below, so they sit INSIDE the hashed payload
        // and cannot be edited after the fact without breaking the chain.
        rs["config_fingerprint"] = config_fingerprint_.empty()
            ? std::string("unset") : config_fingerprint_;
        rs["mandate_digest"] = mandate_digest_.empty()
            ? std::string("unset") : mandate_digest_;
        // Bundle 24 PR 3: what confined this run's child processes. In the
        // hashed payload with the identity above.
        {
            const std::string oc = osConfinementShort();
            rs["confinement"] = oc.empty() ? std::string("none") : oc;
        }
#ifndef _WIN32
        rs["pid"] = static_cast<long>(getpid());
#endif
        rs["prev_hash"] = prev;
        last_telemetry_hash_ = computeHash(naab::text::dumpEvidence(rs), te);
        rs["hash"] = last_telemetry_hash_;
        if (checkedWrite(fp, naab::text::dumpEvidence(rs) + "\n", telemetry_write_failures_))
            agent_events_written_.fetch_add(1, std::memory_order_relaxed);
        // Forwarded before the event that triggered it, as in the file; a
        // SIEM that never saw RunStart cannot anchor the chain it receives.
        forwardTelemetry(naab::text::dumpEvidence(rs));
        chained_events_this_run_++;
        prev = last_telemetry_hash_;
    }
    return prev;
}

// RunEnd anchor: declares this run's chained event count so the verifier can
// detect trailing truncation of a run.
//
// NOT write-once. writeReports() is called from ~17 sites and a clean
// execute() is not the last of them: main.cpp's contract, quality-gate and
// baseline exits all call it again after the run has already been sealed.
// A write-once RunEnd leaves those later events undeclared, and the verifier
// reports a hard BREAK ("declares 737 but 785 observed") on a file nobody
// touched. Re-emitting reconciles the count — the verifier reads the last
// RunEnd per run_id, so the newest declaration wins — and makes the invariant
// self-healing for any future writer that appends after a RunEnd.
void GovernanceEngine::emitRunEnd(FILE* fp, const std::string& timestamp) const {
    const auto& te = rules().telemetry_output.tamper_evidence;
    if (!te.enabled) return;
    std::lock_guard<std::mutex> hlock(telemetry_hash_mutex_);
    // Nothing chained since the last RunEnd ⇒ its declaration still holds.
    if (run_end_emitted_ && chained_events_this_run_ == run_end_declared_) return;
    run_end_emitted_ = true;
    nlohmann::json re;
    re["run_id"] = run_id_;
    re["agent_id"] = agent_id_;
    re["event_type"] = "RunEnd";
    re["timestamp"] = timestamp;
    re["prev_hash"] = chainPrevLocked(fp);
    // Count includes RunStart, all chained events, and this RunEnd itself.
    re["chained_events"] = chained_events_this_run_ + 1;
    last_telemetry_hash_ = computeHash(naab::text::dumpEvidence(re), te);
    re["hash"] = last_telemetry_hash_;
    if (checkedWrite(fp, naab::text::dumpEvidence(re) + "\n", telemetry_write_failures_))
        agent_events_written_.fetch_add(1, std::memory_order_relaxed);
    // The forwarded stream settles a run the same way the file does (F53).
    fflush(fp);
    forwardTelemetry(naab::text::dumpEvidence(re));
    chained_events_this_run_++;
    run_end_declared_ = chained_events_this_run_;
}

int GovernanceEngine::verifyTelemetryChain(const std::string& filepath,
    const std::string& hmac_key) {
    // Bounded like every reader of this file (A163): a line it will not read
    // is reported and fails the verification, it is never skipped silently.
    TelemetryChainReport report;
    const int rc = analyzeTelemetryChain(filepath, hmac_key,
        evidence::kMaxTelemetryLineBytes, evidence::kMaxJsonDepth, true, report);
    // Nothing verified is not a verified file: an empty or chainless one exits
    // 2, as `naab-gov replay` does when the same file holds nothing to check
    // (X5, the owner's decision of 2026-12-22; it exited 0).
    if (rc == 0 && report.chained == 0) {
        fprintf(stderr, "Chain NOT VERIFIED: there is no chained event to check\n");
        return 2;
    }
    // An unkeyed chain is what `naab-lang init` writes, and it verifies; what it
    // does not show belongs beside the verdict (X10).
    if (rc == 0 && hmac_key.empty())
        fprintf(stdout,
            "Unkeyed chain: this shows the lines agree with each other, not who wrote them --\n"
            "anyone who can edit the file can recompute it. A key the program cannot read\n"
            "(telemetry.tamper_evidence.hmac_key_env) closes that.\n");
    return rc;
}

std::string GovernanceEngine::telemetryChainKeyFromEnvironment() {
    const char* env_key = std::getenv("NAAB_TELEMETRY_HMAC_KEY");
    return env_key ? std::string(env_key) : std::string();
}

int GovernanceEngine::analyzeTelemetryChain(const std::string& filepath,
    const std::string& hmac_key, size_t max_line_bytes, int max_depth,
    bool print, TelemetryChainReport& report) {
    report = TelemetryChainReport{};
    std::ifstream ifs(filepath, std::ios::binary);
    if (!ifs.is_open()) {
        if (print) fprintf(stderr, "Error: cannot open %s\n", filepath.c_str());
        return 1;
    }
    report.opened = true;

    // Per-run accounting: RunStart/RunEnd anchors + chained event counts.
    std::vector<int> last_event_nums;  // file position of each run's last chained event
    auto runFor = [&report, &last_event_nums](const std::string& rid) -> size_t {
        for (size_t i = 0; i < report.runs.size(); ++i) {
            if (report.runs[i].run_id == rid) return i;
        }
        TelemetryChainRun r;
        r.run_id = rid;
        report.runs.push_back(r);
        last_event_nums.push_back(0);
        return report.runs.size() - 1;
    };

    std::string line;
    int event_num = 0;
    int chained_events = 0;
    long long unchained_lines = 0;
    std::string expected_prev_hash;
    std::string file_genesis;  // prev_hash of the file's first chained event
    int breaks = 0;
    int legacy_restarts = 0;
    int warnings = 0;

    bool oversized = false;
    while (evidence::readBoundedLine(ifs, line, max_line_bytes, oversized)) {
        if (!oversized && line.empty()) continue;
        event_num++;
        if (oversized || (max_depth > 0 && !evidence::jsonNestingWithin(line, max_depth))) {
            // Not read. What the next event's prev_hash should be is unknown.
            if (print) fprintf(stderr, "NOT READ at event %d: the line is over the "
                "size or nesting bound\n", event_num);
            report.skipped++;
            breaks++;
            expected_prev_hash.clear();
            continue;
        }
        try {
            auto ev = nlohmann::json::parse(line);
            if (!ev.is_object() || !ev.contains("hash") || !ev.contains("prev_hash")) {
                unchained_lines++;
                continue;
            }
            std::string stored_hash = ev["hash"].get<std::string>();
            std::string prev_hash = ev["prev_hash"].get<std::string>();
            std::string rid = ev.contains("run_id") && ev["run_id"].is_string()
                ? ev["run_id"].get<std::string>() : std::string();
            chained_events++;
            size_t run_index = runFor(rid);
            if (file_genesis.empty()) file_genesis = prev_hash;
            if (!expected_prev_hash.empty() && prev_hash != expected_prev_hash) {
                // Pre-continuity writers restarted the chain at genesis every
                // run. The file's first prev_hash IS its genesis value, so a
                // mismatch that re-uses it is a legacy restart, not tampering.
                if (prev_hash == file_genesis) {
                    if (print) fprintf(stderr, "LEGACY RESTART at event %d: chain re-seeded "
                        "from genesis (pre-continuity writer)\n", event_num);
                    legacy_restarts++;
                    warnings++;
                    report.runs[run_index].legacy_restarts++;
                } else {
                    if (print) fprintf(stderr, "BREAK at event %d: prev_hash mismatch\n"
                        "  expected: %s\n  got:      %s\n", event_num,
                        expected_prev_hash.c_str(), prev_hash.c_str());
                    breaks++;
                    report.runs[run_index].link_breaks++;
                }
            }
            auto ev_copy = ev;
            ev_copy.erase("hash");
            std::string recomputed;
            if (!hmac_key.empty())
                recomputed = security::CryptoUtils::hmacSha256(ev_copy.dump(), hmac_key);
            else
                recomputed = security::CryptoUtils::sha256(ev_copy.dump());
            if (recomputed != stored_hash) {
                if (print) fprintf(stderr, "TAMPER at event %d: hash mismatch\n"
                    "  stored:     %s\n  recomputed: %s\n", event_num,
                    stored_hash.c_str(), recomputed.c_str());
                breaks++;
                report.runs[run_index].hash_mismatches++;
            }
            expected_prev_hash = stored_hash;

            // Run accounting
            TelemetryChainRun& info = report.runs[run_index];
            info.chained++;
            last_event_nums[run_index] = event_num;
            std::string etype = ev.contains("event_type") && ev["event_type"].is_string()
                ? ev["event_type"].get<std::string>() : std::string();
            if (etype == "RunStart") info.has_start = true;
            if (etype == "RunEnd") {
                info.has_end = true;
                if (ev.contains("chained_events") &&
                    ev["chained_events"].is_number()) {
                    info.declared = ev["chained_events"].get<long long>();
                }
            }
        } catch (const nlohmann::json::exception&) {
            // Not JSON, or a hash field that is not a string (which used to
            // leave this function as an uncaught exception: A163).
            if (print) fprintf(stderr, "CORRUPT at event %d: invalid JSON\n", event_num);
            breaks++;
            report.corrupt++;
        }
    }

    // Per-run completeness. Interior deletions/truncations are already hard
    // BREAKs via prev_hash linkage; RunEnd accounting adds (a) count
    // cross-checks and (b) an advisory for runs that never closed — the final
    // run's missing RunEnd is indistinguishable from a crash, so it warns
    // rather than breaks.
    int last_chained_event = 0;
    for (int n : last_event_nums) {
        if (n > last_chained_event) last_chained_event = n;
    }
    for (size_t i = 0; i < report.runs.size(); ++i) {
        TelemetryChainRun& info = report.runs[i];
        const char* rid_str = info.run_id.empty() ? "(no run_id)" : info.run_id.c_str();
        if (info.has_end && info.declared >= 0 && info.declared != info.chained) {
            if (print) fprintf(stderr, "BREAK in run %s: RunEnd declares %lld chained "
                "events but %lld observed\n", rid_str, info.declared, info.chained);
            breaks++;
            info.count_mismatch = true;
        } else if (info.has_start && !info.has_end) {
            bool is_final = (last_event_nums[i] == last_chained_event);
            if (print) fprintf(stderr, "WARNING: run %s has no RunEnd (%s)\n", rid_str,
                is_final ? "final run — possibly crashed or still running"
                         : "possibly crashed; chain continuity above is authoritative");
            warnings++;
        }
    }

    report.lines = event_num;
    report.chained = chained_events;
    report.unchained = unchained_lines;
    report.breaks = breaks;
    report.warnings = warnings;

    if (chained_events == 0) {
        if (print) fprintf(stdout, "No chained events found in %s (%d lines read)\n",
                filepath.c_str(), event_num);
        // A file of lines that could not be read is not a verified file (A163).
        if (breaks > 0 && print)
            fprintf(stderr, "Chain NOT VERIFIED: %d line(s) could not be read\n", breaks);
        return breaks == 0 ? 0 : 1;
    }
    if (print) fprintf(stdout, "Scanned %d lines: %d chained events across %zu run(s), "
            "%lld unchained line(s)\n",
            event_num, chained_events, report.runs.size(), unchained_lines);
    if (breaks == 0) {
        if (print) fprintf(stdout, "Chain verified: %d chained events, no breaks"
                " (%d warning(s), %d legacy restart(s))\n",
                chained_events, warnings, legacy_restarts);
        return 0;
    } else {
        if (print) fprintf(stderr, "Chain BROKEN: %d break(s) in %d chained events (%d total lines)\n",
                breaks, chained_events, event_num);
        return 1;
    }
}

void GovernanceEngine::emitAttestation(const std::string& action_type,
    const std::string& agent_config, int turn, double pressure) {
    if (!rules().audit.provenance.enabled ||
        !rules().audit.provenance.record_attestations) return;

    nlohmann::json att;
    att["action"] = action_type;
    att["agent_config"] = agent_config;
    att["turn"] = turn;
    att["pressure"] = pressure;
    att["run_id"] = run_id_;

    // Sign the attestation if signing is enabled and key is available
    if (rules().audit.provenance.sign_records &&
        !rules().audit.provenance.signing_key.empty()) {
        try {
            std::ifstream kf(rules().audit.provenance.signing_key);
            if (kf.is_open()) {
                std::string pem((std::istreambuf_iterator<char>(kf)),
                                 std::istreambuf_iterator<char>());
                att["signature"] = security::CryptoUtils::ed25519Sign(naab::text::dumpEvidence(att), pem);
                // Fingerprint the PUBLIC half. ed25519Fingerprint() reads with
                // PEM_read_bio_PUBKEY and deliberately refuses private keys, so
                // handing it the signing key silently produced "" — a valid
                // signature with no key to attribute it to.
                att["key_fingerprint"] = security::CryptoUtils::ed25519Fingerprint(
                    security::CryptoUtils::ed25519PublicFromPrivate(pem));
            }
        } catch (...) {}
    }

    logAuditEvent("execution_attestation", "agent." + action_type, naab::text::dumpEvidence(att), "", 0);
}

void GovernanceEngine::emitRefusalAttestation(
    const std::string& rule_name,
    EnforcementLevel level,
    const std::string& enforcement_path,
    const std::string& violation_message,
    uint64_t record_id) {

    // Always increment refusal counter (even without provenance — visible in dashboard/health)
    {
        std::lock_guard<std::mutex> lock(results_mutex_);
        pulse_.refusal_count++;
    }

    // Gate: telemetry write requires provenance attestations enabled
    if (!rules().telemetry_output.enabled ||
        rules().telemetry_output.output_file.empty() ||
        !rules().audit.provenance.enabled ||
        !rules().audit.provenance.record_attestations) return;

    // File open with flock (same RAII pattern as writeAgentTelemetry)
    auto fp_deleter = [](FILE* f) {
        unlockEvidenceFile(f);
        fclose(f);
    };
    std::unique_ptr<FILE, decltype(fp_deleter)> fp(
        fopen(rules().telemetry_output.output_file.c_str(), "a"), fp_deleter);
    if (!fp) return;
    if (!lockEvidenceFile(fp.get())) {
        fprintf(stderr, "[governance] warning: telemetry file lock failed\n");
    }

    // ISO timestamp
    auto now = std::chrono::system_clock::now();
    auto t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    char ts_buf[32];
    std::strftime(ts_buf, sizeof(ts_buf), "%Y-%m-%dT%H:%M:%S", &tm_buf);

    nlohmann::json ev;
    ev["run_id"] = run_id_;
    ev["agent_id"] = agent_id_;
    ev["event_type"] = "RefusalAttestation";
    ev["timestamp"] = std::string(ts_buf);
    ev["rule_name"] = rule_name;
    ev["level"] = levelToString(level);
    ev["enforcement_path"] = enforcement_path;
    ev["result"] = "refused";
    ev["binding_status"] = "non-binding";
    // A297: what the refusal stopped. Version 2 records the phase; version 1
    // (no attestation_version) set execution_prevented on every refusal,
    // after the action as well as before it. Old records are never rewritten.
    {
        const RefusalPhase phase = currentRefusalPhase();
        ev["attestation_version"] = 2;
        ev["phase"] = phase == RefusalPhase::Before ? "before"
                    : phase == RefusalPhase::After  ? "after" : "unknown";
        ev["execution_prevented"] = (phase == RefusalPhase::Before);
    }
    ev["file"] = error::ErrorSanitizer::sanitizeFilePaths(checkFile());
    ev["line"] = checkLine();
    // Cap violation message to prevent telemetry bloat
    ev["violation_message"] = violation_message.size() > 500
        ? violation_message.substr(0, 500) + "..."
        : violation_message;
    // Include rationale and decision trace from this refusal's own CheckResult
    // (A204). results_mutex_ was released after enforce() pushed it, so back()
    // can be another thread's result by now (async fns, agent.batch) -- the
    // shape A65 fixed in the escalation branch. Searched from the back; an
    // evicted record contributes nothing.
    {
        std::lock_guard<std::mutex> lock(results_mutex_);
        const CheckResult* mine = nullptr;
        for (auto it = check_results_.rbegin(); it != check_results_.rend(); ++it) {
            if (it->record_id == record_id) { mine = &*it; break; }
        }
        if (mine) {
            const auto& last = *mine;
            if (!last.rationale.empty()) ev["rationale"] = last.rationale;
            if (!last.decision_trace.empty()) {
                ev["decision_trace"] = nlohmann::json::array();
                for (const auto& dt : last.decision_trace)
                    ev["decision_trace"].push_back(dt);
            }
            if (last.escalated) ev["escalated"] = true;
            if (!last.cwe_ids.empty()) {
                ev["cwe"] = nlohmann::json::array();
                for (const auto& c : last.cwe_ids) ev["cwe"].push_back(c);
            }
        }
    }

    // Ed25519 signature (if signing enabled + key available)
    if (rules().audit.provenance.sign_records &&
        !rules().audit.provenance.signing_key.empty()) {
        try {
            std::ifstream kf(rules().audit.provenance.signing_key);
            if (kf.is_open()) {
                std::string pem((std::istreambuf_iterator<char>(kf)),
                                 std::istreambuf_iterator<char>());
                ev["signature"] = security::CryptoUtils::ed25519Sign(naab::text::dumpEvidence(ev), pem);
                // Public half — see emitAttestation() for why.
                ev["key_fingerprint"] = security::CryptoUtils::ed25519Fingerprint(
                    security::CryptoUtils::ed25519PublicFromPrivate(pem));
            }
        } catch (...) {}
    }

    // Tamper-evident hash chain (shared with writeTelemetry/writeAgentTelemetry)
    // Held until the line is written and flushed: the next writer seeds its
    // prev_hash from the file's tail, so a sealed line that is not in the
    // file yet gives two events the same predecessor (A164).
    std::unique_lock<std::mutex> hlock(telemetry_hash_mutex_, std::defer_lock);
    if (rules().telemetry_output.tamper_evidence.enabled) {
        hlock.lock();
        ev["prev_hash"] = chainPrevLocked(fp.get());
        last_telemetry_hash_ = computeHash(naab::text::dumpEvidence(ev),
            rules().telemetry_output.tamper_evidence);
        ev["hash"] = last_telemetry_hash_;
        chained_events_this_run_++;
    }

    std::string line = naab::text::dumpEvidence(ev) + "\n";
    if (checkedWrite(fp.get(), line, telemetry_write_failures_))
        agent_events_written_.fetch_add(1, std::memory_order_relaxed);

    fflush(fp.get());
    forwardTelemetry(naab::text::dumpEvidence(ev));
}

void GovernanceEngine::emitOutputAdmissibilityAttestation(
    const std::string& agent_config, int turn,
    double coherence_score, double threshold) {

    // Gate: telemetry write requires provenance attestations enabled
    if (!rules().telemetry_output.enabled ||
        rules().telemetry_output.output_file.empty() ||
        !rules().audit.provenance.enabled ||
        !rules().audit.provenance.record_attestations) return;

    // File open with flock (same RAII pattern as emitRefusalAttestation)
    auto fp_deleter = [](FILE* f) {
        unlockEvidenceFile(f);
        fclose(f);
    };
    std::unique_ptr<FILE, decltype(fp_deleter)> fp(
        fopen(rules().telemetry_output.output_file.c_str(), "a"), fp_deleter);
    if (!fp) return;
    if (!lockEvidenceFile(fp.get())) {
        fprintf(stderr, "[governance] warning: telemetry file lock failed\n");
    }

    // ISO timestamp
    auto now = std::chrono::system_clock::now();
    auto t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    char ts_buf[32];
    std::strftime(ts_buf, sizeof(ts_buf), "%Y-%m-%dT%H:%M:%S", &tm_buf);

    nlohmann::json ev;
    ev["run_id"] = run_id_;
    ev["agent_id"] = agent_id_;
    ev["event_type"] = "OutputAdmissibilityAttestation";
    ev["timestamp"] = std::string(ts_buf);
    ev["action"] = "attest";
    ev["agent_config"] = agent_config;
    ev["turn"] = turn;
    ev["coherence_score"] = coherence_score;
    ev["threshold"] = threshold;
    ev["admissible"] = false;
    ev["binding_status"] = "attested-inadmissible";

    // Ed25519 signature (if signing enabled + key available)
    if (rules().audit.provenance.sign_records &&
        !rules().audit.provenance.signing_key.empty()) {
        try {
            std::ifstream kf(rules().audit.provenance.signing_key);
            if (kf.is_open()) {
                std::string pem((std::istreambuf_iterator<char>(kf)),
                                 std::istreambuf_iterator<char>());
                ev["signature"] = security::CryptoUtils::ed25519Sign(naab::text::dumpEvidence(ev), pem);
                // Public half — see emitAttestation() for why.
                ev["key_fingerprint"] = security::CryptoUtils::ed25519Fingerprint(
                    security::CryptoUtils::ed25519PublicFromPrivate(pem));
            }
        } catch (...) {}
    }

    // Tamper-evident hash chain
    // Held until the line is written and flushed: the next writer seeds its
    // prev_hash from the file's tail, so a sealed line that is not in the
    // file yet gives two events the same predecessor (A164).
    std::unique_lock<std::mutex> hlock(telemetry_hash_mutex_, std::defer_lock);
    if (rules().telemetry_output.tamper_evidence.enabled) {
        hlock.lock();
        ev["prev_hash"] = chainPrevLocked(fp.get());
        last_telemetry_hash_ = computeHash(naab::text::dumpEvidence(ev),
            rules().telemetry_output.tamper_evidence);
        ev["hash"] = last_telemetry_hash_;
        chained_events_this_run_++;
    }

    std::string line = naab::text::dumpEvidence(ev) + "\n";
    if (checkedWrite(fp.get(), line, telemetry_write_failures_))
        agent_events_written_.fetch_add(1, std::memory_order_relaxed);

    fflush(fp.get());
    forwardTelemetry(naab::text::dumpEvidence(ev));
}

// --- Hooks ---

void GovernanceEngine::fireHook(const HookConfig& hook,
                                 const std::unordered_map<std::string, std::string>& vars) {
    if (hook.command.empty()) return;
    // A hook starts the operator's command, as a prerequisite check does, so
    // it runs only in a process that runs a program -- the gate A122(c) gave
    // prerequisites (the owner's delegated decision, A126, 2026-12-12). A
    // static review (naab-gov lint, `naab-lang run --lint-only`, which
    // naab-lsp runs on every lint) fired an on_violation hook on each finding
    // (observed): an editor session ran the operator's command. Said once.
    if (!prerequisitesAllowed()) {
        static std::atomic<bool> noted{false};
        if (!noted.exchange(true))
            naab::safePrint(stderr,
                       "[governance] Note: a governance hook was not run: hooks run when a "
                       "program runs (naab-lang run), and this command runs none.\n");
        return;
    }

    try {
        // Build args with variable substitution (no shell escaping — execv is shell-free)
        std::vector<std::string> expanded_args;
        expanded_args.push_back(hook.command);  // argv[0]
        for (const auto& arg : hook.args) {
            std::string expanded = arg;
            for (const auto& [key, val] : vars) {
                std::string placeholder = "${" + key + "}";
                size_t pos = expanded.find(placeholder);
                while (pos != std::string::npos) {
                    expanded.replace(pos, placeholder.size(), val);
                    pos = expanded.find(placeholder, pos + val.size());
                }
            }
            expanded_args.push_back(std::move(expanded));
        }

#ifndef _WIN32
        // POSIX: fork + execv with per-call wall-clock timeout (thread-safe)

        // Build argv BEFORE fork — push_back may malloc, deadlocking
        // if another thread holds the allocator lock at fork time.
        std::vector<const char*> argv;
        for (const auto& a : expanded_args) argv.push_back(a.c_str());
        argv.push_back(nullptr);

        // Resolve command path before fork — execvp does PATH search which
        // may malloc (not async-signal-safe). execve is async-signal-safe.
        // Both come from the LOAD-TIME environment (A53): a hook is the
        // operator's command, and the live environment is the program's to
        // write (env.set), so a bare name was found through a PATH the
        // program chose and the hook ran with variables the program set.
        // A name not found there keeps its name, and execve fails (exit 127).
        std::string resolved_cmd = hook.command;
        if (hook.command.find('/') == std::string::npos) {
            const std::string found = naab::findOnSnapshotPath(hook.command);
            if (!found.empty()) resolved_cmd = found;
        }
        // V-SC-006: NAAb's own key variables are left out unless the hook
        // asks for them (operatorEnvironment()).
        std::vector<std::string> env_strings = naab::operatorEnvironment(hook.inherit_governance_keys);
        std::vector<char*> envp;
        for (auto& e : env_strings) envp.push_back(const_cast<char*>(e.c_str()));
        envp.push_back(nullptr);

        pid_t pid = fork();
        if (pid < 0) return;

        if (pid == 0) {
            // === CHILD (only async-signal-safe calls below) ===

            // Own process group, so a timeout can kill everything the hook
            // started. Killing only this pid left `sh -c "sleep 60"`'s sleep
            // running after the hook "timed out" -- the timeout bounded the
            // shell, not the hook.
            setpgid(0, 0);
            naab::childgroups::restoreStartupSignals();   // A277

            // stdin, stdout and stderr all on the null device. stdin too: a
            // hook has no use for the run's input, and an inherited pipe let a
            // hook read what was piped to the program (A122(b)). If the null
            // device cannot be opened, stdin is closed rather than inherited.
            int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                dup2(devnull, STDIN_FILENO);
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);
                if (devnull > STDERR_FILENO) close(devnull);
            } else {
                close(STDIN_FILENO);
            }

            // Per-call timeout via alarm (child process — no thread conflicts)
            if (hook.timeout > 0) alarm(static_cast<unsigned>(hook.timeout));

            execve(resolved_cmd.c_str(), const_cast<char* const*>(argv.data()), envp.data());
            _exit(127);  // exec failed
        }

        setpgid(pid, pid);  // also from the parent: whichever runs first wins the race

        // Parent: poll waitpid with wall-clock timeout
        auto start = std::chrono::steady_clock::now();
        int timeout_ms = (hook.timeout > 0 ? hook.timeout : 5) * 1000;
        int status = 0;
        bool timed_out = false;

        while (true) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid) break;
            if (w == -1) {
                if (errno == EINTR) continue;
                // ECHILD or other fatal error — kill and reap to prevent orphan/zombie
                kill(-pid, SIGKILL);
                waitpid(pid, &status, 0);
                status = -1;
                break;
            }

            auto elapsed = std::chrono::steady_clock::now() - start;
            if (std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() > timeout_ms) {
                kill(-pid, SIGKILL);
                waitpid(pid, &status, 0);
                timed_out = true;
                break;
            }
            usleep(50000);  // 50ms poll
        }
        // The child's own alarm() fired: the leader is gone, its group may not be.
        if (!timed_out && status != -1 && WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM) {
            kill(-pid, SIGKILL);
        }

        // Diagnostic to stderr (generic — never include command or args)
        if (timed_out) {
            fprintf(stderr, "[governance] Hook killed (timeout)\n");
        } else if (WIFSIGNALED(status)) {
            // Child killed by signal (e.g. SIGALRM from per-call timeout)
            fprintf(stderr, "[governance] Hook killed (timeout)\n");
        } else if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
            fprintf(stderr, "[governance] Hook exited %d\n", WEXITSTATUS(status));
        }
#else
        // Windows: CreateProcessA with per-call timeout (no shell — no cmd.exe injection)
        auto quoteArg = [](const std::string& s) -> std::string {
            bool needs_quote = s.empty() ||
                               s.find(' ') != std::string::npos ||
                               s.find('"') != std::string::npos ||
                               s.find('\t') != std::string::npos;
            if (!needs_quote) return s;
            // Windows CommandLineToArgvW quoting: a run of N backslashes
            // followed by a quote needs 2N+1 backslashes; a trailing run of N
            // backslashes before the closing quote needs 2N. Escaping only the
            // quote (as the old code did) mangled args ending in '\' — the
            // trailing backslash would escape the closing quote and merge args.
            std::string result = "\"";
            size_t backslashes = 0;
            for (char c : s) {
                if (c == '\\') {
                    ++backslashes;
                } else if (c == '"') {
                    result.append(backslashes * 2 + 1, '\\');
                    result += '"';
                    backslashes = 0;
                } else {
                    result.append(backslashes, '\\');
                    result += c;
                    backslashes = 0;
                }
            }
            result.append(backslashes * 2, '\\');  // trailing run, doubled
            result += '"';
            return result;
        };

        std::string cmdline = quoteArg(hook.command);
        for (size_t i = 1; i < expanded_args.size(); ++i) {
            cmdline += ' ';
            cmdline += quoteArg(expanded_args[i]);
        }

        // V-SC-006: Build filtered environment block to scrub governance keys
        std::vector<char> env_block;
        LPVOID env_ptr = nullptr;
        {
            // From the LOAD-TIME environment, as on POSIX (A53), never the
            // live one the program writes with env.set. Hook scope: a hook is
            // the operator's command, so blocked_read (program-facing) is not
            // applied to it; the subprocess lists are, unless the hook keeps
            // NAAb's keys (inherit_governance_keys), when nothing is scrubbed.
            const naab::runtime::EnvScrubPolicy hook_policy =
                naab::runtime::currentEnvScrubPolicy(naab::runtime::EnvScrubScope::Hook);
            for (const auto& entry : naab::operatorEnvironment(hook.inherit_governance_keys)) {
                size_t eq = entry.find('=');
                if (!hook.inherit_governance_keys && eq != std::string::npos &&
                    naab::runtime::shouldScrubEnvVar(hook_policy, entry.substr(0, eq)))
                    continue;
                for (char c : entry) env_block.push_back(c);
                env_block.push_back('\0');
            }
            env_block.push_back('\0');  // double-null terminator
            env_ptr = env_block.data();
        }
        // A bare name is found on the snapshot's PATH, not the live one.
        std::string app_name = naab::findOnSnapshotPath(hook.command);

        SECURITY_ATTRIBUTES sa = {};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        // stdin, stdout and stderr on the null device, as on POSIX: stdin was
        // the run's own handle, so a hook could read what was piped to the
        // program (A122(b)). Without the null device the hook still starts,
        // with no standard handles at all -- never with the run's stdin (its
        // output is discarded either way).
        HANDLE hNul = ::CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    &sa, OPEN_EXISTING, 0, nullptr);

        STARTUPINFOA si = {};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = hNul;    // INVALID_HANDLE_VALUE when NUL did not open
        si.hStdOutput = hNul;
        si.hStdError = hNul;

        PROCESS_INFORMATION pi = {};
        std::vector<char> cmdline_buf(cmdline.begin(), cmdline.end());
        cmdline_buf.push_back('\0');

        // The hook runs in a job object so a timeout can end everything it
        // started, as the POSIX path does with a process group. TerminateProcess
        // alone ended only the hook itself: `cmd /c ping -n 60 ...` "timed out"
        // while ping ran on. It starts suspended so it cannot spawn anything
        // before it is in the job. No KILL_ON_JOB_CLOSE: like POSIX, only a
        // TIMEOUT kills the tree; a hook that exits normally keeps whatever it
        // deliberately left running. If the process cannot join the job (an
        // outer job forbidding nesting), the old single-process kill remains.
        HANDLE job = ::CreateJobObjectA(nullptr, nullptr);
        BOOL ok = ::CreateProcessA(app_name.empty() ? nullptr : app_name.c_str(), cmdline_buf.data(),
                                   nullptr, nullptr,
                                   hNul != INVALID_HANDLE_VALUE,
                                   CREATE_SUSPENDED, env_ptr, nullptr, &si, &pi);
        if (hNul != INVALID_HANDLE_VALUE) ::CloseHandle(hNul);

        if (ok) {
            const bool in_job = job && ::AssignProcessToJobObject(job, pi.hProcess);
            ::ResumeThread(pi.hThread);
            DWORD timeout_ms = static_cast<DWORD>(
                (hook.timeout > 0 ? hook.timeout : 5) * 1000);
            DWORD waitRc = ::WaitForSingleObject(pi.hProcess, timeout_ms);
            if (waitRc == WAIT_TIMEOUT) {
                if (in_job) ::TerminateJobObject(job, 1);
                else ::TerminateProcess(pi.hProcess, 1);
                ::WaitForSingleObject(pi.hProcess, 1000);
                fprintf(stderr, "[governance] Hook killed (timeout)\n");
            } else {
                DWORD exit_code = 0;
                if (::GetExitCodeProcess(pi.hProcess, &exit_code) && exit_code != 0) {
                    fprintf(stderr, "[governance] Hook exited %lu\n", exit_code);
                }
            }
            ::CloseHandle(pi.hThread);
            ::CloseHandle(pi.hProcess);
        }
        if (job) ::CloseHandle(job);
#endif
    } catch (...) {
        // Hook failures must NEVER mask governance enforcement
    }
}

// --- Report Helpers ---

static std::string xmlEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        switch (c) {
            case '&':  out += "&amp;";  break;
            case '<':  out += "&lt;";   break;
            case '>':  out += "&gt;";   break;
            case '"':  out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default:   out += c;
        }
    }
    return out;
}

static std::string csvEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '"') out += "\"\"";
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out;
}

static std::string htmlEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        switch (c) {
            case '&':  out += "&amp;";  break;
            case '<':  out += "&lt;";   break;
            case '>':  out += "&gt;";   break;
            case '"':  out += "&quot;"; break;
            default:   out += c;
        }
    }
    return out;
}

// --- Report Generation ---

std::string GovernanceEngine::generateJsonReport() const {
    // A copy taken under results_mutex_: async fns and agent.batch workers
    // record while this runs, and the vector may reallocate under a reader (A86).
    const std::vector<CheckResult> results_snapshot = getCheckResults();
    nlohmann::json report;
    report["version"] = "4.0";
    report["mode"] = rules().mode == GovernanceMode::ENFORCE ? "enforce" : (rules().mode == GovernanceMode::AUDIT ? "audit" : "off");

    int total = 0, passed = 0, failed_hard = 0, failed_soft = 0, advisories = 0;
    for (const auto& r : results_snapshot) {
        total++;
        if (r.passed) { passed++; }
        else if (r.level == EnforcementLevel::HARD) { failed_hard++; }
        else if (r.level == EnforcementLevel::SOFT) { failed_soft++; }
        else { advisories++; }
    }
    report["summary"]["total"] = total;
    report["summary"]["passed"] = passed;
    report["summary"]["failed_hard"] = failed_hard;
    report["summary"]["failed_soft"] = failed_soft;
    report["summary"]["advisories"] = advisories;
    // A172: the same results counted by what happened to the action (the
    // level counts above say how serious a failed check was, not whether the
    // action ran: an overridden soft refusal or an audit-only one ran).
    {
        nlohmann::json by = nlohmann::json::object();
        for (const auto& r : results_snapshot) {
            std::string d = dispositionOf(r);
            by[d] = by.value(d, 0) + 1;
        }
        report["summary"]["dispositions"] = by;
    }

    if (rules().scoring.enabled) {
        report["summary"]["cumulative_risk_score"] = cumulative_score_;
        report["summary"]["risk_zone"] = cumulative_score_ >= rules().scoring.red_threshold ? "red" :
                                         cumulative_score_ >= rules().scoring.yellow_threshold ? "yellow" : "green";
        nlohmann::json breakdown = nlohmann::json::object();
        for (const auto& [rule, score] : score_contributions_) {
            breakdown[rule] = score;
        }
        report["summary"]["score_breakdown"] = breakdown;
    }

    report["results"] = nlohmann::json::array();
    for (const auto& r : results_snapshot) {
        nlohmann::json entry;
        entry["rule"] = r.rule_name;
        entry["level"] = levelToString(r.level);
        entry["passed"] = r.passed;
        entry["disposition"] = dispositionOf(r);   // A172
        if (!r.message.empty()) entry["message"] = r.message;
        entry["category"] = r.category;
        entry["severity"] = r.severity;
        entry["file"] = r.file;
        entry["line"] = r.line;
        if (!r.cwe_ids.empty()) {
            entry["cwe"] = nlohmann::json::array();
            for (const auto& c : r.cwe_ids) entry["cwe"].push_back(c);
        }
        if (!r.owasp_ids.empty()) {
            entry["owasp"] = nlohmann::json::array();
            for (const auto& o : r.owasp_ids) entry["owasp"].push_back(o);
        }
        if (!r.rationale.empty()) entry["rationale"] = r.rationale;
        if (!r.decision_trace.empty()) {
            entry["decision_trace"] = nlohmann::json::array();
            for (const auto& step : r.decision_trace) entry["decision_trace"].push_back(step);
        }
        if (!r.explanation.empty()) entry["explanation"] = r.explanation;
        report["results"].push_back(entry);
    }
    return naab::text::dumpEvidence(report, 2);
}

std::string GovernanceEngine::generateSarifReport() const {
    // A copy taken under results_mutex_: async fns and agent.batch workers
    // record while this runs, and the vector may reallocate under a reader (A86).
    const std::vector<CheckResult> results_snapshot = getCheckResults();
    nlohmann::json sarif;
    sarif["version"] = "2.1.0";
    sarif["$schema"] = "https://raw.githubusercontent.com/oasis-tcs/sarif-spec/master/Schemata/sarif-schema-2.1.0.json";

    nlohmann::json run;

    // Tool metadata
    run["tool"]["driver"]["name"] = "NAAb Governance Engine";
    run["tool"]["driver"]["version"] = "4.0";
    run["tool"]["driver"]["semanticVersion"] = "4.0.0";
    run["tool"]["driver"]["informationUri"] = "https://github.com/nickvdyck/naab-lang";
    run["tool"]["driver"]["organization"] = "NAAb";

    // Build unique rules array from all check results
    std::map<std::string, size_t> rule_index_map;
    auto& rules_arr = run["tool"]["driver"]["rules"] = nlohmann::json::array();

    for (const auto& r : results_snapshot) {
        if (rule_index_map.count(r.rule_name)) continue;
        size_t idx = rules_arr.size();
        rule_index_map[r.rule_name] = idx;

        nlohmann::json rule;
        rule["id"] = r.rule_name;
        rule["name"] = r.rule_name;

        // Human-readable description from rule name
        std::string short_desc = r.rule_name;
        for (auto& ch : short_desc) {
            if (ch == '_') ch = ' ';
            else if (ch == '.') ch = ' ';
        }
        rule["shortDescription"]["text"] = short_desc;

        // Default configuration level
        if (r.level == EnforcementLevel::ADVISORY)
            rule["defaultConfiguration"]["level"] = "warning";
        else
            rule["defaultConfiguration"]["level"] = "error";

        if (!r.category.empty()) {
            rule["properties"]["category"] = r.category;
        }

        // Feature 3: CWE/OWASP tags in SARIF
        auto [cwes, owasps] = lookupCweOwasp(r.rule_name);
        if (!cwes.empty()) {
            rule["properties"]["cwe"] = nlohmann::json::array();
            for (const auto& cwe : cwes) rule["properties"]["cwe"].push_back(cwe);
            std::string cwe_num = cwes[0].substr(4); // "CWE-89" -> "89"
            rule["helpUri"] = "https://cwe.mitre.org/data/definitions/" + cwe_num + ".html";
        }
        if (!owasps.empty()) {
            rule["properties"]["owasp"] = nlohmann::json::array();
            for (const auto& o : owasps) rule["properties"]["owasp"].push_back(o);
        }

        rules_arr.push_back(rule);
    }

    // Results (failures only)
    auto& results_arr = run["results"] = nlohmann::json::array();

    for (const auto& r : results_snapshot) {
        if (r.passed) continue;

        nlohmann::json result;
        result["ruleId"] = r.rule_name;
        result["kind"] = "fail";  // SARIF §3.27.9 — required by GitHub code scanning

        auto it = rule_index_map.find(r.rule_name);
        if (it != rule_index_map.end()) {
            result["ruleIndex"] = static_cast<int>(it->second);
        }

        // SARIF level mapping
        if (r.level == EnforcementLevel::ADVISORY)
            result["level"] = "warning";
        else
            result["level"] = "error";

        // Full message — prefer explanation (human-friendly) when available
        if (!r.explanation.empty()) {
            result["message"]["text"] = r.explanation;
        } else {
            result["message"]["text"] = r.message.empty() ? r.rule_name : r.message;
        }

        // Physical location with file and line.
        //
        // GitHub code scanning treats results[].locations[] as required — a
        // result with no location cannot be placed on the code. Config-level
        // findings (contradictions, capability and restriction rules) carry
        // neither a file nor a line, so they used to emit no `locations` key
        // at all and the whole document went up locationless.
        //
        // Fall back to govern.json, which is the artifact such a finding is
        // actually about: a contradiction between two governance keys belongs
        // on the config that declares them, not on an arbitrary source file.
        {
            nlohmann::json location;
            nlohmann::json physical;

            if (!r.file.empty()) {
                std::string uri = r.file;
                if (uri.size() >= 2 && uri[0] == '.' && uri[1] == '/') uri = uri.substr(2);
                physical["artifactLocation"]["uri"] = uri;
                physical["artifactLocation"]["uriBaseId"] = "%SRCROOT%";
            } else {
                physical["artifactLocation"]["uri"] = "govern.json";
                physical["artifactLocation"]["uriBaseId"] = "%SRCROOT%";
            }

            if (r.line > 0) {
                physical["region"]["startLine"] = r.line;
                physical["region"]["startColumn"] = 1;
            }

            location["physicalLocation"] = physical;
            result["locations"] = nlohmann::json::array({location});
        }

        // Stable fingerprint for cross-scan deduplication (GitHub code scanning)
        {
            std::string fp_input = r.rule_name + "|" + r.file + "|"
                + std::to_string(r.line);
            result["fingerprints"]["primaryLocationLineHash"]
                = security::CryptoUtils::sha256(fp_input);
        }

        // Properties
        nlohmann::json props;
        if (!r.category.empty()) props["category"] = r.category;
        if (!r.severity.empty()) props["severity"] = r.severity;
        props["enforcement"] = levelToString(r.level);
        props["disposition"] = dispositionOf(r);   // A172
        if (!r.rationale.empty()) props["rationale"] = r.rationale;
        if (!r.decision_trace.empty()) {
            props["decisionTrace"] = nlohmann::json::array();
            for (const auto& step : r.decision_trace) props["decisionTrace"].push_back(step);
        }
        result["properties"] = props;

        // SARIF codeFlows for taint lineage visualization
        if (r.rule_name.find("taint_tracking") != std::string::npos) {
            for (const auto& trace : r.decision_trace) {
                if (trace.find("taint origin:") != std::string::npos) {
                    nlohmann::json codeFlow, threadFlow;
                    nlohmann::json source_loc, sink_loc;

                    // Extract source description (always present after "taint origin: ")
                    std::string source_desc = trace.substr(14);
                    auto at_pos = trace.find(" at ");
                    if (at_pos != std::string::npos) {
                        source_desc = trace.substr(14, at_pos - 14);
                        std::string loc_str = trace.substr(at_pos + 4);
                        auto colon = loc_str.rfind(':');
                        if (colon != std::string::npos) {
                            source_loc["location"]["physicalLocation"]["artifactLocation"]["uri"]
                                = loc_str.substr(0, colon);
                            try {
                                source_loc["location"]["physicalLocation"]["region"]["startLine"]
                                    = std::stoi(loc_str.substr(colon + 1));
                            } catch (...) {}
                        }
                    }
                    // Always set message — SARIF schema requires location.message
                    source_loc["location"]["message"]["text"] = "Taint source: " + source_desc;

                    if (!r.file.empty()) {
                        sink_loc["location"]["physicalLocation"]["artifactLocation"]["uri"] = r.file;
                        sink_loc["location"]["physicalLocation"]["region"]["startLine"] = r.line;
                    }
                    sink_loc["location"]["message"]["text"] = "Taint sink";

                    threadFlow["locations"] = nlohmann::json::array({source_loc, sink_loc});
                    codeFlow["threadFlows"] = nlohmann::json::array({threadFlow});
                    result["codeFlows"] = nlohmann::json::array({codeFlow});
                    break;
                }
            }
        }

        results_arr.push_back(result);
    }

    // Invocations (required by GitHub code scanning)
    bool any_hard_failures = false;
    for (const auto& r : results_snapshot) {
        if (!r.passed && r.level != EnforcementLevel::ADVISORY) {
            any_hard_failures = true;
            break;
        }
    }
    run["invocations"] = nlohmann::json::array({
        {{"executionSuccessful", !any_hard_failures}}
    });

    sarif["runs"] = nlohmann::json::array({run});
    return naab::text::dumpEvidence(sarif, 2);
}

std::string GovernanceEngine::generateJunitReport() const {
    // A copy taken under results_mutex_: async fns and agent.batch workers
    // record while this runs, and the vector may reallocate under a reader (A86).
    const std::vector<CheckResult> results_snapshot = getCheckResults();
    std::ostringstream oss;
    int total = static_cast<int>(results_snapshot.size());
    int failures = 0, warnings = 0;
    for (const auto& r : results_snapshot) {
        if (!r.passed) {
            if (r.level == EnforcementLevel::ADVISORY) warnings++;
            else failures++;
        }
    }

    // Get current timestamp
    auto now = std::time(nullptr);
    char ts_buf[64];
    struct tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &now);
#else
    localtime_r(&now, &tm_buf);
#endif
    std::strftime(ts_buf, sizeof(ts_buf), "%Y-%m-%dT%H:%M:%S", &tm_buf);

    oss << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    oss << "<testsuite name=\"NAAb Governance\" tests=\"" << total
        << "\" failures=\"" << failures
        << "\" errors=\"0\" skipped=\"0\""
        << " warnings=\"" << warnings << "\""
        << " timestamp=\"" << ts_buf << "\""
        << " time=\"0\">\n";

    for (const auto& r : results_snapshot) {
        std::string classname = r.category.empty()
            ? "governance" : "governance." + r.category;

        oss << "  <testcase name=\"" << xmlEscape(r.rule_name)
            << "\" classname=\"" << xmlEscape(classname) << "\" time=\"0\"";

        // Add file/line as attributes (widely supported by CI tools)
        if (!r.file.empty()) oss << " file=\"" << xmlEscape(r.file) << "\"";
        if (r.line > 0) oss << " line=\"" << r.line << "\"";

        if (r.passed) {
            oss << "/>\n";
        } else {
            oss << ">\n";
            std::string first_line = r.message.empty() ? r.rule_name
                : r.message.substr(0, r.message.find('\n'));
            oss << "    <failure message=\"" << xmlEscape(first_line)
                << "\" type=\"" << xmlEscape(levelToString(r.level)) << "\"";
            if (!r.rationale.empty()) oss << " rationale=\"" << xmlEscape(r.rationale) << "\"";
            oss << ">"
                << xmlEscape(r.message.empty() ? r.rule_name : r.message);
            if (!r.explanation.empty()) {
                oss << "\n--- Explanation ---\n" << xmlEscape(r.explanation) << "\n";
            }
            if (!r.decision_trace.empty()) {
                oss << "\n--- Decision Trace ---\n";
                for (const auto& step : r.decision_trace) oss << xmlEscape(step) << "\n";
            }
            oss << "</failure>\n";
            oss << "  </testcase>\n";
        }
    }

    oss << "</testsuite>\n";
    return oss.str();
}

std::string GovernanceEngine::generateCsvReport() const {
    // A copy taken under results_mutex_: async fns and agent.batch workers
    // record while this runs, and the vector may reallocate under a reader (A86).
    const std::vector<CheckResult> results_snapshot = getCheckResults();
    std::ostringstream oss;
    oss << "rule,level,passed,message,category,severity,file,line,cwe,owasp,rationale\n";
    for (const auto& r : results_snapshot) {
        // Build semicolon-joined CWE and OWASP strings
        std::string cwe_str, owasp_str;
        for (size_t i = 0; i < r.cwe_ids.size(); i++) {
            if (i > 0) cwe_str += ";";
            cwe_str += r.cwe_ids[i];
        }
        for (size_t i = 0; i < r.owasp_ids.size(); i++) {
            if (i > 0) owasp_str += ";";
            owasp_str += r.owasp_ids[i];
        }
        oss << "\"" << csvEscape(r.rule_name) << "\","
            << levelToString(r.level) << ","
            << (r.passed ? "true" : "false") << ","
            << "\"" << csvEscape(r.message) << "\","
            << "\"" << csvEscape(r.category) << "\","
            << "\"" << csvEscape(r.severity) << "\","
            << "\"" << csvEscape(r.file) << "\","
            << r.line << ","
            << "\"" << csvEscape(cwe_str) << "\","
            << "\"" << csvEscape(owasp_str) << "\","
            << "\"" << csvEscape(r.rationale) << "\"\n";
    }
    return oss.str();
}

std::string GovernanceEngine::generateHtmlReport() const {
    // A copy taken under results_mutex_: async fns and agent.batch workers
    // record while this runs, and the vector may reallocate under a reader (A86).
    const std::vector<CheckResult> results_snapshot = getCheckResults();
    std::ostringstream oss;
    int total = 0, passed = 0, failed = 0, warnings = 0;
    for (const auto& r : results_snapshot) {
        total++;
        if (r.passed) passed++;
        else if (r.level == EnforcementLevel::ADVISORY) warnings++;
        else failed++;
    }

    oss << "<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\">\n";
    oss << "<title>NAAb Governance Report</title>\n";
    oss << "<style>\n"
        << "body { font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', sans-serif; margin: 2em; }\n"
        << "table { border-collapse: collapse; width: 100%; }\n"
        << "th, td { border: 1px solid #ddd; padding: 8px; text-align: left; }\n"
        << "th { background: #f5f5f5; }\n"
        << "tr:nth-child(even) { background: #fafafa; }\n"
        << ".pass { color: #2e7d32; } .fail-hard { color: #c62828; }\n"
        << ".fail-soft { color: #e65100; } .warning { color: #f9a825; }\n"
        << ".summary { display: flex; gap: 2em; margin: 1em 0; }\n"
        << ".stat { padding: 1em; border-radius: 8px; background: #f5f5f5; }\n"
        << ".msg { max-width: 500px; overflow: hidden; text-overflow: ellipsis; white-space: nowrap; }\n"
        << ".msg:hover { white-space: normal; }\n"
        << "</style></head><body>\n";

    oss << "<h1>NAAb Governance Report</h1>\n";
    oss << "<div class=\"summary\">\n"
        << "  <div class=\"stat\"><strong>" << total << "</strong> checks</div>\n"
        << "  <div class=\"stat pass\"><strong>" << passed << "</strong> passed</div>\n"
        << "  <div class=\"stat fail-hard\"><strong>" << failed << "</strong> failed</div>\n"
        << "  <div class=\"stat warning\"><strong>" << warnings << "</strong> warnings</div>\n"
        << "</div>\n";

    if (failed > 0 || warnings > 0) {
        oss << "<h2>Issues</h2>\n<table>\n";
        oss << "<tr><th>Rule</th><th>Level</th><th>Category</th><th>File</th><th>Line</th><th>Message</th><th>Rationale</th><th>Trace</th></tr>\n";
        for (const auto& r : results_snapshot) {
            if (r.passed) continue;
            std::string css_class = (r.level == EnforcementLevel::HARD) ? "fail-hard" :
                                    (r.level == EnforcementLevel::SOFT) ? "fail-soft" : "warning";
            std::string first_line = r.message.empty() ? r.rule_name
                : r.message.substr(0, r.message.find('\n'));
            oss << "<tr class=\"" << css_class << "\">"
                << "<td>" << htmlEscape(r.rule_name) << "</td>"
                << "<td>" << htmlEscape(levelToString(r.level)) << "</td>"
                << "<td>" << htmlEscape(r.category) << "</td>"
                << "<td>" << htmlEscape(r.file) << "</td>"
                << "<td>" << r.line << "</td>"
                << "<td class=\"msg\" title=\"" << htmlEscape(r.message) << "\">"
                << htmlEscape(first_line) << "</td>"
                << "<td>" << htmlEscape(r.rationale) << "</td>"
                << "<td>";
            if (!r.decision_trace.empty()) {
                oss << "<details><summary>" << r.decision_trace.size() << " steps</summary><ol>";
                for (const auto& step : r.decision_trace) oss << "<li>" << htmlEscape(step) << "</li>";
                oss << "</ol></details>";
            }
            oss << "</td></tr>\n";
        }
        oss << "</table>\n";
    }

    oss << "<h2>All Checks (" << total << ")</h2>\n<table>\n";
    oss << "<tr><th>Rule</th><th>Level</th><th>Status</th><th>Category</th></tr>\n";
    for (const auto& r : results_snapshot) {
        std::string status_class = r.passed ? "pass" :
            (r.level == EnforcementLevel::ADVISORY ? "warning" : "fail-hard");
        oss << "<tr><td>" << htmlEscape(r.rule_name) << "</td>"
            << "<td>" << htmlEscape(levelToString(r.level)) << "</td>"
            << "<td class=\"" << status_class << "\">" << (r.passed ? "PASS" : "FAIL") << "</td>"
            << "<td>" << htmlEscape(r.category) << "</td></tr>\n";
    }
    oss << "</table>\n</body></html>\n";
    return oss.str();
}

void GovernanceEngine::writeReports() const {
    auto writeFile = [](const std::string& path, const std::string& content) {
        if (path.empty()) return;
        std::ofstream ofs(path);
        if (ofs.is_open()) ofs << content;
    };
    writeFile(rules().output.file_output.report_json, generateJsonReport());
    writeFile(rules().output.file_output.report_sarif, generateSarifReport());
    writeFile(rules().output.file_output.report_junit, generateJunitReport());
    writeFile(rules().output.file_output.report_csv, generateCsvReport());
    writeFile(rules().output.file_output.report_html, generateHtmlReport());
    writeTelemetry();
    // Recorded output baselines. They used to be saved only by the engine's
    // destructor, which a CLI run never reaches: it leaves through _exit()
    // after writing its reports (A56).
    saveBaselines();
}

// --- Telemetry JSONL Output ---
void GovernanceEngine::writeTelemetry() const {
    // A copy taken under results_mutex_: async fns and agent.batch workers
    // record while this runs, and the vector may reallocate under a reader (A86).
    const std::vector<CheckResult> results_snapshot = getCheckResults();
    if (!rules().telemetry_output.enabled || rules().telemetry_output.output_file.empty()) {
        // Bundle 22 PR 3: with no telemetry the history still goes to its
        // private log (memory without telemetry, the owner's decision of
        // 2026-12-10). Every exit path writes reports, so every exit reaches it.
        if (!history_private_log_.empty() && history_active_.load() && history_writes_.load()) {
            try { writePrivateHistory(isoTimestampNow(), results_snapshot); } catch (...) {}
        }
        return;
    }

    // Use C FILE* + flock for atomic multi-process writes.
    // RAII wrapper ensures fclose+unlock even if json serialization throws.
    auto fp_deleter = [](FILE* f) {
        unlockEvidenceFile(f);
        fclose(f);
    };
    std::unique_ptr<FILE, decltype(fp_deleter)> fp(
        fopen(rules().telemetry_output.output_file.c_str(), "a"), fp_deleter);
    if (!fp) {
        fprintf(stderr, "[governance] Warning: Could not open telemetry file: %s\n",
                rules().telemetry_output.output_file.c_str());
        return;
    }
    if (!lockEvidenceFile(fp.get())) {
        fprintf(stderr, "[governance] warning: telemetry file lock failed\n");
    }

    // ISO timestamp
    auto now = std::chrono::system_clock::now();
    auto t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    char ts_buf[32];
    std::strftime(ts_buf, sizeof(ts_buf), "%Y-%m-%dT%H:%M:%S", &tm_buf);
    std::string timestamp(ts_buf);

    // Fix 4B: opt-in deduplication of governance check entries. The key set is
    // a member, not a local, so dedup still holds across the multiple
    // writeTelemetry() calls a single run makes.
    size_t dedup_count = 0;
    // Runtime results exempted from dedup because they carry no source site.
    // Reported in the summary so the exemption is visible rather than implied
    // by a count that no longer matches.
    size_t runtime_exempt_count = 0;
    size_t events_written = 0;

    // Resume where the previous dump stopped. Iterating from the start
    // re-emits every earlier result — a clean execute() followed by
    // main.cpp's quality-gate exit duplicated the whole set (45-48 records on
    // a live run), inflating every count derived from this file. A107: resume
    // by record number, not by position -- the cap (V-GOV-024) erases from the
    // front, so a position skipped results appended between two dumps. The
    // snapshot is in record-number order (numbers are given under
    // results_mutex_ as results are appended, and the cap keeps the order).
    const auto first_new = std::upper_bound(
        results_snapshot.begin(), results_snapshot.end(), telemetry_last_record_dumped_,
        [](uint64_t id, const CheckResult& r) { return id < r.record_id; });
    // A result numbered after the last one dumped that is not in the snapshot
    // left memory before it was written: the cap evicted it (or a reset
    // cleared it). Counted, and reported below, so a gap is not silent.
    uint64_t not_written = 0;
    uint64_t expect_id = telemetry_last_record_dumped_ + 1;
    for (auto it = first_new; it != results_snapshot.end(); ++it) {
        if (it->record_id > expect_id) not_written += it->record_id - expect_id;
        expect_id = it->record_id + 1;
    }
    const uint64_t last_id_in_snapshot =
        results_snapshot.empty() ? telemetry_last_record_dumped_
                                 : std::max(telemetry_last_record_dumped_,
                                            results_snapshot.back().record_id);
    for (auto rit = first_new; rit != results_snapshot.end(); ++rit) {
        const auto& r = *rit;
        // Fix 4B: skip duplicate (rule_name, file, line) entries.
        //
        // Only entries that HAVE a source site. enforce() fills file/line from
        // checkFile()/checkLine(), which the static scanners
        // set; runtime checks (BSD, CDD, admission, output admissibility)
        // leave them empty -- measured: file="" line=0 on every runtime row.
        // For those the key degenerates to the rule name alone and the whole
        // run collapses to its first occurrence, so a pattern that fired three
        // times and one that fired once are indistinguishable in the record.
        // Measured before this change, dedup on, one run: a BSD pattern firing
        // 3 times produced 1 RuleViolation; 13 checks became 3 rows.
        //
        // Deduping a source site is the feature; deduping an event stream is
        // not, and the two were the same code path only because a runtime
        // result and an unlocated static result look alike. Runtime results
        // are always distinct events and are never collapsed.
        if (rules().telemetry_output.deduplicate_checks) {
            // Agent-path checks are stamped "<agent:NAME>" (ScopedCheckContext)
            // and are runtime events like the unlocated ones above: never
            // collapsed.
            // A171: a result located by the running program (the VM's current
            // instruction) is a runtime event too, whatever its line -- two
            // refusals on one line of a loop are two events.
            const bool has_source_site = !(r.file.empty() && r.line == 0) &&
                                         r.file.rfind("<agent:", 0) != 0 &&
                                         !r.live_location;
            if (has_source_site) {
                // The result is part of the key: a violation must never be
                // collapsed into an earlier PASS at the same site. Without it,
                // a site that passed first and blocked later was reported as
                // having only passed -- the run-ending block vanished from
                // telemetry while the process exited 3.
                std::string key = r.rule_name + "|" + r.file + "|" + std::to_string(r.line) +
                                  (r.passed ? "|pass" : "|fail");
                if (!telemetry_dedup_seen_.insert(key).second) { dedup_count++; continue; }
            } else {
                runtime_exempt_count++;
            }
        }

        nlohmann::json ev;
        ev["run_id"] = run_id_;
        ev["agent_id"] = agent_id_;
        ev["event_type"] = r.passed ? "GovernanceCheck" : "RuleViolation";
        ev["rule_name"] = r.rule_name;
        ev["result"] = r.passed ? "pass" : "block";
        // A172: what happened to the action. "result" stays as it was (pass /
        // block, for a failed check whatever happened next) for existing readers.
        ev["disposition"] = dispositionOf(r);
        ev["message"] = r.message.empty()
            ? (r.passed ? "Check passed: " + r.rule_name : "Check failed: " + r.rule_name)
            : r.message;
        ev["timestamp"] = timestamp;
        ev["file"] = error::ErrorSanitizer::sanitizeFilePaths(r.file);
        ev["line"] = r.line;
        ev["category"] = r.category;
        ev["severity"] = r.severity;
        ev["level"] = levelToString(r.level);
        // Scoring enrichment: include weight and escalation data for advisory violations
        if (rules().scoring.enabled && !r.passed && r.level == EnforcementLevel::ADVISORY) {
            auto sit = score_contributions_.find(r.rule_name);
            if (sit != score_contributions_.end()) {
                ev["score_contribution"] = sit->second;
            }
            ev["escalated"] = r.escalated;
        }
        if (!r.cwe_ids.empty()) {
            ev["cwe"] = nlohmann::json::array();
            for (const auto& c : r.cwe_ids) ev["cwe"].push_back(c);
        }
        if (!r.owasp_ids.empty()) {
            ev["owasp"] = nlohmann::json::array();
            for (const auto& o : r.owasp_ids) ev["owasp"].push_back(o);
        }
        // Bundle 20: the function-body subject the check judged. Its file is
        // relative to the project with '/' separators, so path sanitising
        // leaves it alone; a secret or PII rule's row names it only.
        if (!r.subject_file.empty()) {
            ev["subject_function"] = r.subject_function;
            ev["subject_file"] = r.subject_file;
            if (!r.subject_fp.empty()) {
                ev["subject_sha256"] = r.subject_sha256;
                ev["subject_fp"] = r.subject_fp;
                ev["subject_fpv"] = naab::history::kFingerprintVersion;
                ev["subject_tokens"] = r.subject_tokens;
            }
            // PR 3: this check ran on an imported module's function because an
            // earlier run refused the same code under this rule.
            if (!r.history_ref_run.empty())
                ev["history_ref"] = {{"run", r.history_ref_run}, {"row_hash", r.history_ref_hash}};
        }
        // Tamper-evident hash chain for telemetry entries
        // Held until the line is written and flushed: the next writer seeds its
        // prev_hash from the file's tail, so a sealed line that is not in the
        // file yet gives two events the same predecessor (A164).
        std::unique_lock<std::mutex> hlock(telemetry_hash_mutex_, std::defer_lock);
        if (rules().telemetry_output.tamper_evidence.enabled) {
            hlock.lock();
            ev["prev_hash"] = chainPrevLocked(fp.get());
            last_telemetry_hash_ = computeHash(naab::text::dumpEvidence(ev),
                rules().telemetry_output.tamper_evidence);
            ev["hash"] = last_telemetry_hash_;
            chained_events_this_run_++;
        }

        std::string line = naab::text::dumpEvidence(ev) + "\n";
        if (checkedWrite(fp.get(), line, telemetry_write_failures_))
            events_written++;

        fflush(fp.get());
        forwardTelemetry(naab::text::dumpEvidence(ev));
        // Bundle 20: the chained row a remembered refusal points back to.
        if (!r.passed && !r.subject_fp.empty() && ev.contains("hash") &&
            naab::history::rememberedRule(r.rule_name)) {
            std::lock_guard<std::mutex> lk(history_mutex_);
            history_row_hashes_[r.rule_name + '\x1f' + r.subject_file + '\x1f' + r.subject_function] =
                ev["hash"].get<std::string>();
        }
    }

    // Fix 4B: emit summary event recording dedup stats. A107: also when
    // results left memory before they could be written, with their count.
    if ((rules().telemetry_output.deduplicate_checks &&
         (dedup_count > 0 || runtime_exempt_count > 0)) || not_written > 0) {
        nlohmann::json summary;
        summary["run_id"] = run_id_;
        summary["event_type"] = "GovernanceCheckSummary";
        summary["timestamp"] = timestamp;
        summary["total_checks"] = results_snapshot.size();
        summary["unique_sites"] = telemetry_dedup_seen_.size();
        summary["deduplicated"] = dedup_count;
        // Runtime results (no source site) are never collapsed -- see the
        // dedup guard above. Reported so "deduplicated" cannot be read as
        // "everything repeated was collapsed".
        summary["runtime_exempt"] = runtime_exempt_count;
        // A107: results recorded but gone from memory (the check-result cap,
        // MAX_CHECK_RESULTS) before this dump, so absent from this file.
        summary["results_not_written"] = not_written;
        // Held until the line is written and flushed: the next writer seeds its
        // prev_hash from the file's tail, so a sealed line that is not in the
        // file yet gives two events the same predecessor (A164).
        std::unique_lock<std::mutex> hlock(telemetry_hash_mutex_, std::defer_lock);
        if (rules().telemetry_output.tamper_evidence.enabled) {
            hlock.lock();
            summary["prev_hash"] = chainPrevLocked(fp.get());
            last_telemetry_hash_ = computeHash(naab::text::dumpEvidence(summary),
                rules().telemetry_output.tamper_evidence);
            summary["hash"] = last_telemetry_hash_;
            chained_events_this_run_++;
        }
        std::string sline = naab::text::dumpEvidence(summary) + "\n";
        if (checkedWrite(fp.get(), sline, telemetry_write_failures_))
            events_written++;
        fflush(fp.get());
        forwardTelemetry(naab::text::dumpEvidence(summary));
    }

    // Everything above this point has now been committed to the file.
    telemetry_last_record_dumped_ = last_id_in_snapshot;

    // Fix 5B: emit end-of-run health warnings (catches instrumentation failures
    // that per-turn checkGovernanceHealth() missed due to check_after_turns gate)
    emitEndOfRunHealthWarnings(fp.get(), timestamp);

    // End-of-run scoring snapshot for cross-run analysis. Re-emitted only when
    // the score actually moved since the last one: a run that writes reports
    // more than once (clean execute() then a quality-gate exit) otherwise files
    // an identical snapshot each time.
    if (rules().scoring.enabled && cumulative_score_ > 0 &&
        cumulative_score_ != scoring_snapshot_last_score_) {
        scoring_snapshot_last_score_ = cumulative_score_;
        nlohmann::json snap;
        snap["run_id"] = run_id_;
        snap["event_type"] = "ScoringSnapshot";
        snap["timestamp"] = timestamp;
        snap["cumulative_score"] = cumulative_score_;
        snap["risk_zone"] = cumulative_score_ >= rules().scoring.red_threshold ? "RED" :
                            cumulative_score_ >= rules().scoring.yellow_threshold ? "YELLOW" : "GREEN";
        nlohmann::json breakdown = nlohmann::json::object();
        for (const auto& [rule, total] : score_contributions_) {
            breakdown[rule] = total;
        }
        snap["score_breakdown"] = breakdown;
        // Held until the line is written and flushed: the next writer seeds its
        // prev_hash from the file's tail, so a sealed line that is not in the
        // file yet gives two events the same predecessor (A164).
        std::unique_lock<std::mutex> hlock(telemetry_hash_mutex_, std::defer_lock);
        if (rules().telemetry_output.tamper_evidence.enabled) {
            hlock.lock();
            snap["prev_hash"] = chainPrevLocked(fp.get());
            last_telemetry_hash_ = computeHash(naab::text::dumpEvidence(snap),
                rules().telemetry_output.tamper_evidence);
            snap["hash"] = last_telemetry_hash_;
            chained_events_this_run_++;
        }
        std::string sline = naab::text::dumpEvidence(snap) + "\n";
        if (checkedWrite(fp.get(), sline, telemetry_write_failures_))
            events_written++;
        fflush(fp.get());
        forwardTelemetry(naab::text::dumpEvidence(snap));
    }

    // Bundle 20: this run's history events and carry, before RunEnd counts them.
    // Not from a run that only reads the history (keepRunHistoryReadOnly()).
    if (history_active_.load() && history_writes_.load()) {
        if (!history_private_log_.empty()) {
            // Telemetry on, its chain off: the history lives in the private log.
            try { writePrivateHistory(timestamp, results_snapshot); } catch (...) {}
        } else {
            try { events_written += writeHistoryLocked(fp.get(), timestamp, results_snapshot); }
            catch (...) {}
        }
    }

    // RunEnd anchor: declares this run's chained event count so the verifier
    // can detect trailing truncation. Emitted once, after all other events.
    emitRunEnd(fp.get(), timestamp);

    // fp_deleter handles flock(LOCK_UN) + fclose automatically.

    // This line used to report only events_written -- the check results dumped
    // here at exit -- while every agent event (AGENT_SEND, CDD_TURN,
    // VALIDATION_RECORDED, ...) is written live by writeAgentTelemetry(), as
    // are the chain anchors and attestations. An
    // agent run therefore printed "30 events written" over a file of 112
    // lines, which reads as telemetry loss (an outside dogfood run spent time
    // investigating flushing because of it). Both counts are reported now.
    const long long agent_events = agent_events_written_.load(std::memory_order_relaxed);
    // writeTelemetry() runs more than once per run (writeReports has many call
    // sites), so print only when something new was written since the last line,
    // and print the run's running total: the last line printed matches the
    // file. It printed this call's check results only, so a second write (the
    // end of a clean run writes once more, A195(b)) read as lost events.
    check_events_written_total_ += static_cast<long long>(events_written);
    if (events_written > 0 || agent_events != agent_events_reported_) {
        agent_events_reported_ = agent_events;
        int failures = telemetry_write_failures_.load(std::memory_order_relaxed);
        std::string breakdown = agent_events > 0
            ? fmt::format(" ({} check results + {} agent, anchor and health events)",
                          check_events_written_total_, agent_events)
            : std::string();
        std::string failure_note = failures > 0
            ? fmt::format(" ({} write failures)", failures) : std::string();
        fprintf(stderr, "[governance] Telemetry: %lld events written to %s%s%s\n",
                check_events_written_total_ + agent_events,
                rules().telemetry_output.output_file.c_str(),
                breakdown.c_str(), failure_note.c_str());
    }
}

void GovernanceEngine::writeAgentTelemetry(
    const std::string& event_type,
    const std::unordered_map<std::string, std::string>& fields) {

    if (!rules().telemetry_output.enabled || rules().telemetry_output.output_file.empty()) return;

    auto fp_deleter = [](FILE* f) {
        unlockEvidenceFile(f);
        fclose(f);
    };
    std::unique_ptr<FILE, decltype(fp_deleter)> fp(
        fopen(rules().telemetry_output.output_file.c_str(), "a"), fp_deleter);
    if (!fp) return;
    if (!lockEvidenceFile(fp.get())) {
        fprintf(stderr, "[governance] warning: telemetry file lock failed\n");
    }

    // ISO timestamp
    auto now = std::chrono::system_clock::now();
    auto t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    char ts_buf[32];
    std::strftime(ts_buf, sizeof(ts_buf), "%Y-%m-%dT%H:%M:%S", &tm_buf);

    nlohmann::json ev;
    ev["run_id"] = run_id_;
    ev["agent_id"] = agent_id_;
    ev["event_type"] = event_type;
    ev["timestamp"] = std::string(ts_buf);
    for (const auto& [k, v] : fields) {
        // cdd_snapshot carries a pre-serialized JSON object (decision-state
        // snapshot) — embed it structurally so it is queryable and covered
        // by the event hash as one object.
        if (k == "cdd_snapshot") {
            try {
                ev[k] = nlohmann::json::parse(v);
                continue;
            } catch (...) { /* fall through to string */ }
        }
        // Path sanitiser first, then valid UTF-8 (A207): a guidance delivery's
        // recorded_sha256 is computed over the same two steps in this order.
        ev[k] = naab::text::validUtf8(error::ErrorSanitizer::sanitizeFilePaths(v));
    }

    // Tamper-evident hash chain
    // Held until the line is written and flushed: the next writer seeds its
    // prev_hash from the file's tail, so a sealed line that is not in the
    // file yet gives two events the same predecessor (A164).
    std::unique_lock<std::mutex> hlock(telemetry_hash_mutex_, std::defer_lock);
    if (rules().telemetry_output.tamper_evidence.enabled) {
        hlock.lock();
        ev["prev_hash"] = chainPrevLocked(fp.get());
        last_telemetry_hash_ = computeHash(naab::text::dumpEvidence(ev),
            rules().telemetry_output.tamper_evidence);
        ev["hash"] = last_telemetry_hash_;
        chained_events_this_run_++;
    }

    std::string line = naab::text::dumpEvidence(ev) + "\n";
    if (checkedWrite(fp.get(), line, telemetry_write_failures_))
        agent_events_written_.fetch_add(1, std::memory_order_relaxed);

    fflush(fp.get());
    forwardTelemetry(naab::text::dumpEvidence(ev));
}

// --- Agent Interaction Transcript ---

void GovernanceEngine::writeAgentTranscript(const std::string& json_line) {
    if (!rules().transcript.enabled || rules().transcript.output_file.empty()) return;

    // entry_hash is computed over the entry as the caller built it (without
    // the entry_hash field), then embedded in the written line and — when the
    // telemetry hash chain is active — committed into the chain via a
    // TRANSCRIPT_REF event. The transcript itself stays outside the chain
    // (audit/debug log by design), but tampering with an entry becomes
    // detectable against the chained reference.
    std::string entry_hash = security::CryptoUtils::sha256(json_line);
    std::string out_line = json_line;
    std::unordered_map<std::string, std::string> ref_fields;
    ref_fields["entry_hash"] = entry_hash;
    try {
        auto j = nlohmann::json::parse(json_line);
        j["entry_hash"] = entry_hash;
        out_line = naab::text::dumpEvidence(j);
        // Correlation fields for matching the reference to the entry
        if (j.contains("type") && j["type"].is_string())
            ref_fields["entry_type"] = j["type"].get<std::string>();
        if (j.contains("handle_id"))
            ref_fields["handle_id"] = j["handle_id"].dump();
        if (j.contains("turn"))
            ref_fields["turn"] = j["turn"].dump();
        if (j.contains("agent") && j["agent"].is_string())
            ref_fields["config_name"] = j["agent"].get<std::string>();
    } catch (...) {
        // Not valid JSON — write as-is; the reference still commits to it.
    }

    auto fp_deleter = [](FILE* f) {
        unlockEvidenceFile(f);
        fclose(f);
    };
    std::unique_ptr<FILE, decltype(fp_deleter)> fp(
        fopen(rules().transcript.output_file.c_str(), "a"), fp_deleter);
    if (!fp) return;
    if (!lockEvidenceFile(fp.get())) {
        fprintf(stderr, "[governance] warning: transcript file lock failed\n");
    }

    std::string line = out_line + "\n";
    checkedWrite(fp.get(), line, telemetry_write_failures_);

    // Cross-reference into the tamper-evident telemetry chain
    if (rules().telemetry_output.enabled &&
        rules().telemetry_output.tamper_evidence.enabled) {
        writeAgentTelemetry("TRANSCRIPT_REF", ref_fields);
    }
}

bool transcriptRecordsAgent(const TranscriptConfig& t, const std::string& agent_name) {
    if (!t.enabled || t.output_file.empty()) return false;
    if (t.agents.empty()) return true;  // empty = all agents
    for (const auto& a : t.agents) {
        if (a == agent_name) return true;
    }
    return false;
}

bool GovernanceEngine::isTranscriptAgent(const std::string& agent_name) const {
    return transcriptRecordsAgent(rules().transcript, agent_name);
}

// --- Agent Role Application ---
// C1: init-only — copy-mutate-swap to avoid writing shared rules_ptr_
// Stands in for an allow list that admits nothing (see applyAgentRoleTo).
static const char* const kNoLanguageAllowed =
    "(none: the agent role and languages.allowed share no language)";

// Lays the role named agent_id over target_rules. Returns whether a role of
// that name exists. Shared by applyAgentRole() at startup and by every reload
// (applyStartupOverlays), which re-reads the role from the new file (A37).
bool GovernanceEngine::applyAgentRoleTo(GovernanceRules& target_rules,
                                        const std::string& agent_id) {
    for (const auto& role : target_rules.agents) {
        if (role.name != agent_id) continue;
        // Restrict allowed languages: intersect with base allowed_languages
        if (!role.allowed_languages.empty()) {
            if (target_rules.allowed_languages.empty()) {
                // No base restriction — apply role's languages as the restriction
                for (const auto& l : role.allowed_languages)
                    target_rules.allowed_languages.insert(l);
            } else {
                // Intersect: keep only languages in both base AND role
                std::unordered_set<std::string> intersection;
                for (const auto& l : role.allowed_languages) {
                    if (target_rules.allowed_languages.count(l))
                        intersection.insert(l);
                }
                // An EMPTY allow list means "unrestricted", so a role
                // whose languages share nothing with the project's must
                // not leave it empty: that turned `allowed: ["python"]`
                // plus a role naming "ruby" into permission to run Ruby
                // (measured), a role exceeding the project. The marker
                // is not a language name, so it admits nothing.
                if (intersection.empty())
                    intersection.insert(kNoLanguageAllowed);
                target_rules.allowed_languages = intersection;
            }
        }

        // V-GOV-018: Apply per-role shell restriction.
        // Roles can only restrict (deny shell); they cannot grant shell if
        // the global policy already denies it.
        if (role.shell_allowed_set && !role.shell_allowed) {
            target_rules.shell_allowed = false;
        }
        return true;
    }
    return false;
}

void GovernanceEngine::applyAgentRole() {
    role_overlay_ = true;  // every reload lays the role over its rules too
    auto new_rules = std::make_shared<GovernanceRules>(rules());  // copy current
    if (!applyAgentRoleTo(*new_rules, agent_id_)) return;

    // Publish updated rules
    std::atomic_store(&rules_ptr_,
        std::const_pointer_cast<const GovernanceRules>(new_rules));

    // Path restrictions enforced at runtime via checkPathAccess()
    fprintf(stderr, "[governance] Agent role applied: %s (languages: ",
            agent_id_.c_str());
    bool first = true;
    for (const auto& l : new_rules->allowed_languages) {
        if (!first) fprintf(stderr, ", ");
        fprintf(stderr, "%s", l.c_str());
        first = false;
    }
    fprintf(stderr, "), shell: %s\n",
            new_rules->shell_allowed ? "allowed" : "blocked");
}

// --- Environment Variable Substitution ---
std::string GovernanceEngine::substituteEnvVars(const std::string& value) const {
    if (!rules().meta.environment.allow_env_var_substitution) return value;
    std::string result = value;
    try {
        naab::rx::regex re("\\$\\{([^}:]+)(?::-([^}]*))?\\}");
        naab::rx::smatch match;
        std::string::const_iterator search_start = result.cbegin();
        std::string output;
        while (naab::rx::regex_search(search_start, result.cend(), match, re)) {
            output.append(search_start, search_start + match.position());
            std::string var_name = match[1].str();
            std::string default_val = match.size() > 2 ? match[2].str() : "";
            const char* env_val = std::getenv(var_name.c_str());
            output.append(env_val ? env_val : default_val);
            search_start += match.position() + match.length();
        }
        output.append(search_start, result.cend());
        return output;
    } catch (...) { return value; }
}


// ============================================================================
// Polyglot Optimization Checks
// ============================================================================

std::string GovernanceEngine::checkPolyglotOptimization(
    const std::string& language,
    const std::string& code,
    int line
) {
    if (!active_) return "";
    const auto& po = rules().polyglot_optimization;
    if (!po.enabled) return "";

    if (po.calibration.enabled) {
        const_cast<GovernanceEngine*>(this)->loadCalibration();
    }

    // The task->language table the detector reads: govern.json's, then -- when
    // `with_project` -- the project's own preferences (project_context: a
    // CLAUDE.md "prefer X for Y", a manifest's +5), applied in order exactly
    // as they used to be written into the table, then calibration over both.
    // Priority: calibration > govern.json matrix > hardcoded defaults.
    using SourceMatrix = std::map<std::string, std::map<std::string, TaskLanguageScore>>;
    auto buildMatrix = [&](bool with_project, const SourceMatrix& source) {
        std::map<std::string, std::map<std::string, int>> matrix;
        for (const auto& [task, lang_scores] : source) {
            for (const auto& [lang, score_data] : lang_scores) {
                matrix[task][lang] = score_data.score;
            }
        }
        if (with_project) {
            for (const auto& pref : po.project_preferences) {
                int& score = matrix[pref.task][pref.language];  // absent: 0
                score = std::min(100, score + pref.boost);
            }
        }
        if (po.calibration.enabled) {
            for (const auto& [task, lang_entries] : calibration_data_) {
                for (const auto& [lang, entry] : lang_entries) {
                    if (entry.score > 0) {
                        matrix[task][lang] = entry.score;
                    }
                }
            }
        }
        return matrix;
    };

    // Whether a result names a substantially better language for the block.
    auto shouldSuggest = [&](const analyzer::DetectionResult& r) {
        // Never suggest switching to the same language or when there's no real improvement
        if (r.optimal_language == language ||
            r.improvement_percent <= 0 ||
            r.optimal_language_score <= r.current_language_score) {
            return false;
        }
        bool suggest = false;
        // Only suggest when improvement is substantial (>50%) to avoid
        // driving LLMs into infinite language-switching loops over marginal gains.
        // A 25% improvement (40->50) is not worth the code rewrite.
        if (r.improvement_percent > 50) {
            suggest = true;
        } else if (r.current_language_score < 40 && r.optimal_language_score > 80) {
            // Only flag truly bad choices (score < 40 vs optimal > 80)
            suggest = true;
        }
        // Never suggest a language that is blocked by governance
        if (suggest && rules().blocked_languages.count(r.optimal_language)) {
            suggest = false;
        }
        return suggest;
    };

    auto result = analyzer::ComprehensiveTaskDetector(buildMatrix(true, po.task_language_matrix)).analyze(code, language);
    bool should_suggest = shouldSuggest(result);

    // A213: the project's preferences come from files the program can write
    // (CLAUDE.md, a manifest). Decided without them as well, and refused when
    // either decision refuses, so such a file can add a refusal but never lift
    // one: before this, a CLAUDE.md preference or a pyproject.toml let a block
    // this check refused at hard run (observed).
    if (!should_suggest && !po.project_preferences.empty()) {
        auto base = analyzer::ComprehensiveTaskDetector(buildMatrix(false, po.task_language_matrix)).analyze(code, language);
        if (shouldSuggest(base)) {
            result = base;
            should_suggest = true;
        }
    }
    // A315: decided under the matrix of each file this one extends as well, and
    // refused when any decision refuses: a child's matrix can add a refusal but
    // not lift its parent's (a score moved either way can lift one).
    for (size_t i = 0; !should_suggest && i < po.inherited_matrices.size(); ++i) {
        for (bool with_project : {true, false}) {
            if (!with_project && po.project_preferences.empty()) continue;
            auto r = analyzer::ComprehensiveTaskDetector(
                buildMatrix(with_project, po.inherited_matrices[i])).analyze(code, language);
            if (shouldSuggest(r)) {
                result = r;
                should_suggest = true;
                break;
            }
        }
    }
    if (!should_suggest) return "";

    const std::string& level = po.enforcement_level;
    const bool show_suggestions = po.helper_errors.enabled;

    if (level == "hard") {
        // A214: refused through enforce(), so a NAAb try cannot catch it and
        // the run ends with exit 3. It used to be a returned message: a try
        // caught it, uncaught it exited 1, and with helper_errors off (a
        // setting for the hint text) nothing was refused at all (observed).
        if (show_suggestions) {
            // Verbose hint block
            suggestBetterLanguage(
                language, code,
                analyzer::taskIntentToString(result.primary_task),
                {result.optimal_language},
                result.improvement_percent,
                result.reasons
            );
        }
        return enforce("polyglot_optimization", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                fmt::format("Suboptimal language choice: {} scores {}/100 for this block's task, "
                            "{} scores {}/100 (+{}%)",
                            language, result.current_language_score,
                            result.optimal_language, result.optimal_language_score,
                            result.improvement_percent),
                line > 0 ? fmt::format("line {}", line) : "",
                "polyglot_optimization",
                fmt::format("This code must use a more appropriate language for its task.\n"
                            "Rewrite the block in {}.", result.optimal_language),
                fmt::format("<<{} ... >>", language),
                fmt::format("<<{} ... >>", result.optimal_language)));
    }

    if (show_suggestions) {
        // Build concise note for all levels
        std::string note = fmt::format(
            "Consider using {} instead of {} (score: {}/100 vs {}/100, +{}% improvement)",
            result.optimal_language, language,
            result.optimal_language_score, result.current_language_score,
            result.improvement_percent);

        // SOFT optimization is advisory (53d081fb): printed, recorded, not blocking.
        std::string message;
        if (level == "soft") {
            // 1-line advisory via centralized emitAdvisory
            emitAdvisory(fmt::format("[governance] {}", note));
            message = note;
        } else if (level == "advisory") {
            // Record only — no output (check_results_ below handles it)
            message = note;
        }

        // Record check result
        CheckResult check;
        check.rule_name = "polyglot_optimization";
        check.level = level == "soft" ? EnforcementLevel::SOFT : EnforcementLevel::ADVISORY;
        check.passed = (level == "advisory");  // advisory suggestions aren't failures
        check.message = message;
        check.category = "polyglot";
        check.severity = result.improvement_percent > 50 ? "high" :
                        result.improvement_percent > 30 ? "medium" : "low";
        check.line = line;
        check.file = checkFile();
        {
            std::lock_guard<std::mutex> lock(results_mutex_);
            pushCheckResultLocked(check);
            capCheckResultsLocked();  // V-GOV-024
        }
    }

    return "";
}

void GovernanceEngine::suggestBetterLanguage(
    const std::string& current_lang,
    const std::string& /* code */,
    const std::string& task_type,
    const std::vector<std::string>& optimal_langs,
    int improvement_percent,
    const std::vector<std::string>& reasons
) {
    if (!rules().polyglot_optimization.helper_errors.enabled) return;

    bool show_example = rules().polyglot_optimization.helper_errors.show_example_code;

    // Phase 3: Determine confidence level
    std::string confidence = "ESTIMATED";
    std::string confidence_detail;

    // Check calibration data for this task type
    if (!calibration_data_.empty()) {
        // Map semantic task types to calibration categories
        // Calibration uses directory names (numerical, string, etc.)
        // Analyzer uses intent strings (numerical_computation, string_manipulation, etc.)
        std::string cal_task;
        if (task_type.find("numerical") != std::string::npos ||
            task_type.find("linear") != std::string::npos ||
            task_type.find("statistical") != std::string::npos)
            cal_task = "numerical";
        else if (task_type.find("string") != std::string::npos)
            cal_task = "string";
        else if (task_type.find("file") != std::string::npos)
            cal_task = "file_io";
        else if (task_type.find("json") != std::string::npos ||
                 task_type.find("data_serialization") != std::string::npos ||
                 task_type.find("data_parsing") != std::string::npos)
            cal_task = "json";
        else if (task_type.find("concurrent") != std::string::npos ||
                 task_type.find("async") != std::string::npos ||
                 task_type.find("parallel") != std::string::npos)
            cal_task = "concurrency";
        else if (task_type.find("cli") != std::string::npos ||
                 task_type.find("batch") != std::string::npos)
            cal_task = "cli";
        else if (task_type.find("web") != std::string::npos ||
                 task_type.find("network") != std::string::npos)
            cal_task = "web_apis";
        else if (task_type.find("system") != std::string::npos ||
                 task_type.find("memory") != std::string::npos ||
                 task_type.find("process") != std::string::npos)
            cal_task = "systems";

        if (!cal_task.empty() && calibration_data_.count(cal_task)) {
            auto& cal_cat = calibration_data_.at(cal_task);
            bool have_current = cal_cat.count(current_lang) > 0;
            bool have_optimal = !optimal_langs.empty() && cal_cat.count(optimal_langs[0]) > 0;

            if (have_current && have_optimal) {
                confidence = "CALIBRATED";
                auto& cur = cal_cat.at(current_lang);
                auto& opt = cal_cat.at(optimal_langs[0]);
                if (cur.us > 0 && opt.us > 0) {
                    double speedup = (double)cur.us / (double)opt.us;
                    confidence_detail = fmt::format("{} {:.1f}x faster (calibrated on this machine)",
                        optimal_langs[0], speedup);
                }
            }
        }
    }

    // Check confidence display level
    const auto& conf_cfg = rules().polyglot_optimization.confidence;
    if (conf_cfg.min_display_level == "measured" && confidence != "MEASURED") return;
    if (conf_cfg.min_display_level == "calibrated" &&
        confidence != "MEASURED" && confidence != "CALIBRATED") return;
    if (conf_cfg.suppress_unknown && confidence == "UNKNOWN") return;

    // Advice on how to write the program: for its author, not for whoever runs it.
    if (project::inApp()) return;

    // Format helper error similar to stdlib helper errors
    fmt::print("\n  Hint: Language optimization opportunity detected.\n\n");
    fmt::print("  Current language: {} (for {} task)\n", current_lang, task_type);

    if (!optimal_langs.empty()) {
        if (optimal_langs.size() == 1) {
            fmt::print("  Optimal language: {}\n", optimal_langs[0]);
        } else {
            std::string langs_str;
            for (size_t i = 0; i < optimal_langs.size(); ++i) {
                if (i > 0) langs_str += ", ";
                langs_str += optimal_langs[i];
            }
            fmt::print("  Optimal languages: {}\n", langs_str);
        }
    }

    // Phase 3: Show confidence level
    fmt::print("  Confidence: {}\n", confidence);
    if (conf_cfg.show_measurement_details && !confidence_detail.empty()) {
        fmt::print("  Detail: {}\n", confidence_detail);
    }

    if (improvement_percent > 0) {
        fmt::print("  Potential improvement: +{}%\n\n", improvement_percent);
    }

    // Show reasons
    if (!reasons.empty()) {
        fmt::print("  Reasons:\n");
        int count = 0;
        for (const auto& reason : reasons) {
            if (count++ >= 3) break;  // Show top 3 reasons
            fmt::print("    • {}\n", reason);
        }
        fmt::print("\n");
    }

    // Show example if enabled (only if optimal differs from current)
    if (show_example && !optimal_langs.empty() && optimal_langs[0] != current_lang) {
        fmt::print("  Example refactoring:\n");
        fmt::print("    ✗ Current: <<{}  [code] >>\n", current_lang);
        fmt::print("    ✓ Better:  <<{}  [code] >>\n\n", optimal_langs[0]);
    }

    fmt::print("  For more: docs/polyglot/optimization_guide.md\n\n");
}

// ============================================================================
// Empirical Profiling
// ============================================================================

bool GovernanceEngine::isProfilingEnabled() const {
    return active_ && rules().polyglot_optimization.enabled &&
           rules().polyglot_optimization.profiling.enabled;
}

void GovernanceEngine::writeProfileEntry(const std::string& language,
                                         const std::string& task_category,
                                         const std::string& code_hash,
                                         int64_t duration_us) {
    if (!isProfilingEnabled()) return;

    auto& cfg = rules().polyglot_optimization.profiling;

    // Expand ~ in path
    std::string path = cfg.profile_path;
    if (path.size() >= 2 && path[0] == '~' && path[1] == '/') {
        // "~/" expansion. paths::home() resolves USERPROFILE on Windows, where
        // HOME is normally unset and the old form left the tilde in place.
        const std::string home = naab::paths::home();
        if (home != ".") path = home + path.substr(1);
    }

    // Ensure parent directory exists
    auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent);
    }

    // Read existing entries (ring buffer)
    nlohmann::json entries = nlohmann::json::array();
    {
        std::ifstream in(path);
        if (in.is_open()) {
            try {
                nlohmann::json existing;
                in >> existing;
                if (existing.is_array()) entries = existing;
            } catch (...) {
                // Corrupted file — start fresh
            }
        }
    }

    // Build new entry
    auto now = std::chrono::system_clock::now();
    auto ts = std::chrono::duration_cast<std::chrono::seconds>(
        now.time_since_epoch()).count();

    nlohmann::json entry;
    entry["lang"] = language;
    entry["task"] = task_category;
    if (cfg.include_code_hash && !code_hash.empty()) {
        entry["hash"] = code_hash;
    }
    entry["us"] = duration_us;
    entry["ts"] = ts;

    entries.push_back(entry);

    // Ring buffer: trim to max_entries
    if (cfg.max_entries > 0 && (int)entries.size() > cfg.max_entries) {
        int excess = (int)entries.size() - cfg.max_entries;
        entries.erase(entries.begin(), entries.begin() + excess);
    }

    // Write back
    std::ofstream out(path);
    if (out.is_open()) {
        out << naab::text::dumpEvidence(entries, 2);
    }
}

bool GovernanceEngine::loadCalibration() {
    // Polyglot blocks are scanned on every async fn's thread, and any scan may
    // be the first to need the calibration. Load it once, under a lock, and
    // publish it only when it is complete: the flag used to be a plain bool set
    // BEFORE the data was read, so a second thread could read a half-built map
    // (ThreadSanitizer, Bundle 9). Same shape as loadScoringCalibration().
    if (calibration_loaded_.load(std::memory_order_acquire)) return !calibration_data_.empty();
    std::lock_guard<std::mutex> lock(polyglot_calibration_mutex_);
    if (calibration_loaded_.load(std::memory_order_relaxed)) return !calibration_data_.empty();
    const bool ok = [&]() -> bool {
        auto& cfg = rules().polyglot_optimization.calibration;
        // Not in an app: its scores go over the ones in the rules and can lift a
        // refusal, and this file is one the person running it can write.
        if (!cfg.enabled || project::inApp()) return false;

        // Expand ~ in path
        std::string path = cfg.calibration_path;
        if (path.size() >= 2 && path[0] == '~' && path[1] == '/') {
            // "~/" expansion. paths::home() resolves USERPROFILE on Windows, where
            // HOME is normally unset and the old form left the tilde in place.
            const std::string home = naab::paths::home();
            if (home != ".") path = home + path.substr(1);
        }

        std::ifstream in(path);
        if (!in.is_open()) return false;

        try {
            nlohmann::json j;
            in >> j;

            if (!j.contains("results") || !j["results"].is_object()) return false;

            // Check age
            if (cfg.max_age_days > 0 && j.contains("timestamp") && j["timestamp"].is_string()) {
                // Simple age check: compare epoch-based if available
                // For now, just load the data regardless of age
            }

            for (auto& [task, lang_scores] : j["results"].items()) {
                if (!lang_scores.is_object()) continue;
                for (auto& [lang, data] : lang_scores.items()) {
                    CalibrationEntry entry;
                    if (data.is_object()) {
                        if (data.contains("us")) entry.us = data["us"].get<int64_t>();
                        if (data.contains("score")) entry.score = data["score"].get<int>();
                    }
                    calibration_data_[task][lang] = entry;
                }
            }

            return !calibration_data_.empty();
        } catch (...) {
            return false;
        }
    }();
    calibration_loaded_.store(true, std::memory_order_release);
    return ok;
}

// ============================================================================
// Polyglot Consensus Verification
// ============================================================================

bool GovernanceEngine::isVerificationEnabled() const {
    return active_ &&
           rules().polyglot_optimization.enabled &&
           rules().polyglot_optimization.verification.enabled &&
           !rules().polyglot_optimization.verification.consensus_languages.empty();
}

bool GovernanceEngine::isNumericString(const std::string& s) {
    if (s.empty()) return false;
    char* end = nullptr;
    std::strtod(s.c_str(), &end);
    return end != s.c_str() && *end == '\0';
}

std::string GovernanceEngine::escapeStringForVerification(const std::string& s) {
    std::string result;
    for (char c : s) {
        if (c == '\'') result += "\\'";
        else if (c == '\"') result += "\\\"";
        else if (c == '\\') result += "\\\\";
        else if (c == '\n') result += "\\n";
        else if (c == '\r') continue;
        else result += c;
    }
    return result;
}

bool GovernanceEngine::compareResults(const std::string& a, const std::string& b, double tolerance) {
    // Exact string match first (fast path)
    if (a == b) return true;

    // Whitespace-normalized string match
    auto normalize = [](const std::string& s) -> std::string {
        std::string result;
        for (char c : s) {
            if (c == '\r') continue;
            result += c;
        }
        // Trim trailing whitespace/newlines
        while (!result.empty() && (result.back() == '\n' || result.back() == ' ' || result.back() == '\t'))
            result.pop_back();
        // Trim leading whitespace
        size_t start = result.find_first_not_of(" \t\n");
        if (start != std::string::npos) result = result.substr(start);
        return result;
    };

    std::string na = normalize(a);
    std::string nb = normalize(b);
    if (na == nb) return true;

    // Numeric comparison with tolerance
    if (isNumericString(na) && isNumericString(nb)) {
        double da = std::stod(na);
        double db = std::stod(nb);
        return std::abs(da - db) <= tolerance;
    }

    return false;
}

std::string GovernanceEngine::classifyTaskForVerification(
    const std::string& code, const std::string& language) {

    std::map<std::string, std::map<std::string, int>> matrix;
    for (const auto& [task, lang_scores] : rules().polyglot_optimization.task_language_matrix) {
        for (const auto& [lang, score_data] : lang_scores) {
            matrix[task][lang] = score_data.score;
        }
    }
    // The project's preferences, as they used to be written into the table.
    for (const auto& pref : rules().polyglot_optimization.project_preferences) {
        int& score = matrix[pref.task][pref.language];
        score = std::min(100, score + pref.boost);
    }

    analyzer::ComprehensiveTaskDetector detector(matrix);
    auto result = detector.analyze(code, language);
    return analyzer::taskIntentToString(result.primary_task);
}

std::string GovernanceEngine::extractMathExpression(
    const std::string& code, const std::string& lang) {

    std::string trimmed = code;
    auto start = trimmed.find_first_not_of(" \t\n\r");
    auto end = trimmed.find_last_not_of(" \t\n\r");
    if (start == std::string::npos) return "";
    trimmed = trimmed.substr(start, end - start + 1);

    // Single line? Likely a pure expression
    if (trimmed.find('\n') == std::string::npos) {
        // Strip common wrappers
        if (lang == "python" && trimmed.substr(0, 6) == "print(" && trimmed.back() == ')')
            return trimmed.substr(6, trimmed.size() - 7);
        if ((lang == "javascript" || lang == "js") && trimmed.substr(0, 12) == "console.log(" && trimmed.back() == ')')
            return trimmed.substr(12, trimmed.size() - 13);
        if (lang == "ruby" && trimmed.size() > 5 && trimmed.substr(0, 5) == "puts ")
            return trimmed.substr(5);

        // Check if it looks like a math expression
        bool looks_numeric = true;
        for (char c : trimmed) {
            if (!std::isdigit(c) && c != '.' && c != '+' && c != '-' &&
                c != '*' && c != '/' && c != '(' && c != ')' && c != ' ' &&
                c != '%' && c != 'e' && c != 'E') {
                looks_numeric = false;
                break;
            }
        }
        if (looks_numeric) return trimmed;
    }

    // Multi-line: look for last line as the result expression
    std::istringstream stream(trimmed);
    std::string line, last_line;
    while (std::getline(stream, line)) {
        auto ls = line.find_first_not_of(" \t");
        if (ls != std::string::npos) last_line = line.substr(ls);
    }

    // Check if last line is a simple expression (no assignment, no import)
    if (!last_line.empty() && last_line.find('=') == std::string::npos &&
        last_line.find("import") == std::string::npos) {
        // Strip print wrappers from last line too
        if (last_line.substr(0, 6) == "print(" && last_line.back() == ')')
            return last_line.substr(6, last_line.size() - 7);
        if (last_line.substr(0, 12) == "console.log(" && last_line.back() == ')')
            return last_line.substr(12, last_line.size() - 13);
        return last_line;
    }

    return "";  // Can't extract — fallback to echo strategy
}

std::string GovernanceEngine::generateEchoCode(
    const std::string& target_lang, const std::string& value) {
    std::string esc = escapeStringForVerification(value);
    if (target_lang == "python") return "print('" + esc + "')";
    if (target_lang == "javascript" || target_lang == "js")
        return "console.log('" + esc + "')";
    if (target_lang == "go")
        return "package main\nimport \"fmt\"\nfunc main(){fmt.Print(\"" + esc + "\")}";
    if (target_lang == "ruby") return "print '" + esc + "'";
    if (target_lang == "nim") return "import std/strutils\nstdout.write(\"" + esc + "\")";
    if (target_lang == "julia") return "print(\"" + esc + "\")";
    if (target_lang == "rust")
        return "fn main(){print!(\"" + esc + "\");}";
    if (target_lang == "shell" || target_lang == "sh" || target_lang == "bash")
        return "printf '%s' '" + esc + "'";
    // Default fallback
    return "print('" + esc + "')";
}

std::string GovernanceEngine::generateVerificationCode(
    const std::string& task_type,
    const std::string& original_code,
    const std::string& original_result,
    const std::string& source_lang,
    const std::string& target_lang)
{
    // ================================================================
    // NUMERICAL VERIFICATION
    // ================================================================
    if (task_type.find("numerical") != std::string::npos ||
        task_type.find("statistical") != std::string::npos ||
        task_type.find("linear") != std::string::npos) {

        std::string expr = extractMathExpression(original_code, source_lang);

        if (target_lang == "python") {
            if (!expr.empty())
                return "result = " + expr + "\nprint(result)";
            return "print(" + original_result + ")";
        }
        else if (target_lang == "javascript" || target_lang == "js") {
            if (!expr.empty())
                return "console.log(" + expr + ")";
            return "console.log(" + original_result + ")";
        }
        else if (target_lang == "go") {
            std::string e = expr.empty() ? original_result : expr;
            return "package main\nimport \"fmt\"\nfunc main() {\n\tfmt.Print(" + e + ")\n}";
        }
        else if (target_lang == "ruby") {
            return "print " + (expr.empty() ? original_result : expr);
        }
        else if (target_lang == "nim") {
            std::string e = expr.empty() ? original_result : expr;
            return "import std/strutils\nstdout.write($(" + e + "))";
        }
        else if (target_lang == "julia") {
            return "print(" + (expr.empty() ? original_result : expr) + ")";
        }
        else if (target_lang == "rust") {
            std::string e = expr.empty() ? original_result : expr;
            return "fn main() { print!(\"{}\", " + e + "); }";
        }
        else if (target_lang == "shell" || target_lang == "sh" || target_lang == "bash") {
            std::string e = expr.empty() ? original_result : expr;
            return "echo $(( " + e + " ))";
        }
    }

    // ================================================================
    // STRING VERIFICATION
    // ================================================================
    if (task_type.find("string") != std::string::npos) {
        return generateEchoCode(target_lang, original_result);
    }

    // ================================================================
    // JSON / DATA VERIFICATION
    // ================================================================
    if (task_type.find("json") != std::string::npos ||
        task_type.find("data_parsing") != std::string::npos ||
        task_type.find("data_serialization") != std::string::npos) {

        std::string esc = escapeStringForVerification(original_result);
        if (target_lang == "python") {
            return "import json\ndata = json.loads('" + esc + "')\nprint(json.dumps(data, sort_keys=True))";
        }
        else if (target_lang == "javascript" || target_lang == "js") {
            return "const d = JSON.parse('" + esc + "');\n"
                   "const keys = Object.keys(d).sort();\n"
                   "const sorted = {}; keys.forEach(k => sorted[k] = d[k]);\n"
                   "console.log(JSON.stringify(sorted))";
        }
        else if (target_lang == "go") {
            return "package main\nimport(\"encoding/json\"\n\"fmt\")\n"
                   "func main() {\n\tvar d map[string]interface{}\n"
                   "\tjson.Unmarshal([]byte(`" + original_result + "`), &d)\n"
                   "\tb, _ := json.Marshal(d)\n\tfmt.Print(string(b))\n}";
        }
        // Other languages: echo the result
        return generateEchoCode(target_lang, original_result);
    }

    // ================================================================
    // FILE / CLI / WEB / CONCURRENCY / SYSTEMS — echo only
    // (Can't safely re-run side effects)
    // ================================================================
    return generateEchoCode(target_lang, original_result);
}

// --- Output Baselines ---

// The baselines store is shared: the VM's async fn workers run blocks on the
// same engine, so every function below holds baselines_mutex_ (the *Locked
// helpers expect it held). A mismatch is enforced after the lock is released.
void GovernanceEngine::loadBaselinesLocked() {
    if (baselines_loaded_) return;
    baselines_loaded_ = true;

    // Resolved against govern.json's directory, by the one function the
    // file's write protection also uses (A290).
    std::string path = outputBaselinesFile(rules());
    baselines_path_ = path;

    // Allocate JSON object on heap (opaque via void*)
    auto* data = new nlohmann::json();
    baselines_data_ = data;

    std::ifstream in(path);
    if (in.is_open()) {
        try {
            in >> *data;
        } catch (...) {
            // Corrupt file — start fresh
            *data = nlohmann::json::object();
        }
    }

    if (!data->contains("version")) (*data)["version"] = "1.0";
    if (!data->contains("entries")) (*data)["entries"] = nlohmann::json::object();
}

void GovernanceEngine::saveBaselines() const {
    std::lock_guard<std::mutex> lock(baselines_mutex_);
    if (!baselines_dirty_ || !baselines_data_) return;
    auto* data = static_cast<nlohmann::json*>(baselines_data_);

    auto parent = std::filesystem::path(baselines_path_).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent);
    }

    std::ofstream out(baselines_path_);
    if (out.is_open()) {
        out << data->dump(2) << "\n";
        baselines_dirty_ = false;
    }
}

void GovernanceEngine::recordBaselineLocked(const std::string& key,
                                            const std::string& output,
                                            const std::string& type) {
    loadBaselinesLocked();
    if (!baselines_data_) return;
    auto* data = static_cast<nlohmann::json*>(baselines_data_);

    auto now = std::chrono::system_clock::now();
    auto ts = std::chrono::duration_cast<std::chrono::seconds>(
        now.time_since_epoch()).count();

    nlohmann::json entry;
    entry["output"] = output;
    entry["type"] = type;
    entry["recorded_at"] = ts;
    entry["runs"] = 1;
    entry["last_seen"] = ts;

    (*data)["entries"][key] = entry;
    baselines_dirty_ = true;
}

void GovernanceEngine::recordBaseline(const std::string& key,
                                       const std::string& output,
                                       const std::string& type) {
    std::lock_guard<std::mutex> lock(baselines_mutex_);
    recordBaselineLocked(key, output, type);
}

std::string GovernanceEngine::checkBaseline(const std::string& key,
                                             const std::string& output,
                                             const std::string& type,
                                             int line) {
    if (!rules().baselines.enabled) return "";

    std::string expected;
    bool no_baseline = false;
    {
        std::lock_guard<std::mutex> lock(baselines_mutex_);
        loadBaselinesLocked();
        if (!baselines_data_) return "";
        auto* data = static_cast<nlohmann::json*>(baselines_data_);

        auto& entries = (*data)["entries"];
        if (!entries.contains(key)) {
            if (rules().baselines.auto_record) {
                // A run that records: this output becomes the block's baseline.
                recordBaselineLocked(key, output, type);
                baselines_recorded_this_run_.insert(key);
                return "";
            }
            // A run that checks and does not record: a block with no recorded
            // baseline is refused below. It used to pass, so a check run
            // passed every block nobody had recorded (A143(b)).
            no_baseline = true;
        } else if (baselines_recorded_this_run_.count(key)) {
            // Recorded by this run, so not a baseline yet: never compared in
            // the run that recorded it (A143(a)). Entries from earlier runs
            // are compared as before.
            return "";
        }
    }
    // The refusal and the mismatch are enforced with the lock released.
    if (no_baseline) {
        return enforce("baselines", rules().baselines.level,
            formatError(rules().baselines.level,
                fmt::format("No recorded baseline for this block's output: '{}'", key),
                line > 0 ? fmt::format("line {}", line) : "",
                "baselines",
                "This run checks each block's output against its recorded baseline, and\n"
                "no baseline was recorded for this block with these inputs. Record it in a\n"
                "recording run, then check again.",
                "", ""));
    }
    {
        std::lock_guard<std::mutex> lock(baselines_mutex_);
        auto* data = static_cast<nlohmann::json*>(baselines_data_);
        auto& entry = (*data)["entries"][key];   // present: keys are never removed
        expected = entry.contains("output") && entry["output"].is_string() ? entry["output"].get<std::string>() : "";
        std::string expected_type = entry.contains("type") && entry["type"].is_string() ? entry["type"].get<std::string>() : "";

        // Compare using tolerance for numeric types
        bool matches = false;
        if ((type == "float" || type == "int") &&
            (expected_type == "float" || expected_type == "int")) {
            matches = compareResults(output, expected, rules().baselines.tolerance);
        } else {
            matches = (output == expected);
        }

        if (matches) {
            // Update runs counter and last_seen
            int runs = (entry.contains("runs") && entry["runs"].is_number_integer()) ? entry["runs"].get<int>() : 0;
            entry["runs"] = runs + 1;
            auto now = std::chrono::system_clock::now();
            auto ts = std::chrono::duration_cast<std::chrono::seconds>(
                now.time_since_epoch()).count();
            entry["last_seen"] = ts;
            baselines_dirty_ = true;
            return "";
        }
    }

    // Mismatch
    return enforce("baselines", rules().baselines.level,
        formatError(rules().baselines.level,
            // The two outputs are shown as a contract clause shows a value
            // (contractShownValue(): a secret or PII shape withheld, a long one
            // cut): this message is recorded in telemetry and the reports.
            fmt::format("Baseline mismatch for '{}': expected '{}', got '{}'",
                key, contractShownValue(expected), contractShownValue(output)),
            line > 0 ? fmt::format("line {}", line) : "",
            "baselines",
            "Output has changed from previously recorded baseline",
            "", ""));
}

// One inline block's output baseline, for both engines and both tree-walker
// paths (A56): keyed language:hash:line, the hash over the block's own text,
// so a baseline recorded on one engine is the one the other checks. "" when
// governance is off, baselines are off or the block returned nothing.
namespace {
// A bound value as text that is the same in every run: lists in order, dict
// keys sorted (a dict is an unordered map, so its own text can change order),
// anything that is not data as its type and text.
nlohmann::json canonicalBaselineInput(const interpreter::NaabVal& v, int depth) {
    if (depth > 64) return "<nested too deep>";
    if (v.isNull()) return nullptr;
    if (v.isBool()) return v.asBool();
    if (v.isInt()) return v.asInt();
    if (v.isDouble()) return v.asDouble();
    if (v.isString()) return v.asString();
    if (v.isList()) {
        nlohmann::json a = nlohmann::json::array();
        for (const auto& item : v.asListConst()) a.push_back(canonicalBaselineInput(item, depth + 1));
        return a;
    }
    if (v.isDict()) {
        nlohmann::json o = nlohmann::json::object();   // std::map: keys sorted
        for (const auto& [k, item] : v.asDictConst()) o[k] = canonicalBaselineInput(item, depth + 1);
        return o;
    }
    return v.getTypeName() + ":" + v.toString();
}
}  // namespace

// The baselines file as the engine opens it: a relative baselines.path is
// resolved against govern.json's directory (an inline config's "<inline>"
// has none, so the path stays relative to the working directory). One copy,
// for the store and its write protection (A290).
std::string GovernanceEngine::outputBaselinesFile(const GovernanceRules& r) const {
    std::string path = r.baselines.path;
    if (!path.empty() && path[0] != '/' && !std::filesystem::path(path).is_absolute()) {
        path = (std::filesystem::path(loaded_path_).parent_path() / path).string();
    }
    return path;
}

// One inline block's output baseline, for both engines and both tree-walker
// paths (A56): keyed language:hash:line, the hash over the block's own text,
// so a baseline recorded on one engine is the one the other checks. A block
// with bound variables adds ":in=" and a hash of their names and values, so
// one block called with different inputs has one baseline per input (A143:
// `<<python[n]>> n*n` over 2 and 3 compared 9 against 4); a block with none
// keeps the key it always had. "" when governance is off, baselines are off
// or the block returned nothing.
std::string GovernanceEngine::checkOutputBaseline(
        const std::string& language, const std::string& code,
        const interpreter::NaabVal& result, int line,
        const std::vector<std::pair<std::string, interpreter::NaabVal>>& inputs) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::After);  // A297
    if (!isActive() || result.isNull() || !rules().baselines.enabled) return "";
    std::size_t code_hash = std::hash<std::string>{}(code);
    char hash_buf[16];
    snprintf(hash_buf, sizeof(hash_buf), "%06zx", code_hash & 0xFFFFFF);
    std::string key = language + ":" +
        (rules().baselines.hash_keys ? std::string(hash_buf) : "") +
        ":" + std::to_string(line);
    if (!inputs.empty()) {
        nlohmann::json in = nlohmann::json::array();
        for (const auto& [name, value] : inputs) {
            in.push_back(nlohmann::json::array({name, canonicalBaselineInput(value, 0)}));
        }
        key += ":in=" + security::CryptoUtils::sha256(naab::text::dumpEvidence(in)).substr(0, 16);
    }
    return checkBaseline(key, result.toString(), result.getTypeName(), line);
}

// --- Drift Tracking ---

void GovernanceEngine::writeDriftEvent(
    const std::string& language, const std::string& task_type,
    const std::string& code_hash, const std::string& expected,
    const std::string& got, int line, int consensus, int total,
    const std::string& file) {

    auto& dtc = rules().polyglot_optimization.verification.drift_tracking;
    if (!dtc.enabled) return;

    // Expand ~ in path
    std::string path = dtc.path;
    if (path.size() >= 2 && path[0] == '~' && path[1] == '/') {
        // "~/" expansion. paths::home() resolves USERPROFILE on Windows, where
        // HOME is normally unset and the old form left the tilde in place.
        const std::string home = naab::paths::home();
        if (home != ".") path = home + path.substr(1);
    }

    // Ensure parent directory exists
    auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent);
    }

    // Build JSONL entry
    auto now = std::chrono::system_clock::now();
    auto ts = std::chrono::duration_cast<std::chrono::seconds>(
        now.time_since_epoch()).count();

    nlohmann::json entry;
    entry["ts"] = ts;
    entry["lang"] = language;
    entry["task"] = task_type;
    if (dtc.include_code_hash && !code_hash.empty()) entry["hash"] = code_hash;
    entry["expected"] = expected;
    entry["got"] = got;
    entry["line"] = line;
    entry["consensus"] = consensus;
    entry["total"] = total;
    if (!file.empty()) entry["file"] = file;

    // Append-only write (O(1) per event instead of O(n) read+write)
    {
        std::ofstream out(path, std::ios::app);
        if (out.is_open()) {
            out << naab::text::dumpEvidence(entry) << "\n";
        }
    }

    // Periodic ring buffer trim — only when writes exceed max_entries
    drift_write_count_++;
    if (dtc.max_entries > 0 && drift_write_count_ >= dtc.max_entries) {
        drift_write_count_ = 0;
        std::vector<std::string> lines;
        {
            std::ifstream in(path);
            if (in.is_open()) {
                std::string l;
                while (std::getline(in, l)) {
                    if (!l.empty()) lines.push_back(l);
                }
            }
        }
        if (static_cast<int>(lines.size()) > dtc.max_entries) {
            int excess = static_cast<int>(lines.size()) - dtc.max_entries;
            lines.erase(lines.begin(), lines.begin() + excess);
            std::ofstream out(path);
            if (out.is_open()) {
                for (const auto& l : lines) {
                    out << l << "\n";
                }
            }
        }
    }
}

void GovernanceEngine::analyzeDriftTrend(const std::string& language) {
    auto& dtc = rules().polyglot_optimization.verification.drift_tracking;
    if (!dtc.enabled) return;

    // Expand ~ in path
    std::string path = dtc.path;
    if (path.size() >= 2 && path[0] == '~' && path[1] == '/') {
        // "~/" expansion. paths::home() resolves USERPROFILE on Windows, where
        // HOME is normally unset and the old form left the tilde in place.
        const std::string home = naab::paths::home();
        if (home != ".") path = home + path.substr(1);
    }

    // Read JSONL and filter by language
    std::vector<nlohmann::json> events;
    {
        std::ifstream in(path);
        if (!in.is_open()) return;
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty()) continue;
            try {
                auto j = nlohmann::json::parse(line);
                if (j.contains("lang") && j["lang"].is_string() && j["lang"].get<std::string>() == language) {
                    events.push_back(std::move(j));
                }
            } catch (...) {
                // Skip corrupt lines
            }
        }
    }

    // Look at last trend_window events
    int window = dtc.trend_window;
    int start = static_cast<int>(events.size()) > window
        ? static_cast<int>(events.size()) - window : 0;

    // Count events in the window — every logged event IS a drift event
    int events_in_window = 0;
    for (int i = start; i < static_cast<int>(events.size()); i++) {
        events_in_window++;
    }

    if (events_in_window == 0) return;

    // Rate = drift_events / window_size
    // e.g., 3 drift events in a window of 10 → 30% → triggers at threshold 0.3
    double drift_rate = static_cast<double>(events_in_window) / static_cast<double>(window);

    if (drift_rate >= dtc.escalation_threshold) {
        fprintf(stderr,
            "\n  [governance] DRIFT TREND WARNING: %s has %.0f%% drift rate "
            "(%d events in last %d window)\n"
            "    Threshold: %.0f%% — consider investigating %s block consistency\n\n",
            language.c_str(), drift_rate * 100.0,
            events_in_window, window,
            dtc.escalation_threshold * 100.0, language.c_str());
    }
}

std::string GovernanceEngine::verifyPolyglotResult(
    const std::string& language,
    const std::string& code,
    const std::string& result_str,
    int line)
{
    if (!isVerificationEnabled()) return "";

    auto& cfg = rules().polyglot_optimization.verification;

    // 1. Classify the task
    std::string task_type = classifyTaskForVerification(code, language);

    // 2. Check if this task type should be verified
    if (!cfg.verify_task_types.empty()) {
        bool found = false;
        for (const auto& vt : cfg.verify_task_types) {
            if (task_type.find(vt) != std::string::npos || vt.find(task_type) != std::string::npos) {
                found = true;
                break;
            }
        }
        if (!found) return "";
    }

    // 3. Filter consensus languages to installed only, skip original language
    auto& registry = runtime::LanguageRegistry::instance();
    std::vector<std::string> available_langs;
    std::string norm_lang = normalizeLanguage(language);
    for (const auto& lang : cfg.consensus_languages) {
        std::string norm = normalizeLanguage(lang);
        if (norm == norm_lang) continue;
        // getExecutor() is the execution gate: it THROWS for a language the
        // sandbox or the project's shell policy refuses. A refused language
        // cannot run a verification, so it is unavailable, not a fatal error.
        try {
            if (registry.getExecutor(norm) != nullptr) {
                available_langs.push_back(norm);
            }
        } catch (const governance::GovernanceHardError&) {
            throw;
        } catch (const std::runtime_error&) {
        }
    }

    if (available_langs.empty()) return "";

    // 4. Run verification in each language
    std::vector<VerificationResult> results;
    results.push_back({norm_lang, result_str, 0, true, ""});  // Original

    for (const auto& target_lang : available_langs) {
        VerificationResult vr;
        vr.language = target_lang;

        std::string verif_code = generateVerificationCode(
            task_type, code, result_str, norm_lang, target_lang);

        if (verif_code.empty()) {
            vr.success = false;
            vr.error = "No template available";
            results.push_back(vr);
            continue;
        }

        auto start_time = std::chrono::steady_clock::now();
        try {
            auto* verif_executor = registry.getExecutor(target_lang);
            if (!verif_executor) {
                vr.success = false;
                vr.error = "Executor not found";
                results.push_back(vr);
                continue;
            }

            auto verif_value = verif_executor->executeWithReturn(verif_code);
            vr.result = verif_value.isNull() ? "" : verif_value.toString();
            vr.success = true;
            // Drain captured output to prevent leaking into subsequent real executions
            verif_executor->getCapturedOutput();
        } catch (const governance::GovernanceHardError&) {
            throw;
        } catch (const std::exception& e) {
            vr.success = false;
            vr.error = e.what();
        }

        auto end_time = std::chrono::steady_clock::now();
        vr.duration_us = std::chrono::duration_cast<std::chrono::microseconds>(end_time - start_time).count();
        results.push_back(vr);
    }

    // 5. Compare all results against original
    int agree_count = 0;
    int total_count = 0;
    std::vector<std::string> drift_details;

    for (const auto& vr : results) {
        if (!vr.success) continue;
        total_count++;
        if (compareResults(result_str, vr.result, cfg.tolerance)) {
            agree_count++;
        } else {
            drift_details.push_back(fmt::format("{}={}", vr.language, vr.result));
        }
    }

    // 6. Format and output governance message
    bool consensus = (agree_count >= cfg.min_consensus) && drift_details.empty();

    if (consensus) {
        std::string lang_vals;
        for (const auto& vr : results) {
            if (!vr.success) continue;
            if (!lang_vals.empty()) lang_vals += "  ";
            lang_vals += fmt::format("{}={}", vr.language, vr.result);
        }
        fmt::print("\n  [governance] Verification: {} block (line {})\n", language, line);
        if (cfg.show_drift_details) {
            fmt::print("    \xe2\x9c\x93 {}  ({}/{} agree)\n\n", lang_vals, agree_count, total_count);
        } else {
            fmt::print("    \xe2\x9c\x93 {}/{} agree\n\n", agree_count, total_count);
        }
        return "";
    }

    // Drift detected
    std::string level_str = cfg.enforcement_level;
    std::string level_upper = level_str;
    std::transform(level_upper.begin(), level_upper.end(), level_upper.begin(), ::toupper);

    fmt::print("\n  [governance] Verification MISMATCH: {} block (line {})  [{}]\n",
        language, line, level_upper);

    if (cfg.show_drift_details) {
        for (const auto& vr : results) {
            if (!vr.success) {
                fmt::print("    {} = ERROR: {}\n", vr.language, vr.error);
                continue;
            }
            bool matches = compareResults(result_str, vr.result, cfg.tolerance);
            fmt::print("    {}{}={}\n", matches ? "\xe2\x9c\x93 " : "\xe2\x9c\x97 ", vr.language, vr.result);
        }

        if (isNumericString(result_str) && !drift_details.empty()) {
            for (const auto& vr : results) {
                if (vr.success && !compareResults(result_str, vr.result, cfg.tolerance) &&
                    isNumericString(vr.result)) {
                    double diff = std::abs(std::stod(result_str) - std::stod(vr.result));
                    fmt::print("    Drift: {:.2e} (tolerance: {:.2e})\n", diff, cfg.tolerance);
                    break;
                }
            }
        }
    }

    fmt::print("    Task: {} | Consensus: {}/{}\n\n", task_type, agree_count, total_count);

    // Drift tracking: write event and analyze trend
    {
        std::size_t hash_val = std::hash<std::string>{}(code);
        char hash_buf[16];
        snprintf(hash_buf, sizeof(hash_buf), "%06zx", hash_val & 0xFFFFFF);
        writeDriftEvent(language, task_type, hash_buf, result_str,
            drift_details.empty() ? "" : drift_details[0],
            line, agree_count, total_count, "");
        analyzeDriftTrend(language);
    }

    // Audit logging for soft/hard enforcement
    if (level_str == "soft" || level_str == "hard") {
        fprintf(stderr, "[governance] AUDIT DRIFT: %s block at line %d — %d/%d consensus (%s)\n",
            language.c_str(), line, agree_count, total_count, task_type.c_str());
    }

    // Hard enforcement: block execution
    if (level_str == "hard") {
        std::string details;
        for (const auto& vr : results) {
            if (vr.success) details += fmt::format("  {}={}\n", vr.language, vr.result);
        }
        return fmt::format(
            "Verification HARD violation: Cross-language drift detected at line {}\n"
            "  Task: {}\n"
            "  Results:\n{}"
            "  Consensus: {}/{} (minimum: {})\n\n"
            "  If this threshold seems incorrect, contact the project owner.",
            line, task_type, details, agree_count, total_count, cfg.min_consensus);
    }

    return "";
}

// ============================================================================
// Governance Plugin API (#23): NAAb-based custom governance rules
// ============================================================================

// A plugin file's path relative to the govern.json directory.
std::string GovernanceEngine::resolvePluginPath(const GovernancePlugin& plugin) const {
    namespace fs = std::filesystem;
    if (fs::path(plugin.file_path).is_absolute()) return plugin.file_path;
    return (fs::path(govern_json_dir_) / plugin.file_path).string();
}

// A116: plugin files are read with the run's engine current (main.cpp makes it
// current before the static phase). The module loader's gates judge the
// program -- its lease, its capability manifest, its path policy, its
// function-scope capabilities -- and a plugin file is not the program's: it is
// the operator's governance code, named in govern.json, as a hook or a
// guidance source is. So the reads loadPluginFile() makes are exempted while
// this depth is held on the thread, which is the whole of the plugin's own
// load (its file and what its top level imports: nothing the program wrote
// runs inside it). The program may not write a plugin file (A192,
// isGovernancePluginPath()). Before A116 the exemption was an accident: the
// reads met the tree-walker's idle engine during compile. Without it the reads
// meet the real engine, whose refusals here are HARD -- a lease without
// FS_READ, a manifest that does not list the plugin, a plugin under
// blocked_paths each end the run, compliant or not (observed with the scope
// removed: test_plugin_files.sh PF-02c and PF-03, test_capability_manifest.sh
// MF-22c).
static thread_local int t_plugin_load_depth = 0;
// The engine whose loadPlugins() holds the load scope on this thread: what a
// plugin load reads and looks for is recorded on it (decision 25).
static thread_local GovernanceEngine* t_plugin_loading_engine = nullptr;

bool GovernanceEngine::loadingPluginsOnThisThread() { return t_plugin_load_depth > 0; }

namespace {
std::string canonicalSlashPath(const std::string& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = fs::absolute(fs::path(path), ec);
    if (ec) return "";
    std::string out = fs::weakly_canonical(p, ec).string();
    if (ec) return "";
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}
}  // namespace

void GovernanceEngine::notePluginModuleRead(const std::string& path) {
    GovernanceEngine* e = t_plugin_loading_engine;
    if (!e || t_plugin_load_depth <= 0) return;
    const std::string c = canonicalSlashPath(path);
    if (c.empty()) return;
    std::lock_guard<std::mutex> lock(e->plugin_files_mutex_);
    if (std::find(e->plugin_read_files_.begin(), e->plugin_read_files_.end(), c) ==
        e->plugin_read_files_.end())
        e->plugin_read_files_.push_back(c);
}

void GovernanceEngine::notePluginLookupCandidate(const std::string& path) {
    GovernanceEngine* e = t_plugin_loading_engine;
    if (!e || t_plugin_load_depth <= 0) return;
    const std::string c = canonicalSlashPath(path);
    if (c.empty()) return;
    std::lock_guard<std::mutex> lock(e->plugin_files_mutex_);
    if (std::find(e->plugin_lookup_paths_.begin(), e->plugin_lookup_paths_.end(), c) ==
        e->plugin_lookup_paths_.end())
        e->plugin_lookup_paths_.push_back(c);
}

std::vector<std::string> GovernanceEngine::pluginLoadFailures() const {
    std::lock_guard<std::mutex> lock(plugin_files_mutex_);
    return plugin_load_failures_;
}

void GovernanceEngine::loadPlugins() {
    if (plugins_loaded_.exchange(true)) return;

    auto* interp = interpreter::g_current_interpreter;
    if (!interp) {
        fprintf(stderr, "[governance] Warning: No interpreter available for plugin loading\n");
        return;
    }

    namespace fs = std::filesystem;
    // Read-only: which files are loaded is engine state, so this no longer
    // writes the published rules mid-run, and a reload -- which replaces them
    // -- no longer forgets what is loaded (A37).
    // Held, not borrowed: loading runs the plugin file, and a polyglot block
    // in it may reload the config under this loop.
    const auto rp = getRulesPtr();
    for (const auto& plugin : rp->governance_plugins) {
        if (plugin.rules.empty()) continue;

        const fs::path plugin_path = resolvePluginPath(plugin);
        {
            std::lock_guard<std::mutex> lock(plugin_files_mutex_);
            if (loaded_plugin_files_.count(plugin_path.string())) continue;  // loaded before a reload
        }

        // Decision 26 (A192(b)): a plugin that cannot be loaded is recorded,
        // so a run under enforce refuses itself (main.cpp) and a rule of it
        // reached later counts as failed (checkPluginRules()). It used to be
        // skipped with this warning and its rules did not run (9e4db45e).
        auto recordFailure = [&](const std::string& reason) {
            std::lock_guard<std::mutex> lock(plugin_files_mutex_);
            const std::string entry = plugin_path.string() + ": " + reason;
            if (std::find(plugin_load_failures_.begin(), plugin_load_failures_.end(), entry) ==
                plugin_load_failures_.end())
                plugin_load_failures_.push_back(entry);
        };
        if (!fs::exists(plugin_path)) {
            fprintf(stderr, "[governance] Warning: Plugin file not found: %s\n",
                    plugin_path.string().c_str());
            recordFailure("not found");
            continue;
        }

        try {
            {
                struct PluginLoadScope {
                    GovernanceEngine* saved;
                    explicit PluginLoadScope(GovernanceEngine* e) : saved(t_plugin_loading_engine) {
                        ++t_plugin_load_depth;
                        t_plugin_loading_engine = e;
                    }
                    ~PluginLoadScope() { --t_plugin_load_depth; t_plugin_loading_engine = saved; }
                } scope(this);
                interp->loadPluginFile(plugin_path.string());
            }
            std::lock_guard<std::mutex> lock(plugin_files_mutex_);
            loaded_plugin_files_.insert(plugin_path.string());
        } catch (const governance::GovernanceHardError&) {
            throw;
        } catch (const std::exception& e) {
            fprintf(stderr, "[governance] Warning: Failed to load plugin %s: %s\n",
                    plugin_path.string().c_str(), e.what());
            recordFailure(e.what());
        }
    }
}

std::string GovernanceEngine::checkPluginRules(
    const std::string& trigger,
    const std::unordered_map<std::string, interpreter::NaabVal>& context,
    int line) {

    // Re-entrancy guard: prevent infinite recursion if plugin code triggers governance
    if (in_plugin_check_) return "";

    // No plugins configured — fast path
    if (rules().governance_plugins.empty()) return "";

    // Lazy-load plugins on first call
    if (!plugins_loaded_) loadPlugins();

    auto* interp = interpreter::g_current_interpreter;
    if (!interp) return "";

    // Scope guard for re-entrancy flag
    struct PluginGuard {
        bool& flag;
        PluginGuard(bool& f) : flag(f) { flag = true; }
        ~PluginGuard() { flag = false; }
    } guard(in_plugin_check_);

    // Decision 26 (A192(b), Bundle 19): a rule that renders no verdict -- its
    // plugin did not load, its function is missing, it threw, or it returned
    // something other than a dict with "pass" -- counts as FAILED at the
    // rule's own level. Each used to be skipped with a warning, so a broken
    // rule read as a rule that passed. Audit and off still only record it, as
    // enforce() does for every failure there; a plugin that did not load is
    // skipped outside enforce, as before (its warning stands).
    const bool enforcing = rules().mode == GovernanceMode::ENFORCE;
    auto noVerdict = [&](const GovernancePluginRule& rule, const std::string& why) -> std::string {
        return enforce("governance_plugins." + rule.id, rule.level,
            formatError(rule.level,
                fmt::format("Plugin rule '{}' gave no verdict: {}", rule.id, why),
                line > 0 ? fmt::format("line {}", line) : "",
                "governance_plugins[\"" + rule.id + "\"]",
                "A plugin rule that cannot decide is counted as failed, not passed.\n"
                "The operator fixes the plugin; the program cannot.", "", ""));
    };
    for (const auto& plugin : rules().governance_plugins) {
        bool loaded = false;
        {
            std::lock_guard<std::mutex> lock(plugin_files_mutex_);
            loaded = loaded_plugin_files_.count(resolvePluginPath(plugin)) > 0;
        }
        if (!loaded) {
            if (!enforcing) continue;
            for (const auto& rule : plugin.rules) {
                if (!rule.enabled || rule.trigger != trigger) continue;
                std::string err = noVerdict(rule, "its plugin file could not be loaded");
                if (!err.empty()) return err;
            }
            continue;
        }

        for (const auto& rule : plugin.rules) {
            if (!rule.enabled) continue;
            if (rule.trigger != trigger) continue;

            // Language filter
            if (!rule.languages.empty()) {
                auto lang_it = context.find("language");
                if (lang_it != context.end()) {
                    std::string lang;
                    auto lang_val = lang_it->second;
                    if (lang_val.isString()) lang = lang_val.asString();
                    bool matches = false;
                    for (const auto& l : rule.languages) {
                        if (l == lang) { matches = true; break; }
                    }
                    if (!matches) continue;
                }
            }

            // Look up function in global env
            interpreter::NaabVal fn;
            try {
                fn = interp->getGlobalEnv()->get(rule.function_name);
                if (fn.isNull()) {
                    if (warned_plugin_rules_.find(rule.function_name) == warned_plugin_rules_.end()) {
                        fprintf(stderr, "[governance] Warning: Plugin function '%s' not found (rule %s)\n",
                                rule.function_name.c_str(), rule.id.c_str());
                        warned_plugin_rules_.insert(rule.function_name);
                    }
                    std::string err = noVerdict(rule, "its function '" + rule.function_name + "' is not defined");
                    if (!err.empty()) return err;
                    continue;
                }
            } catch (...) {
                if (warned_plugin_rules_.find(rule.function_name) == warned_plugin_rules_.end()) {
                    fprintf(stderr, "[governance] Warning: Plugin function '%s' not found (rule %s)\n",
                            rule.function_name.c_str(), rule.id.c_str());
                    warned_plugin_rules_.insert(rule.function_name);
                }
                std::string err = noVerdict(rule, "its function '" + rule.function_name + "' is not defined");
                if (!err.empty()) return err;
                continue;
            }

            // Build context dict as NaabVal
            std::unordered_map<std::string, interpreter::NaabVal> ctx_map;
            for (const auto& [key, val] : context) {
                ctx_map[key] = val;
            }
            auto ctx_val = interpreter::NaabVal::makeDict(std::move(ctx_map));

            // Call the plugin function
            interpreter::NaabVal result;
            try {
                result = interp->callFunction(fn, {ctx_val});
            } catch (const governance::GovernanceHardError&) {
                throw;
            } catch (const std::exception& e) {
                fprintf(stderr, "[governance] Plugin rule '%s' threw: %s\n",
                        rule.id.c_str(), e.what());
                std::string err = noVerdict(rule, "it threw an error");
                if (!err.empty()) return err;
                continue;
            }

            // Parse result — must be a dict with "pass" key
            if (!result.isDict()) {
                if (warned_plugin_rules_.find(rule.id + ".result") == warned_plugin_rules_.end()) {
                    fprintf(stderr, "[governance] Warning: Plugin rule '%s' returned %s (expected dict with 'pass' key)\n",
                            rule.id.c_str(), result.getTypeName().c_str());
                    warned_plugin_rules_.insert(rule.id + ".result");
                }
                std::string err = noVerdict(rule, "it returned " + result.getTypeName() + ", not a dict with \"pass\"");
                if (!err.empty()) return err;
                continue;
            }

            // Extract "pass" field
            auto& result_dict = result.asDict();
            bool passed = true;
            bool has_pass = false;
            for (const auto& [k, v] : result_dict) {
                if (k == "pass") {
                    has_pass = true;
                    if (v.isBool()) passed = v.asBool();
                    else if (v.isNull()) passed = false;
                    break;
                }
            }

            if (!has_pass) {
                if (warned_plugin_rules_.find(rule.id + ".pass") == warned_plugin_rules_.end()) {
                    fprintf(stderr, "[governance] Warning: Plugin rule '%s' returned dict without 'pass' key\n",
                            rule.id.c_str());
                    warned_plugin_rules_.insert(rule.id + ".pass");
                }
                std::string err = noVerdict(rule, "it returned a dict without \"pass\"");
                if (!err.empty()) return err;
                continue;
            }

            std::string rule_path = "governance_plugins." + rule.id;

            if (passed) {
                recordPass(rule_path, rule.level);
                continue;
            }

            // Failed — build error message from plugin result + rule defaults
            std::string msg = rule.message;
            std::string help = rule.help;
            std::string good_ex = rule.good_example;
            std::string bad_ex = rule.bad_example;

            // Plugin can override any of these
            for (const auto& [k, v] : result_dict) {
                if (k == "message" && v.isString()) msg = v.asString();
                else if (k == "help" && v.isString()) help = v.asString();
                else if (k == "good_example" && v.isString()) good_ex = v.asString();
                else if (k == "bad_example" && v.isString()) bad_ex = v.asString();
            }

            if (msg.empty()) {
                msg = fmt::format("Plugin rule '{}' violated", rule.id);
            }

            std::string err = enforce(rule_path, rule.level,
                formatError(rule.level, msg,
                    line > 0 ? fmt::format("line {}", line) : "",
                    "governance_plugins[\"" + rule.id + "\"]",
                    help, bad_ex, good_ex));
            if (!err.empty()) return err;
        }
    }

    return "";
}

// Bundle 20: the run history's events, sealed on the telemetry file the
// caller holds (writeTelemetry(): the file lock is held, so the anchor's
// offset is this line's). HISTORY_SUBJECT once per sighting; HISTORY_CARRY
// whenever what is remembered changed, then the anchor names it.
long long GovernanceEngine::writeHistoryLocked(FILE* fp, const std::string& timestamp,
                                               const std::vector<CheckResult>& results,
                                               const std::function<FILE*()>& open) const {
    namespace fs = std::filesystem;
    if ((!fp && !open) || state_dir_.empty()) return 0;
    const auto& te = rules().telemetry_output.tamper_evidence;
    long long written = 0;
    // Bundle 22 PR 3: the private log (memory without telemetry) is sealed
    // against its own tail, always, with the chain's hash; it touches no
    // telemetry chain state and forwards nothing to the webhook.
    const bool priv = !history_private_log_.empty();
    auto seal = [&](nlohmann::json& ev) -> std::pair<long long, std::string> {
        std::unique_lock<std::mutex> hlock(telemetry_hash_mutex_, std::defer_lock);
        std::string h;
        if (priv) {
            if (!fp) fp = open ? open() : nullptr;   // the log made at its first line
            if (!fp) return {-1, ""};
            hlock.lock();
            fflush(fp);
            std::string prev = readLastChainedHash(history_private_log_);
            if (prev.empty()) prev = te.chain_genesis;
            ev["prev_hash"] = prev;
            h = computeHash(naab::text::dumpEvidence(ev), te);
            ev["hash"] = h;
            fseek(fp, 0, SEEK_END);
            const long long offset = static_cast<long long>(ftell(fp));
            const std::string line = naab::text::dumpEvidence(ev) + "\n";
            if (checkedWrite(fp, line, telemetry_write_failures_)) ++written;
            fflush(fp);
            return {offset, h};
        }
        if (te.enabled) {
            hlock.lock();
            ev["prev_hash"] = chainPrevLocked(fp);
            last_telemetry_hash_ = computeHash(naab::text::dumpEvidence(ev), te);
            ev["hash"] = last_telemetry_hash_;
            h = last_telemetry_hash_;
            chained_events_this_run_++;
        }
        fflush(fp);
        fseek(fp, 0, SEEK_END);
        const long long offset = static_cast<long long>(ftell(fp));
        const std::string line = naab::text::dumpEvidence(ev) + "\n";
        if (checkedWrite(fp, line, telemetry_write_failures_)) ++written;
        fflush(fp);
        forwardTelemetry(naab::text::dumpEvidence(ev));
        return {offset, h};
    };

    std::error_code path_ec;
    const fs::path cache = fs::path(state_dir_) / ".naab_cache";
    const std::string tpath = priv ? history_private_log_
                                   : fs::absolute(rules().telemetry_output.output_file, path_ec)
                                         .lexically_normal().string();
    const std::string anchor_path = !history_anchor_path_.empty()
                                        ? history_anchor_path_
                                        : (cache / "history.anchor.json").string();

    // Two runs at once: each read the history when it started, so the later
    // carry would drop what the other run refused. Under the telemetry file's
    // lock (held here), a carry another run wrote since this one started is
    // read, verified, and merged in. The anchor is read first (one small
    // file); the carry only when it names a run this one has not merged.
    naab::history::RunHistory other;
    {
        std::string anchor_run;
        std::ifstream ain(anchor_path, std::ios::binary);
        if (ain) {
            std::stringstream ss; ss << ain.rdbuf();
            const std::string a = ss.str();
            auto aj = a.size() < 4096 ? nlohmann::json::parse(a, nullptr, false) : nlohmann::json();
            if (aj.is_object() && aj.contains("run_id") && aj["run_id"].is_string())
                anchor_run = aj["run_id"].get<std::string>();
        }
        bool fresh;
        {
            std::lock_guard<std::mutex> lk(history_mutex_);
            fresh = !anchor_run.empty() && anchor_run != run_id_ &&
                    !(run_history_ && run_history_->carry_run == anchor_run) &&
                    history_merged_runs_.insert(anchor_run).second;
        }
        if (fresh) {
            other = naab::history::readRunHistory(
                tpath, anchor_path, [this, te](const std::string& d) { return computeHash(d, te); },
                /*judge_guidance=*/false);
        }
    }

    std::vector<naab::history::Remembered> carry;
    std::vector<naab::history::Repair> repaired;
    std::vector<std::pair<std::string, naab::history::Remembered>> sightings;
    std::vector<naab::history::Sighting> moved;
    std::string carry_text;
    std::vector<naab::history::Repair> repairs_out;
    std::vector<naab::guidance::SectionTally> tallies;
    std::vector<std::string> judged;
    std::map<std::string, naab::history::ShownEntry> shown_out;
    {
        std::lock_guard<std::mutex> lk(history_mutex_);
        historyOutcome(results, carry, repaired, sightings);
        moved = history_seen_in_module_;
        if (!other.carry_run.empty()) history_other_ = other;
        repairs_out = repaired;
        if (run_history_)
            for (const auto& r : run_history_->repairs) {
                if (repairs_out.size() >= naab::history::kMaxRepairs) break;
                repairs_out.push_back(r);
            }
        if (!history_other_.carry_run.empty())
            naab::history::mergeConcurrent(history_other_, run_id_, carry, repairs_out);
        // Guidance efficacy totals: what this run judged at its start, merged
        // with a concurrent run's (per section, the larger count; both read
        // the same earlier runs).
        if (run_history_) tallies = run_history_->tallies;
        if (!history_other_.carry_run.empty())
            naab::guidance::mergeTallies(tallies, history_other_.tallies);
        // A208: the deliveries those totals hold, so the next run judges none twice.
        if (run_history_) judged = run_history_->judged;
        if (!history_other_.carry_run.empty()) naab::history::mergeJudged(judged, history_other_.judged);
        // Bundle 22 PR 3 (items 1 and 2): what refusals of each rule showed,
        // so the next refusal shows only what is new. Each entry ages by one
        // run unless its rule refused in this one; an episode ends when the
        // rule is repaired with no refusal of it left remembered, or after
        // kShownForgetRuns idle runs.
        if (run_history_) shown_out = run_history_->shown;
        if (!history_other_.carry_run.empty()) naab::history::mergeShown(shown_out, history_other_.shown);
        std::set<std::string> refused_now;
        for (const auto& r : results)
            if (!r.passed && dispositionOf(r) == "refused") refused_now.insert(r.rule_name);
        for (auto& [rule, e] : shown_out) e.idle = refused_now.count(rule) ? 0 : e.idle + 1;
        for (const auto& [rule, items] : history_shown_run_) {
            auto& e = shown_out[rule];
            e.idle = 0;
            for (const auto& i : items)
                if (std::find(e.items.begin(), e.items.end(), i) == e.items.end()) e.items.push_back(i);
        }
        {
            std::set<std::string> still, fixed;
            for (const auto& c : carry) still.insert(c.rule);
            for (const auto& r : repaired) fixed.insert(r.rule);
            for (auto it = shown_out.begin(); it != shown_out.end();) {
                const bool ended = it->second.idle > naab::history::kShownForgetRuns ||
                                   (fixed.count(it->first) && !still.count(it->first));
                it = ended ? shown_out.erase(it) : std::next(it);
            }
        }
        carry_text = naab::history::carryEntriesJson(carry) + "|" +
                     naab::history::carryRepairsJson(repairs_out) + "|" +
                     naab::history::carryTalliesJson(tallies) + "|" +
                     naab::history::carryShownJson(shown_out) + "|" +
                     naab::history::judgedChangeKey(judged);
    }

    auto once = [&](const std::string& k) {
        std::lock_guard<std::mutex> lk(history_mutex_);
        return history_events_written_.insert(k).second;
    };
    for (const auto& [kind, m] : sightings) {
        if (!once(kind + '\x1f' + m.rule + '\x1f' + m.file + '\x1f' + m.function)) continue;
        nlohmann::json ev = {{"run_id", run_id_}, {"event_type", "HISTORY_SUBJECT"},
                             {"timestamp", timestamp}, {"kind", kind}, {"rule", m.rule},
                             {"level", m.level}, {"file", m.file}, {"function", m.function},
                             {"origin_run", m.origin_run}, {"origin_hash", m.origin_hash},
                             {"config_fingerprint", config_fingerprint_}};
        // PR 3: a must_produce pass whose change inserted a golden case's
        // input and expected value as literals says which case (a fact only).
        if (kind == "passed" && naab::history::mustProduceRule(m.rule)) {
            std::lock_guard<std::mutex> lk(history_mutex_);
            auto g = history_golden_case_.find(m.rule + '\x1f' + m.file + '\x1f' + m.function);
            if (g != history_golden_case_.end()) ev["golden_case"] = g->second;
        }
        seal(ev);
    }
    for (const auto& sg : moved) {
        if (!once("seen_in_module\x1f" + sg.origin.rule + '\x1f' + sg.file + '\x1f' + sg.function)) continue;
        nlohmann::json ev = {{"run_id", run_id_}, {"event_type", "HISTORY_SUBJECT"},
                             {"timestamp", timestamp}, {"kind", "seen_in_module"},
                             {"rule", sg.origin.rule}, {"level", sg.origin.level},
                             {"file", sg.file}, {"function", sg.function},
                             {"origin_file", sg.origin.file}, {"origin_function", sg.origin.function},
                             {"origin_run", sg.origin.origin_run}, {"origin_hash", sg.origin.origin_hash},
                             {"config_fingerprint", config_fingerprint_}};
        seal(ev);
    }

    bool changed;
    {
        std::lock_guard<std::mutex> lk(history_mutex_);
        changed = carry_text != history_last_carry_;
        if (changed) history_last_carry_ = carry_text;
        history_repairs_this_run_ = repaired;
    }
    if (!changed) return written;
    nlohmann::json ev = {{"run_id", run_id_}, {"event_type", "HISTORY_CARRY"},
                         {"timestamp", timestamp},
                         {"fpv", naab::history::kFingerprintVersion},
                         {"entries", nlohmann::json::parse(naab::history::carryEntriesJson(carry))},
                         {"repairs", nlohmann::json::parse(naab::history::carryRepairsJson(repairs_out))},
                         // Bundle 20 PR 4: where this run's lines begin (the
                         // next run judges its guidance deliveries from here)
                         // and the per-section efficacy totals.
                         {"from_offset", history_from_offset_},
                         {"guidance", nlohmann::json::parse(naab::history::carryTalliesJson(tallies))},
                         // A208: the deliveries the totals hold (run|delivery id).
                         {"judged", judged},
                         // Bundle 22 PR 3: what each rule's refusals showed.
                         {"shown", nlohmann::json::parse(naab::history::carryShownJson(shown_out))}};
    const auto [offset, h] = seal(ev);
    if (h.empty() || offset < 0) return written;
    std::error_code ec;
    fs::create_directories(cache, ec);
    naab::runtime::writeFileAtomically(anchor_path,
                                       naab::history::anchorJson(tpath, offset, h, run_id_), ec);
    return written;
}

// Bundle 22 PR 3: the private log's writer. The same writer, under the same
// cross-process lock a telemetry file takes (two runs at once merge their
// carries under it), on .naab_cache/history.jsonl instead of the telemetry file.
void GovernanceEngine::writePrivateHistory(const std::string& timestamp,
                                           const std::vector<CheckResult>& results) const {
    if (history_private_log_.empty()) return;
    auto fp_deleter = [](FILE* f) {
        fflush(f);   // the sealed lines reach the file before the lock goes (A164)
        unlockEvidenceFile(f);
        fclose(f);
    };
    // .naab_cache/ and the log are created here, never at load
    // (loadRunHistory()), and only for a line to seal: a project with nothing
    // to remember gets no .naab_cache/, which the F2 integrity block reads as
    // the sign of a governed project. An existing log is opened and locked
    // first, so two runs merge their carries under its lock; two FIRST runs of
    // a project at once can lose a carry (memory lost, never wrong).
    namespace fs = std::filesystem;
    std::unique_ptr<FILE, decltype(fp_deleter)> fp(nullptr, fp_deleter);
    auto openLog = [&]() -> FILE* {
        if (fp) return fp.get();
        std::error_code ec;
        fs::create_directories(fs::path(history_private_log_).parent_path(), ec);
        FILE* f = fopen(history_private_log_.c_str(), "a");
        if (!f) {
            // Memory lost, never the run; said once.
            static std::atomic<bool> said{false};
            if (!said.exchange(true))
                fprintf(stderr, "[governance] History: not kept -- .naab_cache/history.jsonl could "
                                "not be written, so this run's refusals are not remembered\n");
            return nullptr;
        }
        lockEvidenceFile(f);
        fp.reset(f);
        return f;
    };
    std::error_code ec;
    if (fs::exists(history_private_log_, ec) && !openLog()) return;
    writeHistoryLocked(fp.get(), timestamp, results, openLog);
}

} // namespace governance
} // namespace naab
