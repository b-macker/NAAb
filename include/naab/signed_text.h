#pragma once

// The form of an Ed25519 signature in NAAb: "ed25519:<base64>:<unix time>". The
// time is signed with the text (text + ":" + time), so it cannot be changed
// afterwards. One made before the time was added has none and covers the text
// alone. The one copy: govern.json and the other signed files use it, and apps.

#include "naab/crypto_utils.h"

#include <cstdint>
#include <optional>
#include <string>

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

}  // namespace security
}  // namespace naab
