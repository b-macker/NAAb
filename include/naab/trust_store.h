#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <utility>

namespace naab {
namespace security {

// Key metadata — sidecar for Ed25519 public keys (.meta.json)
struct KeyMetadata {
    std::string fingerprint;
    std::string label;
    int64_t created_at = 0;     // unix epoch
    int64_t expires_at = 0;     // 0 = no expiry
    bool revoked = false;
    std::string revoked_reason;
    int64_t revoked_at = 0;
    // What the key is trusted to sign (A298): "policy" (govern.json, its
    // parents, manifests, baselines, and authorizing a new key) and/or
    // "approval" (approval grants). Empty = a key installed before purposes
    // existed, which is a policy key only. Set when the operator installs the
    // key (`--trust-key PATH --purpose ...`), never by a project's govern.json:
    // a key that could sign govern.json could rewrite a list kept there.
    std::vector<std::string> purposes;
};

namespace detail {
// Absent: none, or it holds no key. Active: owned by `owner`, writable by nobody
// else, holds a key. Unusable: it exists and is not that (`problem` says why).
// Split out, with the path and owner as arguments, so a unit test can judge it.
enum class SystemStoreState { Absent, Active, Unusable };
SystemStoreState inspectSystemStore(const std::string& store, unsigned owner,
                                    std::string& problem);
}  // namespace detail

// V-SC-009: External trust store for Ed25519 public keys.
// Located at ~/.naab/trusted-keys/ — outside any project sandbox.
// When keys exist in the trust store, all governance files must be signed.
class TrustStore {
public:
    // The store keys are read from and written to: /etc/naab/trusted-keys when
    // that system store holds a key (Linux, macOS; A332), else
    // ~/.naab/trusted-keys/ (or NAAB_TRUST_STORE_DIR).
    static std::string getStorePath();

    // Settle the user's store as the environment names it NOW, as an absolute
    // path, for the rest of the process (A339). Called once by a process about
    // to run a program, before its first statement: env.set and embedded
    // Python write the real environment, and os.chdir moves a relative path, so
    // a store looked up later is wherever the program says it is. A system
    // store still decides when there is one.
    static void pinStorePath();

    // The system store's path, and why it cannot be trusted ("" when it can, or
    // when there is none). A non-empty answer refuses every signature check.
    static std::string systemStorePath();
    static std::string systemStoreProblem();

    // Check if trust store exists and contains at least one .pub key
    static bool hasKeys();

    // Load all public keys from trust store.
    // Returns vector of {fingerprint, pem_content} pairs.
    // Skips corrupt/unreadable/expired/revoked files with stderr warning.
    static std::vector<std::pair<std::string, std::string>> loadKeys();

    // The keys loadKeys() returns that are trusted for `purpose`
    // ("policy" or "approval"; see KeyMetadata::purposes).
    static std::vector<std::pair<std::string, std::string>> loadKeysFor(const std::string& purpose);

    // Is a key with this metadata trusted for `purpose`?
    static bool keyAllows(const KeyMetadata& meta, const std::string& purpose);

    // Install a public key PEM into the trust store.
    // Writes <fingerprint>.pub and stamps created_at in .meta.json.
    // Creates default.pub copy if first key.
    static bool installKey(const std::string& public_key_pem);
    // The same, recording what the key is trusted to sign (replacing any
    // purposes recorded before).
    static bool installKey(const std::string& public_key_pem,
                           const std::vector<std::string>& purposes);

    // List installed key fingerprints.
    static std::vector<std::string> listKeyFingerprints();

    // --- Key Metadata (Authority Decay) ---

    // Load metadata sidecar for a key. Returns default metadata if file missing.
    static KeyMetadata loadKeyMetadata(const std::string& fingerprint);

    // Save metadata sidecar for a key.
    static bool saveKeyMetadata(const std::string& fingerprint, const KeyMetadata& meta);

    // Load all keys with their metadata.
    static std::vector<KeyMetadata> loadKeysWithMetadata();

    // Check if a key is expired (expires_at > 0 && now > expires_at).
    static bool isKeyExpired(const KeyMetadata& meta);

    // Check if a key is revoked (from .meta.json).
    static bool isKeyRevoked(const std::string& fingerprint);

    // Revoke a key: sets revoked=true, revoked_at=now in .meta.json.
    static bool revokeKey(const std::string& fingerprint, const std::string& reason);
};

} // namespace security
} // namespace naab
