// See include/naab/app_image.h.
//
// Added bytes, in order: the contents page (JSON), the signature over it (JSON,
// or nothing), each with its length before it (8 bytes, little endian), then each
// file's bytes in the order the page lists them. The page names every file with
// its size and SHA-256, so the one signature covers the whole app.
//
// They end the file, but on a Mac, where the system's own signature comes after
// them (naab/macho.h).

#include "naab/app_image.h"

#include "naab/atomic_file.h"
#include "naab/bounded_jsonl.h"
#include "naab/crypto_utils.h"
#include "naab/macho.h"
#include "naab/platform.h"
#include "naab/signed_text.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace naab {
namespace app {
namespace {

constexpr int kFormat = 2;
constexpr int kFormatWithData = 3;        // so that a NAAb that knows no data files says "format"
constexpr std::size_t kTag = 16;          // the text that finds the mark
constexpr std::size_t kMarkSize = 64;     // tag, offset, size, SHA-256
constexpr std::size_t kMaxPage = 16ULL * 1024 * 1024;
constexpr std::size_t kMaxSignature = 4096;

// In front of the page in what is signed. The same key signs govern.json and
// other files as they are, so without it an app's page and signature would pass
// as a signed govern.json, one that sets no rule, and the other way round.
constexpr const char* kSignedAs = "The contents page of a NAAb app\n";

// The mark, blank in naab-lang itself. `volatile` because it is filled in after
// compiling: without it the compiler reads the zeros below and removes the check.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((used))
#endif
const volatile unsigned char kMark[kMarkSize] = {
    'N', 'A', 'A', 'b', '-', 'a', 'p', 'p', '-', 'm', 'a', 'r', 'k', 0x01, 0xF7, 0x0A,
};

// The same tag, put together while running: a copy of it in this file's own
// constants would make two in every executable, and build stops at two.
std::string tag() {
    static const unsigned char coded[kTag] = {
        0x14, 0x1B, 0x1B, 0x38, 0x77, 0x3B, 0x2A, 0x2A, 0x77, 0x37, 0x3B, 0x28, 0x31, 0x5B, 0xAD, 0x50,
    };
    volatile unsigned char key = 0x5A;
    std::string t(kTag, '\0');
    for (std::size_t i = 0; i < kTag; ++i) t[i] = static_cast<char>(coded[i] ^ key);
    return t;
}

std::uint64_t number(const std::string& bytes, std::size_t at) {
    std::uint64_t n = 0;
    for (std::size_t i = 8; i-- > 0;) n = (n << 8) | static_cast<unsigned char>(bytes[at + i]);
    return n;
}

std::string eightBytes(std::uint64_t n) {
    std::string b(8, '\0');
    for (auto& byte : b) { byte = static_cast<char>(n & 0xFF); n >>= 8; }
    return b;
}

std::string hashBytes(const std::string& data) {
    const std::string hex = security::CryptoUtils::sha256(data);
    std::string raw;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
        raw += static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16));
    return raw;
}

// Do the bytes from the mark's offset up to `end` match what the mark says? Fewer
// than `align` zeros may follow them.
Opened check(const std::string& file, std::uint64_t end, std::uint64_t align, const std::string& mark) {
    Opened o;
    o.what = Opened::What::Damaged;
    const std::uint64_t offset = number(mark, kTag), size = number(mark, kTag + 8);
    if (offset > end || size > end - offset || end - offset - size >= align ||
        file.find_first_not_of('\0', static_cast<std::size_t>(offset + size)) < end) {
        o.why = "its files are missing or cut short";
        return o;
    }
    const std::string data = file.substr(static_cast<std::size_t>(offset), static_cast<std::size_t>(size));
    if (hashBytes(data) != mark.substr(kTag + 16)) {
        o.why = "its files were changed after it was built";
        return o;
    }
    try {
        o.contents = unpack(data);
    } catch (const std::exception& e) {
        o.why = e.what();
        return o;
    }
    o.what = Opened::What::App;
    return o;
}

// A name inside an app: relative, "/" between folders, no way up, printable.
bool goodName(const std::string& name) {
    if (name.empty() || name.front() == '/' || name.back() == '/') return false;
    std::string part;
    for (std::size_t i = 0; i <= name.size(); ++i) {
        if (i == name.size() || name[i] == '/') {
            if (part.empty() || part == "." || part == "..") return false;
            part.clear();
            continue;
        }
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (c < 0x20 || c == 0x7F) return false;
        part += name[i];
    }
    return true;
}

// openFile(), and when `mine` is given, only for the file that holds that mark.
Opened open(const std::string& path, const std::string* mine);

}  // namespace

std::string pack(const Contents& c, const std::string& private_key_pem) {
    nlohmann::json page;
    page["format"] = c.data.empty() ? kFormat : kFormatWithData;
    page["naab"] = c.naab_version;
    page["naab_sha256"] = c.naab_sha256;
    page["program"] = c.program;
    page["rules"] = c.rules;
    page["files"] = nlohmann::json::array();
    page["imports"] = nlohmann::json::array();
    std::string bytes;
    const auto add = [&](const char* list, const std::map<std::string, std::string>& files) {
        for (const auto& [name, text] : files) {
            page[list].push_back({{"name", name}, {"size", text.size()},
                                  {"sha256", security::CryptoUtils::sha256(text)}});
            bytes += text;
        }
    };
    add("files", c.files);
    if (!c.data.empty()) {
        add("data", c.data);
        page["data_folders"] = c.data_folders;
    }
    for (const auto& [from, name] : c.imports)
        page["imports"].push_back({from.first, from.second, name});
    const std::string head = page.dump();
    std::string seal;
    if (!private_key_pem.empty()) {
        const std::string signature =
            security::signText(kSignedAs + head, private_key_pem, static_cast<std::int64_t>(std::time(nullptr)));
        if (signature.empty()) throw std::runtime_error("the signing key is not an Ed25519 private key");
        seal = nlohmann::json{{"signature", signature},
                              {"key", security::CryptoUtils::ed25519PublicFromPrivate(private_key_pem)}}.dump();
    }
    return eightBytes(head.size()) + head + eightBytes(seal.size()) + seal + bytes;
}

Contents unpack(const std::string& data) {
    const auto bad = [](const std::string& what) {
        return std::runtime_error("its contents page is not one this NAAb can read (" + what + ")");
    };
    if (data.size() < 8) throw bad("too short");
    const std::uint64_t head = number(data, 0);
    if (head > kMaxPage || head > data.size() - 8) throw bad("its length");
    const std::string text = data.substr(8, static_cast<std::size_t>(head));
    if (!evidence::jsonNestingWithin(text, 8)) throw bad("nesting");
    Contents c;
    try {
        const auto page = nlohmann::json::parse(text);
        const int format = page.at("format").get<int>();
        if (format != kFormat && format != kFormatWithData) throw bad("format " + std::to_string(format));
        c.naab_version = page.at("naab").get<std::string>();
        c.naab_sha256 = page.at("naab_sha256").get<std::string>();
        c.program = page.at("program").get<std::string>();
        c.rules = page.at("rules").get<std::vector<std::string>>();
        std::size_t at = 8 + static_cast<std::size_t>(head);
        if (data.size() - at < 8) throw bad("too short");
        const std::uint64_t seal = number(data, at);
        at += 8;
        if (seal > kMaxSignature || seal > data.size() - at) throw bad("its signature's length");
        if (seal > 0) {
            const auto s = nlohmann::json::parse(data.substr(at, static_cast<std::size_t>(seal)));
            at += static_cast<std::size_t>(seal);
            c.signature = s.at("signature").get<std::string>();
            c.signer = s.at("key").get<std::string>();
            c.signed_text = kSignedAs + text;
            const auto signature = security::parseTextSignature(c.signature);
            if (!signature || !security::signatureHolds(c.signed_text, *signature, c.signer))
                throw std::runtime_error("it was changed after it was signed");
        }
        const auto take = [&](const char* list, std::map<std::string, std::string>& files) {
            for (const auto& f : page.at(list)) {
                const auto name = f.at("name").get<std::string>();
                const auto size = f.at("size").get<std::uint64_t>();
                if (!goodName(name)) throw bad("a file's name");
                if (size > data.size() - at) throw bad("a file's size");
                std::string file = data.substr(at, static_cast<std::size_t>(size));
                at += static_cast<std::size_t>(size);
                if (security::CryptoUtils::sha256(file) != f.at("sha256").get<std::string>())
                    throw bad("a file's SHA-256");
                if (!files.emplace(name, std::move(file)).second) throw bad("two files of one name");
            }
        };
        take("files", c.files);
        if (format == kFormatWithData) {
            take("data", c.data);
            c.data_folders = page.at("data_folders").get<std::vector<std::string>>();
            for (const auto& f : c.data_folders) if (!goodName(f)) throw bad("a folder's name");
        }
        if (at != data.size()) throw bad("bytes no file claims");
        for (const auto& i : page.at("imports")) {
            const auto name = i.at(2).get<std::string>();
            if (!c.files.count(name)) throw bad("an import leads nowhere");
            c.imports[{i.at(0).get<std::string>(), i.at(1).get<std::string>()}] = name;
        }
    } catch (const nlohmann::json::exception&) {
        throw bad("not the expected JSON");
    }
    if (!c.files.count(c.program)) throw bad("no program");
    if (c.rules.empty()) throw bad("no rules");
    for (const auto& r : c.rules)
        if (!c.files.count(r)) throw bad("a rules file is missing");
    return c;
}

Opened openSelf() {
    Opened o;
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
    std::string mark(kMarkSize, '\0');
    for (std::size_t i = 0; i < kMarkSize; ++i) mark[i] = static_cast<char>(kMark[i]);
    if (mark.find_first_not_of('\0', kTag) == std::string::npos) return o;
    // This much is known already: whatever is wrong with the file, it is an app.
    // On Linux this name is the file that was started, whatever has its path now.
    // Windows and macOS have no such name, and let the file of a running program be
    // moved and another put there: the mark in memory says whose files belong to it.
#ifndef __linux__
    const std::string self = platform::executablePath();
#else
    const std::string self = "/proc/self/exe";
#endif
    if (!self.empty()) o = open(self, &mark);
    if (o.what == Opened::What::NotAnApp) {
        o.what = Opened::What::Damaged;
        o.why = self.empty() ? "it cannot find its own file. Move it to a folder with a plainer name"
                             : "it cannot read its own file";
    }
#endif
    return o;
}

Opened openFile(const std::string& path) { return open(path, nullptr); }

namespace {

Opened open(const std::string& path, const std::string* mine) {
    Opened o;
    std::error_code ec;
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in.is_open() || std::filesystem::is_directory(path, ec)) {
        o.why = "it cannot be read";
        return o;
    }
    const auto size = static_cast<std::uint64_t>(in.tellg());
    std::string bytes(static_cast<std::size_t>(size), '\0');
    in.seekg(0);
    in.read(&bytes[0], static_cast<std::streamsize>(size));
    if (static_cast<std::uint64_t>(in.gcount()) != size) {
        o.why = "it cannot be read";
        return o;
    }
    // The first one: the files are added after the executable, and a program
    // may hold the same text.
    const std::size_t at = bytes.find(tag());
    if (at == std::string::npos || size - at < kMarkSize) {
        o.why = "it was not made by naab-lang build";
        return o;
    }
    const std::string mark = bytes.substr(at, kMarkSize);
    const bool marked = mark.find_first_not_of('\0', kTag) != std::string::npos;
    const auto mac = macho::layoutOf(bytes);
    const std::uint64_t end = mac ? mac->signature : size;
    if (!marked) {
        o.why = "it is NAAb itself, with nothing added";
        bytes.resize(static_cast<std::size_t>(end));
    } else if (mine && mark != *mine) {
        o.what = Opened::What::Damaged;
        o.why = "another file was put in its place while it started";
        return o;
    } else if (macho::isProgram(bytes) && !(mac && mac->names_end == mac->signature)) {
        o.what = Opened::What::Damaged;
        o.why = "its files, or the Mac's signature after them, are missing or cut short";
        return o;
    } else {
        o = check(bytes, end, mac ? macho::kSignatureAlign : 1, mark);
        bytes.resize(static_cast<std::size_t>(std::min<std::uint64_t>(number(mark, kTag), size)));
    }
    if (mac && bytes.size() >= mac->entries_end) macho::blankSizes(bytes, *mac);
    if (bytes.size() >= at + kMarkSize) std::memset(&bytes[at + kTag], 0, kMarkSize - kTag);
    o.engine_sha256 = security::CryptoUtils::sha256(bytes);
    if (o.what == Opened::What::App && o.engine_sha256 != o.contents.naab_sha256) {
        o.what = Opened::What::Damaged;
        o.why = "the NAAb inside is not the one it was built with";
    }
    return o;
}

}  // namespace

bool write(const std::string& naab_lang, const std::string& data, const std::string& out,
           std::string& error) {
    std::string exe;
    {
        std::ifstream in(naab_lang, std::ios::binary);
        exe.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    const std::string t = tag();
    const std::size_t at = exe.find(t);
    if (at == std::string::npos || exe.find(t, at + 1) != std::string::npos ||
        exe.size() - at < kMarkSize) {
        error = "this naab-lang cannot be made into an app: its mark was not found exactly once";
        return false;
    }
    const auto mac = macho::layoutOf(exe);
    if (macho::isProgram(exe) && !mac) {
        error = "this naab-lang cannot be made into an app: it is not signed, as every program for Apple's chips is";
        return false;
    }
    if (mac) exe.resize(mac->signature);
    const std::string mark = eightBytes(exe.size()) + eightBytes(data.size()) + hashBytes(data);
    exe.replace(at + kTag, mark.size(), mark);
    exe = mac ? macho::withData(std::move(exe), *mac, data) : exe + data;
    if (exe.empty()) {
        error = "it would be larger than 4 GB, which a Mac cannot start";
        return false;
    }
    std::error_code ec;
    if (!runtime::writeFileAtomically(out, exe, ec, std::chrono::seconds(5))) {
        error = "cannot write " + out + ": " + ec.message();
        return false;
    }
#ifndef _WIN32
    const mode_t mask = ::umask(0);
    ::umask(mask);
    if (::chmod(out.c_str(), 0777 & ~mask) != 0) {
        error = "cannot make " + out + " executable";
        return false;
    }
#endif
    return true;
}

}  // namespace app
}  // namespace naab
