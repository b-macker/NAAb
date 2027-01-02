//
// NAAb Platform Abstraction — POSIX implementation (Phase 7.3)
// Targets: Linux, macOS, Android/Termux, other POSIX-compliant systems.
//
// Windows implementation lives in platform_win32.cpp (not yet written).
// The CMakeLists.txt selects the correct source based on the platform.
//

#include "naab/platform.h"

#include <algorithm>
#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <chrono>

#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <fcntl.h>
#include <limits.h>

#ifdef __APPLE__
#  include <mach-o/dyld.h>
#endif

namespace naab {
namespace platform {

// ============================================================================
// Environment variables
// ============================================================================

std::optional<std::string> getenv(const std::string& name) {
    const char* val = ::getenv(name.c_str());
    if (!val) return std::nullopt;
    return std::string(val);
}

bool setenv(const std::string& name, const std::string& value, bool overwrite) {
    return ::setenv(name.c_str(), value.c_str(), overwrite ? 1 : 0) == 0;
}

bool unsetenv(const std::string& name) {
    return ::unsetenv(name.c_str()) == 0;
}

// ============================================================================
// Process
// ============================================================================

int getpid() {
    return static_cast<int>(::getpid());
}

void sleep_ms(uint32_t ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// ============================================================================
// Filesystem helpers
// ============================================================================

std::string realpath(const std::string& path) {
    char resolved[PATH_MAX];
    if (::realpath(path.c_str(), resolved) == nullptr) return "";
    return std::string(resolved);
}

static std::string inSmallLetters(std::string s) {   // the 26 of English
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return s;
}

#ifdef __APPLE__
// On the usual Mac disk "a" and "A" are one name. realpath() gives a file's name
// as the disk has it; the part of a path that is not there yet has none, and is
// put in small letters here (the 26 of English; a disk that tells them apart is
// left alone).
static std::string foldWhatIsNotThere(const std::filesystem::path& real) {
    std::error_code ec;
    std::filesystem::path there = real;
    std::string rest;
    while (there.has_relative_path() && !std::filesystem::exists(std::filesystem::symlink_status(there, ec))) {
        rest = "/" + there.filename().string() + rest;
        there = there.parent_path();
    }
    if (rest.empty() || ::pathconf(there.c_str(), _PC_CASE_SENSITIVE) != 0) return real.string();
    return (there == there.root_path() ? "" : there.string()) + inSmallLetters(rest);
}
#else
// On Linux some folders take "a" and "A" for one name too: a USB stick (FAT, exFAT),
// a Windows drive or share, the shared storage of a phone, a folder set up to do so
// (A397). realpath() gives the letters it was asked in, and nothing says of a folder
// whether it is one of these. So each name is asked for in its other letters: where
// that is not there, as everywhere else, the name is the disk's.
static std::string inOtherLetters(std::string s) {
    for (char& c : s)
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) c = static_cast<char>(c ^ 0x20);
    return s;
}

static bool isThere(const std::string& path, struct stat* st = nullptr) {
    struct stat own;
    return ::lstat(path.c_str(), st ? st : &own) == 0;
}

// Every name in `folder`; none when `enough` is true for one of them.
template <class F>
static std::vector<std::string> namesIn(const std::string& folder, F enough) {
    std::vector<std::string> names;
    if (DIR* d = ::opendir(folder.c_str())) {
        while (const dirent* e = ::readdir(d)) {
            if (enough(e->d_name)) { names.clear(); break; }
            names.emplace_back(e->d_name);
        }
        ::closedir(d);
    }
    return names;
}

// The folders that were seen to keep "a" and "A" apart, for as long as a NamesOnce lives.
// Every other name in one is the disk's as it is asked for, so it needs no second look.
static thread_local std::unordered_set<std::string>* t_apart = nullptr;

// `name` is in `folder` (which ends in "/"): the letters the disk has it in.
static std::string asTheDiskHasIt(const std::string& folder, const std::string& name) {
    const std::string other = inOtherLetters(name);
    // Without a letter of English in it: "2024" has one name, "2024-F~1" and "\u00c9" may not.
    const bool plain = std::all_of(name.begin(), name.end(), [](unsigned char c) { return c < 0x80 && c != '~'; });
    if (other == name ? plain : t_apart && t_apart->count(folder) != 0) return name;
    if (other != name && !isThere(folder + other)) {
        if (t_apart && isThere(folder + name)) t_apart->insert(folder);   // and not just gone
        return name;
    }
    const auto names = namesIn(folder, [](const std::string&) { return false; });
    const auto listed = [&](const std::string& n) { return std::find(names.begin(), names.end(), n) != names.end(); };
    if (listed(name)) return name;   // two files, or asked for as it is written
    for (const auto& n : names)
        if (inSmallLetters(n) == inSmallLetters(name)) return n;
    struct stat asked, st;           // a short name (PLAN-F~1.TXT), a dot at the end, other letters than English
    if (isThere(folder + name, &asked))
        for (const auto& n : names)
            if (isThere(folder + n, &st) && st.st_dev == asked.st_dev && st.st_ino == asked.st_ino) return n;
    return inSmallLetters(name);     // a folder that may be entered and not listed
}

// How a folder takes a name that is not in it yet. What is there answers it; for an
// empty folder, the one around it on the same disk.
enum class Takes { AsWritten, AnyLetters, AnyLettersAndADot };   // the last: "a." is "a" (FAT)

static Takes askHowItTakes(const std::string& folder) {
    // The usual answer is the first name's: it is not there in other letters, and still
    // there in its own.
    bool apart = false;
    const auto names = namesIn(folder, [&](const std::string& n) {
        const std::string other = inOtherLetters(n);
        return apart = other != n && !isThere(folder + other) && isThere(folder + n);
    });
    if (apart) return Takes::AsWritten;
    const auto listed = [&](const std::string& n) { return std::find(names.begin(), names.end(), n) != names.end(); };
    for (const auto& n : names) {
        const std::string other = inOtherLetters(n);
        if (other == n || listed(other)) continue;
        return isThere(folder + n + ".") && !listed(n + ".") ? Takes::AnyLettersAndADot : Takes::AnyLetters;
    }
    struct stat here, around;
    if (folder == "/" || !isThere(folder + ".", &here)) return Takes::AsWritten;
    const std::string outer = folder.substr(0, folder.rfind('/', folder.size() - 2) + 1);
    if (!isThere(outer + ".", &around) || here.st_dev != around.st_dev) return Takes::AsWritten;
    return askHowItTakes(outer);
}

static thread_local std::unordered_map<std::string, Takes>* t_folders = nullptr;   // NamesOnce

// A folder that is not there yet takes names as the nearest one above it that is.
static Takes howItTakes(const std::string& folder) {
    if (t_folders) {
        const auto it = t_folders->find(folder);
        if (it != t_folders->end()) return it->second;
    }
    std::string there = folder;
    while (there.size() > 1 && !isThere(there.substr(0, there.size() - 1)))
        there.erase(there.rfind('/', there.size() - 2) + 1);
    const Takes takes = there == folder ? askHowItTakes(folder) : howItTakes(there);
    if (t_folders) t_folders->emplace(folder, takes);
    return takes;
}

// `name`, which is not in `folder` yet (that one ends in "/"), in the letters it would have there.
static std::string asItWouldBe(const std::string& folder, std::string name) {
    const Takes takes = howItTakes(folder);
    if (takes != Takes::AsWritten) name = inSmallLetters(std::move(name));
    if (takes == Takes::AnyLettersAndADot)
        while (name.size() > 1 && name.back() == '.') name.pop_back();
    return name;
}

static std::string inTheDisksLetters(const std::filesystem::path& real) {
    std::filesystem::path there = real, rest;
    while (there.has_relative_path() && !isThere(there.string())) {
        rest = rest.empty() ? there.filename() : there.filename() / rest;
        there = there.parent_path();
    }
    std::string out = "/";
    for (const auto& name : there.relative_path()) out += asTheDiskHasIt(out, name.string()) + "/";
    const std::string folder = out;
    for (const auto& part : rest) out += asItWouldBe(folder, part.string()) + "/";
    if (out.size() > 1 && (rest.empty() || real.has_filename())) out.pop_back();   // "new/" stays "new/"
    return out;
}
#endif

static thread_local std::unordered_map<std::string, std::string>* t_names = nullptr;
struct NamesOnce::Answers {
    std::unordered_map<std::string, std::string> names;
#ifndef __APPLE__
    std::unordered_map<std::string, Takes> folders;
    std::unordered_set<std::string> apart;
#endif
};
NamesOnce::NamesOnce() {
    if (t_names) return;   // an outer one remembers
    answers_ = std::make_unique<Answers>();
    t_names = &answers_->names;
#ifndef __APPLE__
    t_folders = &answers_->folders;
    t_apart = &answers_->apart;
#endif
}
NamesOnce::~NamesOnce() {
    if (!answers_) return;
    t_names = nullptr;
#ifndef __APPLE__
    t_folders = nullptr;
    t_apart = nullptr;
#endif
}

static std::string askRealName(const std::string& path, bool follow_last);
std::string realName(const std::string& path, bool follow_last) {
    if (!t_names) return askRealName(path, follow_last);
    const std::string key = (follow_last ? "f" : "l") + path;
    auto it = t_names->find(key);
    if (it == t_names->end()) it = t_names->emplace(key, askRealName(path, follow_last)).first;
    return it->second;
}

#ifndef __APPLE__
// The same for a path whose folder this NamesOnce has been asked for, or will be again:
// many rules name files of one folder, and each asked for every folder above it (A420),
// which those that are not there went on doing for every file (A428).
// "" where only the long way tells: a link, "..", a name the system says nothing about.
static std::string inAKnownFolder(const std::filesystem::path& full) {
    std::filesystem::path plain;
    bool as_folder = false;                  // "x/" and "x/."
    for (const auto& part : full) {
        if (part == "..") return "";
        as_folder = part.empty() || part == ".";
        if (!as_folder) plain /= part;
    }
    if (plain.filename().empty()) return "";
    std::filesystem::path around = plain.parent_path(), rest = plain.filename();
    bool missing = false;
    while (!t_names->count("f" + around.string()) && !isThere(around.string())) {
        if (errno != ENOENT || !around.has_relative_path()) return "";
        missing = true;
        rest = around.filename() / rest;
        around = around.parent_path();
    }
    std::string folder = realName(around.string());
    if (folder.back() != '/') folder += '/';
    if (!missing) {
        const std::string name = rest.string();
        struct stat st;
        if (isThere(folder + name, &st))
            return S_ISLNK(st.st_mode) ? "" : folder + asTheDiskHasIt(folder, name);
        if (errno != ENOENT) return "";
    }
    std::string out = folder;
    for (const auto& part : rest) out += asItWouldBe(folder, part.string()) + "/";
    if (!as_folder) out.pop_back();
    return out;
}
#endif

static std::string askRealName(const std::string& path, bool follow_last) {
    namespace fs = std::filesystem;
    if (path.empty()) return path;
    fs::path full(path);
    if (full.is_relative()) full = fs::absolute(full);
#ifndef __APPLE__
    if (t_names && follow_last) {
        std::string known = inAKnownFolder(full);
        if (!known.empty()) return known;
    }
#endif
    fs::path real;
    std::error_code ec;
    if (!follow_last && fs::is_symlink(fs::symlink_status(full.lexically_normal(), ec))) {
        full = full.lexically_normal();
        real = fs::weakly_canonical(full.parent_path()) / full.filename();
    } else {
        real = fs::weakly_canonical(full);
    }
#ifdef __APPLE__
    return foldWhatIsNotThere(real);
#else
    return inTheDisksLetters(real);
#endif
}

std::string pathFrom(const std::string& folder, const std::string& path) {
    const std::filesystem::path p(path);
    return p.is_relative() ? (std::filesystem::path(folder) / p).string() : path;
}

std::string executablePath() {
#if defined(__linux__) || defined(__ANDROID__)
    char buf[PATH_MAX];
    ssize_t len = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (len > 0) {
        buf[len] = '\0';
        return std::string(buf);
    }
    return "";
#elif defined(__APPLE__)
    char buf[PATH_MAX];
    uint32_t size = static_cast<uint32_t>(sizeof(buf));
    if (_NSGetExecutablePath(buf, &size) == 0) {
        char resolved[PATH_MAX];
        if (::realpath(buf, resolved) != nullptr) return std::string(resolved);
        return std::string(buf);
    }
    return "";
#else
    // Fallback: try argv[0] resolution (not reliable, but better than empty)
    return "";
#endif
}

std::string plainPath(const std::string& path) { return path; }

char pathSeparator() {
    return '/';
}

// ============================================================================
// Terminal / ANSI
// ============================================================================

bool isatty(int fd) {
    return ::isatty(fd) != 0;
}

bool lineWaiting(int fd, int wait_ms) {
    if (!isatty(fd) || fd >= FD_SETSIZE) return false;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    while (true) {
        // A terminal hands out whole lines, so "readable" is a line, or the end of the
        // input, which has no bytes (one on a Mac, when it comes with a line). select(),
        // since poll() knows no terminals on older Macs.
        const auto left = std::max(std::chrono::microseconds(0), std::chrono::duration_cast<std::chrono::microseconds>(
                                                                     until - std::chrono::steady_clock::now()));
        timeval tv{};
        tv.tv_sec = static_cast<decltype(tv.tv_sec)>(left.count() / 1000000);
        tv.tv_usec = static_cast<decltype(tv.tv_usec)>(left.count() % 1000000);
        fd_set set;
        FD_ZERO(&set);
        FD_SET(fd, &set);
        const int ready = ::select(fd + 1, &set, nullptr, nullptr, &tv);
        if (ready < 0 && errno == EINTR && left.count() > 0) continue;   // a signal: wait for what is left
        int bytes = 0;
        return ready > 0 && ::ioctl(fd, FIONREAD, &bytes) == 0 && bytes > 0;
    }
}

void enableAnsiConsole() {
    // No-op on POSIX — ANSI escape codes are natively supported.
}

// ============================================================================
// Atomic file write
// ============================================================================

bool atomicWrite(const std::string& path, const std::string& content) {
    // Write to a temp file alongside the target, then rename atomically.
    std::string tmp_path = path + ".naab_tmp";

    {
        // Create temp file with restricted permissions (0600) before writing
        int fd = ::open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0) {
            throw std::runtime_error("atomicWrite: cannot create temp file: " + tmp_path);
        }
        ::close(fd);
        std::ofstream ofs(tmp_path, std::ios::out | std::ios::trunc);
        if (!ofs.is_open()) {
            throw std::runtime_error(
                "atomicWrite: cannot open temp file: " + tmp_path);
        }
        ofs << content;
        if (!ofs.good()) {
            throw std::runtime_error(
                "atomicWrite: write error for: " + tmp_path);
        }
    }  // ofs closed and flushed here

    // rename() is atomic on POSIX within the same filesystem
    if (::rename(tmp_path.c_str(), path.c_str()) != 0) {
        ::unlink(tmp_path.c_str());
        throw std::runtime_error(
            "atomicWrite: rename failed for: " + path +
            " (" + ::strerror(errno) + ")");
    }

    return true;
}

} // namespace platform
} // namespace naab
