// See include/naab/project_files.h.

#include "naab/project_files.h"

#include "naab/bounded_read.h"
#include "naab/platform.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace naab {
namespace project {

static thread_local ReadOnce::Kept* t_kept = nullptr;

// Set once at start and never changed, so every thread may read it.
static Packed s_app;
static std::string s_root;   // s_app.root with "/" between folders
static std::string s_home;   // the folder it was started in, where its data files stand; no "/" at its end
static std::string s_home_real;   // the same, as platform::realName() has it and the rules compare it
static std::map<std::string, std::string> s_data;   // oneCase(name) -> name in s_app.data

// A precaution on Windows, where std::filesystem may write "\\" for the "/" NAAb
// wrote: two spellings of one packed file. No path that needs it was found.
static std::string slashes(std::string path) {
#ifdef _WIN32
    std::replace(path.begin(), path.end(), '\\', '/');
#endif
    return path;
}

// The usual disk of Windows and of a Mac takes "Data" and "data" for one name, so
// their apps do.
std::string oneCase(std::string name) {
#if defined(_WIN32) || defined(__APPLE__)
    for (char& c : name)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
#endif
    return name;
}

static std::string unended(std::string path) {
    while (!path.empty() && path.back() == '/') path.pop_back();
    return path;
}

void runFrom(Packed app) {
    s_app = std::move(app);
    s_root = slashes(s_app.root);
    std::error_code ec;
    s_home = unended(slashes(std::filesystem::current_path(ec).string()));
    try { s_home_real = unended(platform::realName(s_home)); } catch (const std::exception&) { s_home_real = s_home; }
    if (!ec) for (const auto& [name, bytes] : s_app.data) s_data[oneCase(name)] = name;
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

// `path` below `home`, "" for that folder itself.
static std::optional<std::string> belowHome(const std::filesystem::path& path, const std::string& home) {
    const std::string at = unended(slashes(path.lexically_normal().string()));
    if (oneCase(at) == oneCase(home)) return "";
    if (oneCase(at).compare(0, home.size() + 1, oneCase(home) + "/") != 0) return std::nullopt;
    return at.substr(home.size() + 1);
}

static std::vector<std::string> namesBelow(const std::string& folder) {
    const std::string start = folder.empty() ? "" : folder + "/";
    std::vector<std::string> names;
    for (auto it = s_data.lower_bound(start); it != s_data.end() && it->first.compare(0, start.size(), start) == 0; ++it) {
        const std::string rest = it->second.substr(start.size());
        names.push_back(rest.substr(0, rest.find('/')));
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

static std::optional<PackedName> dataAt(const std::string& name) {
    const std::string key = oneCase(name);
    PackedName out;
    out.path = s_home_real + "/" + name;
    if (const auto it = s_data.find(key); it != s_data.end()) {
        out.is = PackedName::Is::File;
        out.bytes = &s_app.data.at(it->second);
        return out;
    }
    for (const auto& owned : s_app.data_folders) {
        const std::string folder = oneCase(owned);
        if (key != folder && key.compare(0, folder.size() + 1, folder + "/") != 0) continue;
        out.names = namesBelow(key);
        if (!out.names.empty()) out.is = PackedName::Is::Folder;
        return out;
    }
    return std::nullopt;
}

// By the text of the name first, so nothing in the person's folder (a link named
// "data") decides it; then by where it leads there, for a path that comes to the
// folder another way.
std::optional<PackedName> packedData(const std::string& path) {
    if (path.empty() || s_data.empty()) return std::nullopt;
    std::error_code ec;
    const auto full = std::filesystem::absolute(platform::plainPath(path), ec);
    if (ec) return std::nullopt;
    if (const auto name = belowHome(full, s_home)) {
        if (auto found = dataAt(*name)) return found;
    }
    std::string real;
    try { real = platform::realName(path); } catch (const std::exception&) { return std::nullopt; }
    const auto name = belowHome(real, s_home_real);
    return name ? dataAt(*name) : std::nullopt;
}

std::vector<std::string> packedNamesIn(const std::string& folder) {
    if (s_data.empty()) return {};
    std::error_code ec;
    const auto below = belowHome(std::filesystem::absolute(platform::plainPath(folder), ec), s_home);
    return below ? namesBelow(oneCase(*below)) : std::vector<std::string>{};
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
    if (text) text = asText(std::move(*text));
    return text;
}

std::string asText(std::string bytes) {
#ifdef _WIN32
    std::string lf;
    lf.reserve(bytes.size());
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (bytes[i] == '\r' && i + 1 < bytes.size() && bytes[i + 1] == '\n') continue;
        lf += bytes[i];
    }
    return lf;
#else
    return bytes;
#endif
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
