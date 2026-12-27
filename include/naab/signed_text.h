#pragma once

// The form of an Ed25519 signature in NAAb: "ed25519:<base64>:<unix time>". The
// time is signed with the text (text + ":" + time), so it cannot be changed
// afterwards. One made before the time was added has none and covers the text
// alone. The one copy: govern.json and the other signed files use it, and apps.

#include "naab/crypto_utils.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace naab {
namespace security {

struct TextSignature {
    std::string base64;
    std::int64_t signed_at = 0;   // 0: it carries no time, or one that does not parse
};

inline constexpr const char* kEd25519Prefix = "ed25519:";

// nullopt for anything that is not an Ed25519 signature, such as an HMAC one.
inline std::optional<TextSignature> parseTextSignature(const std::string& stored) {
    const std::string prefix = kEd25519Prefix;
    if (stored.rfind(prefix, 0) != 0) return std::nullopt;
    TextSignature s;
    s.base64 = stored.substr(prefix.size());
    const auto colon = s.base64.find(':');
    if (colon != std::string::npos) {
        try {
            s.signed_at = std::stoll(s.base64.substr(colon + 1));
        } catch (...) {
            // Not a time: judged as a signature without one, which does not hold.
        }
        s.base64.resize(colon);
    }
    return s;
}

// "" when `private_pem` is not an Ed25519 private key.
inline std::string signText(const std::string& text, const std::string& private_pem, std::int64_t now) {
    const std::string time = std::to_string(now);
    const std::string base64 = CryptoUtils::ed25519Sign(text + ":" + time, private_pem);
    return base64.empty() ? "" : kEd25519Prefix + base64 + ":" + time;
}

inline bool signatureHolds(const std::string& text, const TextSignature& s, const std::string& public_pem) {
    return CryptoUtils::ed25519Verify(s.signed_at > 0 ? text + ":" + std::to_string(s.signed_at) : text,
                                      s.base64, public_pem);
}

// Which kind of file is signed. One key signs them all, and one kind must not
// pass for another: a project's own signed drift baseline, copied over its
// govern.json, loaded as signed rules with no rule in it (A380).
enum class SignedKind { Rules, DriftBaseline, CapabilityManifest };

// The texts a signature of a file of this kind may cover: the first is the one
// NAAb signs. Rules are signed as they are, so every NAAb can check them. The
// other kinds start with a line that says what they are; no JSON file starts
// that way, so their signature holds for no rules file. A signature made before
// that line was added covers the file alone and still holds for its own kind:
// the readers refuse a file of the wrong shape (refuseSignedAsAnotherKind() in
// governance_config.cpp for rules; a baseline must hold "files").
inline std::vector<std::string> signedTexts(SignedKind kind, const std::string& content) {
    switch (kind) {
        case SignedKind::Rules: break;
        case SignedKind::DriftBaseline: return {"A NAAb drift baseline\n" + content, content};
        case SignedKind::CapabilityManifest: return {"A NAAb capability manifest\n" + content, content};
    }
    return {content};
}

inline bool signatureHolds(SignedKind kind, const std::string& content, const TextSignature& s,
                           const std::string& public_pem) {
    for (const auto& text : signedTexts(kind, content))
        if (signatureHolds(text, s, public_pem)) return true;
    return false;
}

}  // namespace security
}  // namespace naab
