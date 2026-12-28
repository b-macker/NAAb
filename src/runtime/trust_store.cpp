#include "naab/trust_store.h"
#include "naab/crypto_utils.h"
#include <nlohmann/json.hpp>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <cstdio>
#include <ctime>
#include <mutex>
#ifndef _WIN32
#  include <sys/stat.h>
#  include <pwd.h>
#  include <unistd.h>
#  include <cerrno>
#  include <cstring>
#endif

namespace naab {
namespace security {

// Backward-compatible file lookup: try exact fingerprint, then old 16-char suffix
// Needed because fingerprints expanded from 16 to 32 hex chars
static std::string findFileByFingerprint(const std::string& store,
                                          const std::string& fp,
                                          const std::string& suffix) {
    // Try exact match first (works for both new 32-char and old 16-char)
    std::string exact = store + "/" + fp + suffix;
    if (std::filesystem::exists(exact)) return exact;

    // If fp is 32 chars, try matching the last 16 chars (old format)
    if (fp.size() == 32) {
        std::string old_fp = fp.substr(16);
        std::string old_path = store + "/" + old_fp + suffix;
        if (std::filesystem::exists(old_path)) return old_path;
    }
    return "";  // Not found
}

// The system key store (A332, X4). HOME and NAAB_TRUST_STORE_DIR belong to
// whoever starts the process, so they cannot say which keys an operator trusts:
// pointed at an empty directory a tampered, signed govern.json ran with a
// warning, and pointed at one holding a planted key it ran, re-signed, with
// none (both observed). Only root can write under /etc, and no variable names
// this path.
static const char* const kSystemStore = "/etc/naab/trusted-keys";

namespace detail {
SystemStoreState inspectSystemStore(const std::string& store, unsigned owner,
                                    std::string& problem) {
    problem.clear();
#ifdef _WIN32
    (void)store; (void)owner;
    return SystemStoreState::Absent;
#else
    auto bad = [&problem](const std::string& path, const std::string& why) {
        problem = path + " " + why;
        return SystemStoreState::Unusable;
    };
    // Its parent too: whoever can write there can rename the store away.
    const std::string parent = std::filesystem::path(store).parent_path().string();
    for (const std::string& dir : {parent, store}) {
        struct stat st;
        if (lstat(dir.c_str(), &st) != 0) {
            if (errno == ENOENT || errno == ENOTDIR) return SystemStoreState::Absent;
            return bad(dir, std::string("cannot be read: ") + std::strerror(errno));
        }
        if (!S_ISDIR(st.st_mode)) return bad(dir, "is not a directory (a link is not followed)");
        if (st.st_uid != owner) return bad(dir, "is not owned by root");
        if (st.st_mode & (S_IWGRP | S_IWOTH)) return bad(dir, "can be written by users other than root");
    }
    std::error_code ec;
    std::filesystem::directory_iterator it(store, ec), end;
    if (ec) return bad(store, "cannot be read: " + ec.message());
    bool any = false;
    for (; it != end; it.increment(ec)) {
        const std::string path = it->path().string();
        const std::string name = it->path().filename().string();
        const bool key = it->path().extension() == ".pub";
        const bool meta = name.size() > 10 && name.compare(name.size() - 10, 10, ".meta.json") == 0;
        if (!key && !meta) continue;
        struct stat st;
        if (lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
            return bad(path, "is not a regular file");
        if (st.st_uid != owner) return bad(path, "is not owned by root");
        if (st.st_mode & (S_IWGRP | S_IWOTH)) return bad(path, "can be written by users other than root");
        any = any || key;
    }
    // A failed step ends the iteration, so the loop never sees its error.
    if (ec) return bad(store, "cannot be read: " + ec.message());
    return any ? SystemStoreState::Active : SystemStoreState::Absent;
#endif
}
}  // namespace detail

std::string TrustStore::systemStorePath() { return kSystemStore; }

std::string TrustStore::systemStoreProblem() {
    std::string problem;
    detail::inspectSystemStore(kSystemStore, 0, problem);
    return problem;
}

// The user's store as the environment names it.
static std::string userStoreFromEnvironment() {
    // Allow test isolation via explicit override (not in LLM-facing docs)
    const char* override_dir = std::getenv("NAAB_TRUST_STORE_DIR");
    if (override_dir && *override_dir) return std::string(override_dir);

    const char* home = std::getenv("HOME");
#ifdef _WIN32
    if (!home || !*home) home = std::getenv("USERPROFILE");
#else
    if (!home || !*home) {
        if (struct passwd* pw = ::getpwuid(::getuid())) {
            if (pw->pw_dir && pw->pw_dir[0]) home = pw->pw_dir;
        }
    }
#endif
    // Never fall back to world-writable /tmp (Finding 8): another local user
    // could plant a key in /tmp/.naab/trusted-keys. With no home, only the
    // system store (/etc/naab/trusted-keys) is consulted.
    if (!home || !*home) {
        return "";
    }
    return std::string(home) + "/.naab/trusted-keys";
}

// Written once, before the program (and any thread it starts) runs.
static std::string g_pinned_store;
static std::atomic<bool> g_store_pinned{false};

void TrustStore::pinStorePath() {
    static std::once_flag once;
    std::call_once(once, []() {
        const std::string found = userStoreFromEnvironment();
        if (found.empty()) {
            g_pinned_store.clear();
        } else {
            std::error_code ec;
            const auto abs = std::filesystem::absolute(found, ec);
            g_pinned_store = ec ? found : abs.lexically_normal().string();
        }
        g_store_pinned.store(true, std::memory_order_release);
    });
}

std::string TrustStore::getStorePath() {
    // A system store that holds a key is the ONLY store: adding the user's keys
    // to it would let a redirected HOME bring its own. One that exists but
    // cannot be trusted is named by systemStoreProblem(), which every signature
    // check asks first and refuses on -- never a reason to use the user's.
    std::string problem;
    if (detail::inspectSystemStore(kSystemStore, 0, problem) != detail::SystemStoreState::Absent)
        return kSystemStore;
    if (g_store_pinned.load(std::memory_order_acquire)) return g_pinned_store;
    return userStoreFromEnvironment();
}

bool TrustStore::hasKeys() {
    std::string store = getStorePath();
    if (store.empty()) return false;
    std::error_code ec;
    if (!std::filesystem::is_directory(store, ec)) return false;

    for (const auto& entry : std::filesystem::directory_iterator(store, ec)) {
        if (ec) break;
        if (entry.path().extension() == ".pub" && entry.is_regular_file(ec)) {
            return true;
        }
    }
    return false;
}

std::vector<std::pair<std::string, std::string>> TrustStore::loadKeys() {
    std::vector<std::pair<std::string, std::string>> keys;
    std::string store = getStorePath();
    if (store.empty()) return keys;
    std::error_code ec;
    if (!std::filesystem::is_directory(store, ec)) return keys;

    for (const auto& entry : std::filesystem::directory_iterator(store, ec)) {
        if (ec) break;
        if (entry.path().extension() != ".pub" || !entry.is_regular_file(ec)) continue;

        // Skip default.pub (it's a copy of another key, avoid duplicate verification)
        if (entry.path().filename() == "default.pub") continue;

        // Size cap: Ed25519 PEM public keys are ~120 bytes; reject > 8KB
        auto fsize = entry.file_size(ec);
        if (ec || fsize > 8192) {
            fprintf(stderr, "[trust-store] WARNING: Key file too large or unreadable, skipping: %s\n",
                    entry.path().string().c_str());
            continue;
        }

        std::ifstream ifs(entry.path());
        if (!ifs.is_open()) {
            fprintf(stderr, "[trust-store] WARNING: Cannot read key file: %s\n",
                    entry.path().string().c_str());
            continue;
        }
        std::string pem((std::istreambuf_iterator<char>(ifs)),
                         std::istreambuf_iterator<char>());
        ifs.close();

        std::string fp = CryptoUtils::ed25519Fingerprint(pem);
        if (fp.empty()) {
            fprintf(stderr, "[trust-store] WARNING: Invalid key file (not Ed25519 PEM): %s\n",
                    entry.path().string().c_str());
            continue;
        }

        // Skip expired/revoked keys
        KeyMetadata meta = loadKeyMetadata(fp);
        if (isKeyExpired(meta)) {
            fprintf(stderr, "[trust-store] WARNING: Skipping expired key: %s\n", fp.c_str());
            continue;
        }
        if (meta.revoked) {
            fprintf(stderr, "[trust-store] WARNING: Skipping revoked key: %s (%s)\n",
                    fp.c_str(), meta.revoked_reason.c_str());
            continue;
        }

        keys.emplace_back(fp, pem);
    }
    return keys;
}

std::vector<std::pair<std::string, std::string>> TrustStore::loadKeysFor(const std::string& purpose) {
    std::vector<std::pair<std::string, std::string>> keys;
    for (auto& [fp, pem] : loadKeys()) {
        if (keyAllows(loadKeyMetadata(fp), purpose)) keys.emplace_back(fp, pem);
    }
    return keys;
}

bool TrustStore::keyAllows(const KeyMetadata& meta, const std::string& purpose) {
    if (meta.purposes.empty()) return purpose == "policy";
    for (const auto& p : meta.purposes) {
        if (p == purpose) return true;
    }
    return false;
}

bool TrustStore::installKey(const std::string& public_key_pem,
                            const std::vector<std::string>& purposes) {
    if (!installKey(public_key_pem)) return false;
    std::string fp = CryptoUtils::ed25519Fingerprint(public_key_pem);
    KeyMetadata meta = loadKeyMetadata(fp);
    meta.purposes = purposes;
    return saveKeyMetadata(fp, meta);
}

bool TrustStore::installKey(const std::string& public_key_pem) {
    // Reject private keys — only public keys belong in the trust store
    if (public_key_pem.find("PRIVATE KEY") != std::string::npos) {
        fprintf(stderr, "[trust-store] Error: This is a private key — only public keys can be installed.\n"
                        "  Private keys should be kept secret and never placed in the trust store.\n");
        return false;
    }
    // Validate it's a real Ed25519 public key
    std::string fp = CryptoUtils::ed25519Fingerprint(public_key_pem);
    if (fp.empty()) {
        fprintf(stderr, "[trust-store] Error: Invalid Ed25519 public key PEM\n");
        return false;
    }

    std::string store = getStorePath();
    std::error_code ec;
    std::filesystem::create_directories(store, ec);
    if (ec) {
        fprintf(stderr, "[trust-store] Error: Cannot create trust store at %s: %s\n",
                store.c_str(), ec.message().c_str());
        return false;
    }

    // Set directory permissions to 0755 (POSIX only)
#ifndef _WIN32
    chmod(store.c_str(), 0755);
#endif

    // Migrate old 16-char fingerprint files to new 32-char format
    if (fp.size() == 32) {
        std::string old_fp = fp.substr(16);
        std::string old_key = store + "/" + old_fp + ".pub";
        std::string old_meta = store + "/" + old_fp + ".meta.json";
        std::string new_key = store + "/" + fp + ".pub";
        std::string new_meta = store + "/" + fp + ".meta.json";
        std::error_code rename_ec;
        if (std::filesystem::exists(old_key, ec) && !std::filesystem::exists(new_key, ec)) {
            std::filesystem::rename(old_key, new_key, rename_ec);
        }
        if (std::filesystem::exists(old_meta, ec) && !std::filesystem::exists(new_meta, ec)) {
            std::filesystem::rename(old_meta, new_meta, rename_ec);
        }
    }

    // Write <fingerprint>.pub
    std::string key_path = store + "/" + fp + ".pub";
    std::ofstream ofs(key_path);
    if (!ofs.is_open()) {
        fprintf(stderr, "[trust-store] Error: Cannot write key file: %s\n", key_path.c_str());
        return false;
    }
    ofs << public_key_pem;
    ofs.close();
#ifndef _WIN32
    chmod(key_path.c_str(), 0644);
#endif

    // Stamp key metadata (created_at) if no metadata exists yet
    KeyMetadata existing_meta = loadKeyMetadata(fp);
    if (existing_meta.created_at == 0) {
        KeyMetadata meta;
        meta.fingerprint = fp;
        meta.created_at = static_cast<int64_t>(std::time(nullptr));
        saveKeyMetadata(fp, meta);
    }

    // Create default.pub if it doesn't exist (first key installed)
    std::string default_path = store + "/default.pub";
    if (!std::filesystem::exists(default_path, ec)) {
        std::ofstream dfs(default_path);
        if (dfs.is_open()) {
            dfs << public_key_pem;
            dfs.close();
#ifndef _WIN32
            chmod(default_path.c_str(), 0644);
#endif
        }
    }

    return true;
}

std::vector<std::string> TrustStore::listKeyFingerprints() {
    std::vector<std::string> fingerprints;
    auto keys = loadKeys();
    for (const auto& [fp, pem] : keys) {
        fingerprints.push_back(fp);
    }
    return fingerprints;
}

// ============================================================================
// Key Metadata (Authority Decay)
// ============================================================================

KeyMetadata TrustStore::loadKeyMetadata(const std::string& fingerprint) {
    KeyMetadata meta;
    meta.fingerprint = fingerprint;
    std::string meta_path = findFileByFingerprint(getStorePath(), fingerprint, ".meta.json");
    if (meta_path.empty()) return meta;  // No metadata file — backward compat
    std::ifstream ifs(meta_path);
    if (!ifs.is_open()) return meta;

    try {
        nlohmann::json j = nlohmann::json::parse(ifs);
        if (j.contains("fingerprint") && j["fingerprint"].is_string()) meta.fingerprint = j["fingerprint"].get<std::string>();
        if (j.contains("label") && j["label"].is_string()) meta.label = j["label"].get<std::string>();
        if (j.contains("created_at")) meta.created_at = j["created_at"].get<int64_t>();
        if (j.contains("expires_at")) meta.expires_at = j["expires_at"].get<int64_t>();
        if (j.contains("revoked")) meta.revoked = j["revoked"].get<bool>();
        if (j.contains("revoked_reason") && j["revoked_reason"].is_string()) meta.revoked_reason = j["revoked_reason"].get<std::string>();
        if (j.contains("revoked_at")) meta.revoked_at = j["revoked_at"].get<int64_t>();
        if (j.contains("purposes")) {
            // A purposes entry that is not a list of strings trusts the key
            // for nothing, so a hand edit cannot widen it to the legacy
            // default.
            bool ok = j["purposes"].is_array();
            if (ok) {
                for (const auto& p : j["purposes"]) {
                    if (!p.is_string()) { ok = false; break; }
                    meta.purposes.push_back(p.get<std::string>());
                }
            }
            if (!ok) {
                fprintf(stderr, "[trust-store] WARNING: key %s has an unreadable purpose list; "
                                "it is trusted for nothing until reinstalled\n", fingerprint.c_str());
                meta.purposes = {"(unreadable)"};
            }
        }
    } catch (const std::exception& e) {
        fprintf(stderr, "[trust-store] WARNING: Invalid metadata for key %s: %s\n",
                fingerprint.c_str(), e.what());
    }
    return meta;
}

bool TrustStore::saveKeyMetadata(const std::string& fingerprint, const KeyMetadata& meta) {
    std::string store = getStorePath();
    std::error_code ec;
    std::filesystem::create_directories(store, ec);
    if (ec) return false;

    nlohmann::json j;
    j["fingerprint"] = meta.fingerprint.empty() ? fingerprint : meta.fingerprint;
    j["label"] = meta.label;
    j["created_at"] = meta.created_at;
    j["expires_at"] = meta.expires_at;
    j["revoked"] = meta.revoked;
    j["revoked_reason"] = meta.revoked_reason;
    j["revoked_at"] = meta.revoked_at;
    if (!meta.purposes.empty()) j["purposes"] = meta.purposes;

    std::string meta_path = store + "/" + fingerprint + ".meta.json";
    std::ofstream ofs(meta_path);
    if (!ofs.is_open()) {
        fprintf(stderr, "[trust-store] Error: Cannot write metadata: %s\n", meta_path.c_str());
        return false;
    }
    ofs << j.dump(2) << "\n";
    ofs.close();
#ifndef _WIN32
    chmod(meta_path.c_str(), 0644);
#endif
    return true;
}

std::vector<KeyMetadata> TrustStore::loadKeysWithMetadata() {
    std::vector<KeyMetadata> result;
    auto keys = loadKeys();
    for (const auto& [fp, pem] : keys) {
        result.push_back(loadKeyMetadata(fp));
    }
    return result;
}

bool TrustStore::isKeyExpired(const KeyMetadata& meta) {
    return meta.expires_at > 0 && std::time(nullptr) > meta.expires_at;
}

bool TrustStore::isKeyRevoked(const std::string& fingerprint) {
    KeyMetadata meta = loadKeyMetadata(fingerprint);
    return meta.revoked;
}

bool TrustStore::revokeKey(const std::string& fingerprint, const std::string& reason) {
    // Verify key exists (backward-compat: try old 16-char fingerprint too)
    std::string key_path = findFileByFingerprint(getStorePath(), fingerprint, ".pub");
    if (key_path.empty()) {
        fprintf(stderr, "[trust-store] Error: Key not found: %s\n", fingerprint.c_str());
        return false;
    }

    KeyMetadata meta = loadKeyMetadata(fingerprint);
    meta.fingerprint = fingerprint;
    meta.revoked = true;
    meta.revoked_reason = reason;
    meta.revoked_at = static_cast<int64_t>(std::time(nullptr));
    return saveKeyMetadata(fingerprint, meta);
}

} // namespace security
} // namespace naab
