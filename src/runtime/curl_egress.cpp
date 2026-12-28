// Shared libcurl egress settings -- see include/naab/curl_egress.h.

#include "naab/curl_egress.h"
#include "naab/governance.h"
#include "naab/net_proxy_snapshot.h"
#include "naab/project_files.h"

#include <openssl/ssl.h>
#include <cstring>
#include <filesystem>
#include <system_error>

#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <sys/socket.h>
#endif

namespace naab {
namespace net {

namespace {

bool shouldIgnoreOperatorProxy() {
    auto* gov = naab::governance::GovernanceEngine::getCurrent();
    return gov && gov->isActive() && gov->getRules().capabilities.network.ignore_operator_proxy;
}

bool shouldBlockTlsKeylog() {
    if (naab::project::inApp()) return true;
    auto* gov = naab::governance::GovernanceEngine::getCurrent();
    if (gov && gov->isActive()) {
        const std::string& mode = gov->getRules().capabilities.filesystem.mode;
        if (mode == "read" || mode == "none") return true;
    }
    return false;
}

CURLcode disableKeylogSslCtx(CURL* /*curl*/, void* ssl_ctx, void* /*userptr*/) {
    if (ssl_ctx) {
        SSL_CTX_set_keylog_callback(static_cast<SSL_CTX*>(ssl_ctx), nullptr);
    }
    return CURLE_OK;
}

void applyKeylogGuard(CURL* curl) {
    if (shouldBlockTlsKeylog()) {
        curl_easy_setopt(curl, CURLOPT_SSL_CTX_FUNCTION, disableKeylogSslCtx);
        curl_easy_setopt(curl, CURLOPT_SSL_CTX_DATA, nullptr);
    }
}

} // namespace

std::string applySnapshotProxy(CURL* curl, const std::string& url) {
    if (shouldIgnoreOperatorProxy()) {
        curl_easy_setopt(curl, CURLOPT_PROXY, "");
        curl_easy_setopt(curl, CURLOPT_NOPROXY, "*");
        return "";
    }
    const ProxyCaSnapshot& px = proxyCaSnapshot();
    std::string proxy = proxyForUrl(px, url);
    curl_easy_setopt(curl, CURLOPT_PROXY, proxy.c_str());   // "" = direct
    // ALWAYS set, even to "": libcurl reads no_proxy / NO_PROXY from the live
    // environment whenever CURLOPT_NOPROXY is unset -- even with CURLOPT_PROXY
    // set explicitly -- so a program's env.set("no_proxy", "*") took an agent
    // call and http.get off the operator's proxy (measured; EO-06).
    curl_easy_setopt(curl, CURLOPT_NOPROXY, px.no_proxy.c_str());
    return proxy;
}

void applySnapshotCa(CURL* curl) {
    applyKeylogGuard(curl);
    if (shouldIgnoreOperatorProxy()) {
        applySystemCa(curl);
        return;
    }
    const std::string ca = caInfoFromSnapshot(proxyCaSnapshot());
    if (!ca.empty()) {
        curl_easy_setopt(curl, CURLOPT_CAINFO, ca.c_str());
        return;
    }
    applySystemCa(curl);
}

#if defined(__linux__)
namespace {
// Whether libcurl was built with a list, or a directory of them, that is there.
bool curlHasItsOwnCa() {
    const curl_version_info_data* v = curl_version_info(CURLVERSION_NOW);
    std::error_code ec;
#if LIBCURL_VERSION_NUM >= 0x074600   // 7.70.0
    if (v && v->age >= CURLVERSION_SEVENTH)
        return (v->cainfo && std::filesystem::exists(v->cainfo, ec)) ||
               (v->capath && std::filesystem::is_directory(v->capath, ec) &&
                !std::filesystem::is_empty(v->capath, ec));
#endif
    return true;   // it cannot say: leave its default alone
}

const char* systemCaList() {
    // F32: a path is used only where the file exists.
    static const char* const kPlaces[] = {
        "/etc/ssl/certs/ca-certificates.crt",                  // Debian, Ubuntu, Arch, Gentoo
        "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",   // Fedora, Red Hat
        "/etc/pki/tls/certs/ca-bundle.crt",                    // older Red Hat
        "/etc/ssl/ca-bundle.pem",                              // openSUSE
        "/etc/ssl/cert.pem",                                   // Alpine
        "/data/data/com.termux/files/usr/etc/tls/cert.pem",    // Termux
    };
    std::error_code ec;
    for (const char* place : kPlaces)
        if (std::filesystem::file_size(place, ec) > 0 && !ec) return place;
    return nullptr;
}
} // namespace
#endif

void applySystemCa([[maybe_unused]] CURL* curl) {
    applyKeylogGuard(curl);
#if defined(__linux__)
    if (curlHasItsOwnCa()) return;
    if (const char* place = systemCaList()) curl_easy_setopt(curl, CURLOPT_CAINFO, place);
#endif
}

std::string curlError(CURLcode rc) {
    std::string text = curl_easy_strerror(rc);
#if defined(__linux__)
    if ((rc == CURLE_PEER_FAILED_VERIFICATION || rc == CURLE_SSL_CACERT_BADFILE) &&
        caInfoFromSnapshot(proxyCaSnapshot()).empty() && !curlHasItsOwnCa() && !systemCaList())
        text += ". This machine has no list of certificate authorities, so no HTTPS address "
                "can be checked: install its ca-certificates package";
#endif
    return text;
}

bool isPrivateIPv4(uint32_t ip) {
    if ((ip >> 24) == 127) return true;                 // 127.0.0.0/8 loopback
    if ((ip >> 24) == 10) return true;                  // 10.0.0.0/8 RFC1918
    if ((ip >> 20) == (172 << 4 | 1)) return true;      // 172.16.0.0/12 RFC1918
    if ((ip >> 16) == (192 << 8 | 168)) return true;    // 192.168.0.0/16 RFC1918
    if ((ip >> 16) == (169 << 8 | 254)) return true;    // 169.254.0.0/16 link-local
    if ((ip >> 24) == 0) return true;                   // 0.0.0.0/8 "this" network
    return false;
}

bool isPrivateIPv6(const unsigned char a[16]) {
    static const unsigned char loopback[16] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1};
    if (std::memcmp(a, loopback, 16) == 0) return true;
    static const unsigned char unspec[16] = {0};
    if (std::memcmp(a, unspec, 16) == 0) return true;
    if (a[0] == 0xfe && (a[1] & 0xc0) == 0x80) return true;    // fe80::/10
    if ((a[0] & 0xfe) == 0xfc) return true;                    // fc00::/7
    static const unsigned char v4mapped_prefix[12] = {0,0,0,0,0,0,0,0,0,0,0xff,0xff};
    if (std::memcmp(a, v4mapped_prefix, 12) == 0) {
        const uint32_t ip = (static_cast<uint32_t>(a[12]) << 24) | (static_cast<uint32_t>(a[13]) << 16) |
                            (static_cast<uint32_t>(a[14]) << 8) | static_cast<uint32_t>(a[15]);
        return isPrivateIPv4(ip);
    }
    return false;
}

curl_socket_t refusePrivateOpenSocket(void* /*clientp*/, curlsocktype purpose,
                                      struct curl_sockaddr* address) {
    if (!address) return CURL_SOCKET_BAD;
    if (purpose == CURLSOCKTYPE_IPCXN) {
        if (address->family == AF_INET) {
            const auto* sin = reinterpret_cast<const struct sockaddr_in*>(&address->addr);
            if (isPrivateIPv4(ntohl(sin->sin_addr.s_addr))) return CURL_SOCKET_BAD;
        } else if (address->family == AF_INET6) {
            const auto* sin6 = reinterpret_cast<const struct sockaddr_in6*>(&address->addr);
            if (isPrivateIPv6(reinterpret_cast<const unsigned char*>(&sin6->sin6_addr))) return CURL_SOCKET_BAD;
        }
    }
    curl_socket_t sock = ::socket(address->family, address->socktype, address->protocol);
    return sock == CURL_SOCKET_BAD ? CURL_SOCKET_BAD : sock;
}

} // namespace net
} // namespace naab
