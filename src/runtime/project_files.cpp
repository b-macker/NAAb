// See include/naab/project_files.h.

#include "naab/project_files.h"

#include "naab/bounded_read.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace naab {
namespace project {

static thread_local ReadOnce::Kept* t_kept = nullptr;

// Set once at start and never changed, so every thread may read it.
static Packed s_app;
static std::string s_root;   // s_app.root with "/" between folders

// A precaution on Windows, where std::filesystem may write "\\" for the "/" NAAb
// wrote: two spellings of one packed file. No path that needs it was found.
static std::string slashes(std::string path) {
#ifdef _WIN32
    std::replace(path.begin(), path.end(), '\\', '/');
#endif
    return path;
}

void runFrom(Packed app) {
    s_app = std::move(app);
    s_root = slashes(s_app.root);
}
bool inApp() { return !s_app.root.empty(); }
const std::string& appFile() { return s_app.root; }
bool appNeedsPython() { return !inApp() || s_app.needs_python; }
bool appNeedsSubprocess() { return !inApp() || s_app.needs_subprocess; }
const PackedSignature& packedSignature() { return s_app.signature; }
std::string packedRules() { return s_app.root + "/" + s_app.rules.at(0); }

bool isPacked(const std::string& name) {
    if (s_root.empty()) return false;
    const std::string path = slashes(name);
    return path.compare(0, s_root.size(), s_root) == 0 &&
           (path.size() == s_root.size() || path[s_root.size()] == '/');
}

// The part of a packed path below the app: "" for the app itself.
static std::string below(const std::string& path) {
    return path.size() <= s_root.size() ? "" : slashes(path.substr(s_root.size() + 1));
}

static const std::string* packedFile(const std::string& path) {
    const auto it = s_app.files.find(below(path));
    return it == s_app.files.end() ? nullptr : &it->second;
}

std::optional<std::string> packedImport(const std::string& folder, const std::string& spec) {
    if (!isPacked(folder)) return std::nullopt;
    const auto it = s_app.imports.find({below(folder), spec});
    if (it == s_app.imports.end()) return std::nullopt;
    return s_app.root + "/" + it->second;
}

std::optional<std::string> packedParentRules(const std::string& folder) {
    for (std::size_t i = 0; i + 1 < s_app.rules.size(); ++i) {
        const std::string& name = s_app.rules[i];
        const auto slash = name.rfind('/');
        if (below(folder) == (slash == std::string::npos ? "" : name.substr(0, slash)))
            return s_app.root + "/" + s_app.rules[i + 1];
    }
    return std::nullopt;
}

ReadOnce::ReadOnce() : outermost_(t_kept == nullptr) {
    if (outermost_) t_kept = &kept_;
}

ReadOnce::~ReadOnce() {
    if (outermost_) t_kept = nullptr;
}

static std::optional<std::string> readFromDisk(const std::string& path, std::size_t max_bytes) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return std::nullopt;
    std::string bytes;
    auto* buf = in.rdbuf();
    // sgetc() first: on a folder it throws "Is a directory", which is the
    // reason a person needs to read.
    if (buf->sgetc() == std::char_traits<char>::eof()) return bytes;
    char chunk[65536];
    while (bytes.size() < max_bytes) {
        const std::size_t want = std::min(sizeof(chunk), max_bytes - bytes.size());
        const std::streamsize got = buf->sgetn(chunk, static_cast<std::streamsize>(want));
        if (got <= 0) break;
        bytes.append(chunk, static_cast<std::size_t>(got));
    }
    return bytes;
}

std::optional<std::string> readBytes(const std::string& path, std::size_t max_bytes) {
    if (isPacked(path)) {
        const std::string* file = packedFile(path);
        if (!file) return std::nullopt;
        return file->substr(0, max_bytes);
    }
    if (!t_kept) return readFromDisk(path, max_bytes);
    const auto key = std::make_pair(path, max_bytes);
    const auto it = t_kept->find(key);
    if (it != t_kept->end()) return it->second;
    return t_kept->emplace(key, readFromDisk(path, max_bytes)).first->second;
}

std::optional<std::string> readText(const std::string& path, std::size_t max_bytes) {
    auto text = readBytes(path, max_bytes);
#ifdef _WIN32
    if (text) {
        std::string lf;
        lf.reserve(text->size());
        for (std::size_t i = 0; i < text->size(); ++i) {
            if ((*text)[i] == '\r' && i + 1 < text->size() && (*text)[i + 1] == '\n') continue;
            lf += (*text)[i];
        }
        text = std::move(lf);
    }
#endif
    return text;
}

std::optional<std::string> readModule(const std::string& path) {
    if (isPacked(path)) return readBytes(path);
    return naab::readFileBounded(path);
}

bool isSigned(const std::string& path) {
    if (isPacked(path)) return !s_app.signature.text.empty();
    std::error_code ec;
    return std::filesystem::exists(path + ".sig", ec);
}

}  // namespace project
}  // namespace naab
