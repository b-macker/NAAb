#include "naab/utc_time.h"
#include "naab/audit_logger.h"
#include "naab/governance.h"
#include "naab/paths.h"
#include "naab/project_files.h"
#include "naab/tamper_evident_logger.h"
#include <chrono>
#include <cstdio>
#include <iomanip>
#include <sstream>
#include <ctime>
#include <filesystem>

namespace naab {
namespace security {

// Static member initialization
std::string AuditLogger::log_file_path_ = "";
size_t AuditLogger::max_file_size_ = 10 * 1024 * 1024;  // 10 MB default
bool AuditLogger::enabled_ = true;
std::mutex AuditLogger::mutex_;
std::ofstream AuditLogger::log_stream_;

// Phase 1 Item 8: Tamper-evident logging
bool AuditLogger::tamper_evidence_enabled_ = false;
std::unique_ptr<TamperEvidenceLogger> AuditLogger::tamper_logger_ = nullptr;

void AuditLogger::log(AuditEvent event, const std::string& details) {
    logWithMetadata(event, details, {});
}

void AuditLogger::logWithMetadata(AuditEvent event, const std::string& details,
                                   const std::map<std::string, std::string>& metadata) {
    if (!enabled_) {
        return;
    }

    // Phase 1 Item 8: Route to tamper-evident logger if enabled
    if (tamper_evidence_enabled_ && tamper_logger_) {
        tamper_logger_->logEvent(event, details, metadata);
        return;  // Tamper-evident logger handles everything
    }

    // Standard (non-tamper-evident) logging
    AuditLogEntry entry;
    entry.timestamp = getCurrentTimestamp();
    entry.event = event;
    entry.details = details;
    entry.metadata = metadata;

    std::string json = formatLogEntry(entry);
    writeLogEntry(json);
}

void AuditLogger::logBlockLoad(const std::string& block_id, const std::string& hash) {
    std::map<std::string, std::string> metadata;
    metadata["block_id"] = block_id;
    metadata["hash"] = hash;
    logWithMetadata(AuditEvent::BLOCK_LOAD, "Block loaded successfully", metadata);
}

void AuditLogger::logBlockExecute(const std::string& block_id, const std::string& language) {
    std::map<std::string, std::string> metadata;
    metadata["block_id"] = block_id;
    metadata["language"] = language;
    logWithMetadata(AuditEvent::BLOCK_EXECUTE, "Block executed", metadata);
}

void AuditLogger::logSecurityViolation(const std::string& reason) {
    log(AuditEvent::SECURITY_VIOLATION, reason);
}

void AuditLogger::logTimeout(const std::string& operation, unsigned int timeout_seconds) {
    std::map<std::string, std::string> metadata;
    metadata["operation"] = operation;
    metadata["timeout_seconds"] = std::to_string(timeout_seconds);
    logWithMetadata(AuditEvent::TIMEOUT, "Operation timed out", metadata);
}

void AuditLogger::logInvalidPath(const std::string& path, const std::string& reason) {
    std::map<std::string, std::string> metadata;
    metadata["path"] = path;
    metadata["reason"] = reason;
    logWithMetadata(AuditEvent::INVALID_PATH, "Invalid path detected", metadata);
}

void AuditLogger::logHashMismatch(const std::string& block_id, const std::string& expected,
                                   const std::string& actual) {
    std::map<std::string, std::string> metadata;
    metadata["block_id"] = block_id;
    metadata["expected_hash"] = expected;
    metadata["actual_hash"] = actual;
    logWithMetadata(AuditEvent::HASH_MISMATCH, "Code integrity check failed", metadata);
}

void AuditLogger::setLogFile(const std::string& filepath) {
    std::lock_guard<std::mutex> lock(mutex_);
    log_file_path_ = filepath;

    // Close existing stream if open
    if (log_stream_.is_open()) {
        log_stream_.close();
    }
}

void AuditLogger::setMaxFileSize(size_t max_size_bytes) {
    max_file_size_ = max_size_bytes;
}

void AuditLogger::setEnabled(bool enabled) {
    enabled_ = enabled;
}

void AuditLogger::flush() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (log_stream_.is_open()) {
        log_stream_.flush();
    }
}

std::string AuditLogger::getCurrentTimestamp() {
    auto now = std::chrono::system_clock::now();
    auto time_t_now = std::chrono::system_clock::to_time_t(now);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        now.time_since_epoch()) % 1000;

    std::ostringstream oss;
    const std::tm utc_now = naab::utcTime(time_t_now);  // gmtime() is not thread-safe
    oss << std::put_time(&utc_now, "%Y-%m-%dT%H:%M:%S");
    oss << '.' << std::setfill('0') << std::setw(3) << ms.count() << 'Z';

    return oss.str();
}

std::string AuditLogger::eventToString(AuditEvent event) {
    switch (event) {
        case AuditEvent::BLOCK_LOAD:
            return "BLOCK_LOAD";
        case AuditEvent::BLOCK_EXECUTE:
            return "BLOCK_EXECUTE";
        case AuditEvent::SECURITY_VIOLATION:
            return "SECURITY_VIOLATION";
        case AuditEvent::TIMEOUT:
            return "TIMEOUT";
        case AuditEvent::INVALID_PATH:
            return "INVALID_PATH";
        case AuditEvent::INVALID_BLOCK_ID:
            return "INVALID_BLOCK_ID";
        case AuditEvent::HASH_MISMATCH:
            return "HASH_MISMATCH";
        case AuditEvent::PERMISSION_DENIED:
            return "PERMISSION_DENIED";
        default:
            return "UNKNOWN";
    }
}

static std::string escapeAuditJson(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
                break;
        }
    }
    return out;
}

std::string AuditLogger::formatLogEntry(const AuditLogEntry& entry) {
    // Simple JSON formatting (avoiding dependency on nlohmann/json for now)
    std::ostringstream oss;
    oss << "{";
    oss << "\"timestamp\":\"" << escapeAuditJson(entry.timestamp) << "\",";
    oss << "\"event\":\"" << eventToString(entry.event) << "\",";
    oss << "\"details\":\"" << escapeAuditJson(entry.details) << "\"";

    if (!entry.metadata.empty()) {
        oss << ",\"metadata\":{";
        bool first = true;
        for (const auto& [key, value] : entry.metadata) {
            if (!first) oss << ",";
            oss << "\"" << escapeAuditJson(key) << "\":\"" << escapeAuditJson(value) << "\"";
            first = false;
        }
        oss << "}";
    }

    oss << "}";
    return oss.str();
}

void AuditLogger::writeLogEntry(const std::string& json) {
    std::lock_guard<std::mutex> lock(mutex_);

    // F-NEW-05 / A376: a bundled app writes nothing to $HOME, and a run whose
    // governance forbids writes must not create ~/.naab/logs/security.log on a
    // sandbox refusal unless an explicit log_file_path_ was configured.
    if (naab::project::inApp() && log_file_path_.empty()) {
        return;
    }

    // Determine log file path
    std::string log_path = log_file_path_;
    if (log_path.empty()) {
        auto* gov = naab::governance::GovernanceEngine::getCurrent();
        if (gov && gov->isActive()) {
            const std::string& fs_mode = gov->getRules().capabilities.filesystem.mode;
            if (fs_mode == "read" || fs_mode == "none") {
                return;
            }
        }
        const std::string home = naab::paths::home();
        if (home.empty()) {
            return;
        }
        // Default to ~/.naab/logs/security.log
        log_path = home + "/.naab/logs/security.log";
    }

    // Create directory if it doesn't exist
    std::filesystem::path log_fs_path(log_path);
    if (log_fs_path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(log_fs_path.parent_path(), ec);
    }

    // Check if rotation is needed
    checkRotation();

    // Open stream if not already open
    if (!log_stream_.is_open()) {
        log_stream_.open(log_path, std::ios::app);
    }

    // Write log entry
    if (log_stream_.is_open()) {
        log_stream_ << json << std::endl;
        log_stream_.flush();
    }
}

void AuditLogger::checkRotation() {
    if (log_file_path_.empty() || !log_stream_.is_open()) {
        return;
    }

    // Get current file size
    log_stream_.flush();
    std::error_code ec;
    auto file_size = std::filesystem::file_size(log_file_path_, ec);
    if (!ec && file_size >= max_file_size_) {
        rotateLog();
    }
}

void AuditLogger::rotateLog() {
    log_stream_.close();

    // Rotate: file.log -> file.log.1, file.log.1 -> file.log.2, etc.
    // Keep up to 5 rotated files
    std::error_code ec;
    for (int i = 4; i >= 1; i--) {
        std::string old_file = log_file_path_ + "." + std::to_string(i);
        std::string new_file = log_file_path_ + "." + std::to_string(i + 1);

        if (std::filesystem::exists(old_file, ec)) {
            std::filesystem::rename(old_file, new_file, ec);
        }
    }

    // Move current log to .1
    std::string rotated = log_file_path_ + ".1";
    std::filesystem::rename(log_file_path_, rotated, ec);

    // Stream will be reopened on next write
}

// Phase 1 Item 8: Tamper-evident logging methods
void AuditLogger::setTamperEvidence(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);

    tamper_evidence_enabled_ = enabled;

    if (enabled && !tamper_logger_) {
        // Initialize tamper-evident logger
        std::string log_path = log_file_path_;
        if (log_path.empty()) {
            // Same for the TAMPER-EVIDENT log -- the one whose whole value is
            // being findable and intact after the fact.
            log_path = naab::paths::home() +
                       "/.naab/logs/security_tamper_evident.log";
        } else {
            // Use separate file for tamper-evident logs
            log_path += ".tamper_evident";
        }

        tamper_logger_ = std::make_unique<TamperEvidenceLogger>(log_path);
    } else if (!enabled && tamper_logger_) {
        // Flush and reset
        tamper_logger_->flush();
        tamper_logger_.reset();
    }
}

void AuditLogger::enableHMAC(const std::string& secret_key) {
    std::lock_guard<std::mutex> lock(mutex_);

    if (!tamper_logger_) {
        // Auto-enable tamper-evidence if HMAC is requested
        setTamperEvidence(true);
    }

    if (tamper_logger_) {
        tamper_logger_->enableHMAC(secret_key);
    }
}

void AuditLogger::disableHMAC() {
    std::lock_guard<std::mutex> lock(mutex_);

    if (tamper_logger_) {
        tamper_logger_->disableHMAC();
    }
}

bool AuditLogger::isTamperEvidenceEnabled() {
    std::lock_guard<std::mutex> lock(mutex_);
    return tamper_evidence_enabled_;
}

} // namespace security
} // namespace naab
