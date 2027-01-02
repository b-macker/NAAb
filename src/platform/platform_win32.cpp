//
// NAAb Platform Abstraction — Win32 implementation (Phase 7.3 / Windows Sprint)
// Targets: Windows (MSVC and MinGW/UCRT64).
//
// Compiled only when _WIN32 is defined (see CMakeLists.txt platform selection).
//

#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <io.h>       // _isatty
#include <stdlib.h>   // _fullpath
#include <direct.h>   // _getcwd

#include "naab/platform.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace naab {
namespace platform {

// ============================================================================
// Environment variables
// ============================================================================

std::optional<std::string> getenv(const std::string& name) {
    // Use Win32 API so we get the process environment, not just the CRT copy.
    DWORD len = ::GetEnvironmentVariableA(name.c_str(), nullptr, 0);
    if (len == 0) return std::nullopt;   // Not found (or truly empty)
    std::string buf(len, '\0');
    ::GetEnvironmentVariableA(name.c_str(), &buf[0], len);
    // GetEnvironmentVariable includes the NUL in 'len' but writes it to buf[len-1].
    // The string constructor from len already has NUL at position len-1; trim it.
    if (!buf.empty() && buf.back() == '\0') buf.pop_back();
    return buf;
}

bool setenv(const std::string& name, const std::string& value, bool overwrite) {
    if (!overwrite) {
        // Check existence first
        DWORD exists = ::GetEnvironmentVariableA(name.c_str(), nullptr, 0);
        if (exists != 0) return true;  // Already set — skip
    }
    // _putenv_s also syncs the CRT 'environ' array used by getenv().
    return ::_putenv_s(name.c_str(), value.c_str()) == 0;
}

bool unsetenv(const std::string& name) {
    // Remove from both the Win32 env block and the CRT environ table.
    ::SetEnvironmentVariableA(name.c_str(), nullptr);
    return ::_putenv_s(name.c_str(), "") == 0;
}

// ============================================================================
// Process
// ============================================================================

int getpid() {
    return static_cast<int>(::GetCurrentProcessId());
}

void sleep_ms(uint32_t ms) {
    ::Sleep(static_cast<DWORD>(ms));
}

// ============================================================================
// Filesystem helpers
// ============================================================================

std::string realpath(const std::string& path) {
    char resolved[MAX_PATH];
    if (::_fullpath(resolved, path.c_str(), MAX_PATH) == nullptr) return "";
    return std::string(resolved);
}

// The path in the characters NAAb hands to Windows, or "" when they cannot
// spell it. Windows would put a "?" or a letter that looks alike in its place,
// and the answer would name another file, or none.
static std::string narrow(const std::wstring& path) {
    const bool utf8 = ::GetACP() == CP_UTF8;   // can spell everything, and takes no such question
    BOOL lossy = FALSE;
    const DWORD flags = utf8 ? 0 : WC_NO_BEST_FIT_CHARS;
    const int size = static_cast<int>(path.size());
    const int len = ::WideCharToMultiByte(CP_ACP, flags, path.data(), size, nullptr, 0, nullptr,
                                          utf8 ? nullptr : &lossy);
    if (len <= 0 || lossy) return "";
    std::string out(static_cast<std::size_t>(len), '\0');
    ::WideCharToMultiByte(CP_ACP, flags, path.data(), size, &out[0], len, nullptr, nullptr);
    return out;
}

namespace {

std::wstring wide(const std::string& text) {
    const int size = static_cast<int>(text.size());
    const int len = ::MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    std::wstring out(static_cast<std::size_t>(len > 0 ? len : 0), L'\0');
    if (len > 0) ::MultiByteToWideChar(CP_ACP, MB_ERR_INVALID_CHARS, text.data(), size, &out[0], len);
    return out;
}

bool startsWith(const std::wstring& text, const wchar_t* with) { return text.rfind(with, 0) == 0; }

// ask(room, size) gives the length of its answer, the size it needs, or 0.
template <typename Ask>
std::wstring answer(Ask&& ask) {
    std::wstring out(512, L'\0');
    for (;;) {
        const DWORD n = ask(&out[0], static_cast<DWORD>(out.size()));
        if (n < out.size()) { out.resize(n); return out; }
        out.resize(static_cast<std::size_t>(n) + 1);
    }
}

// The letters of a name as the disk compares them, in small letters.
std::wstring folded(const std::wstring& name) {
    std::wstring out = name;
    for (const DWORD how : {LCMAP_UPPERCASE, LCMAP_LOWERCASE}) {
        const std::wstring from = out;
        ::LCMapStringEx(LOCALE_NAME_INVARIANT, how, from.data(), static_cast<int>(from.size()),
                        &out[0], static_cast<int>(out.size()), nullptr, nullptr, 0);
    }
    return out;
}

// A file or folder that is open to be asked about, and for nothing else: this
// needs no right to read it and is in no other program's way.
struct Opened {
    HANDLE h;
    Opened(const std::wstring& path, bool follow_last)
        : h(::CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                          OPEN_EXISTING,
                          FILE_FLAG_BACKUP_SEMANTICS | (follow_last ? 0 : FILE_FLAG_OPEN_REPARSE_POINT), nullptr)) {}
    explicit Opened(HANDLE opened) : h(opened) {}
    ~Opened() { if (there()) ::CloseHandle(h); }
    Opened(const Opened&) = delete;
    Opened& operator=(const Opened&) = delete;
    bool there() const { return h != INVALID_HANDLE_VALUE; }

    // Its name on the disk: long, in the disk's own letters, links followed.
    // On a volume without a letter the volume's own name; "" where the
    // driver has no answer.
    std::wstring name() const {
        for (const DWORD as : {VOLUME_NAME_DOS, VOLUME_NAME_GUID, VOLUME_NAME_NT}) {
            const std::wstring found = answer([&](wchar_t* out, DWORD size) {
                return ::GetFinalPathNameByHandleW(h, out, size, FILE_NAME_NORMALIZED | as);
            });
            if (!found.empty()) return found;
        }
        return L"";
    }

    // A file of this machine reached through the network ("\\localhost\C$\x") by
    // its name here: the file with the same number on the disk with the same
    // number. "" for a file of another machine.
    std::wstring nameOnThisMachine() const {
        BY_HANDLE_FILE_INFORMATION asked;
        if (!::GetFileInformationByHandle(h, &asked)) return L"";
        const DWORD drives = ::GetLogicalDrives();
        for (int i = 0; i < 26; ++i) {
            const std::wstring root = std::wstring(1, static_cast<wchar_t>(L'A' + i)) + L":\\";
            const UINT kind = drives & (1u << i) ? ::GetDriveTypeW(root.c_str()) : DRIVE_NO_ROOT_DIR;
            if (kind != DRIVE_FIXED && kind != DRIVE_REMOVABLE) continue;
            const Opened disk(root, true);
            BY_HANDLE_FILE_INFORMATION here;
            if (!disk.there() || !::GetFileInformationByHandle(disk.h, &here) ||
                here.dwVolumeSerialNumber != asked.dwVolumeSerialNumber) continue;
            FILE_ID_DESCRIPTOR which = {};
            which.dwSize = sizeof(which);
            which.Type = FileIdType;
            which.FileId.HighPart = static_cast<LONG>(asked.nFileIndexHigh);
            which.FileId.LowPart = asked.nFileIndexLow;
            const Opened same(::OpenFileById(disk.h, &which, 0,
                                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                             FILE_FLAG_BACKUP_SEMANTICS));
            if (same.there() && ::GetFileInformationByHandle(same.h, &here) &&
                ::CompareFileTime(&here.ftCreationTime, &asked.ftCreationTime) == 0) return same.name();
        }
        return L"";
    }

    // Windows can tell "a" and "A" apart in one folder (fsutil setCaseSensitiveInfo).
    bool tellsLettersApart() const {
        struct { ULONG flags; } info = {0};
        constexpr auto kFileCaseSensitiveInfo = static_cast<FILE_INFO_BY_HANDLE_CLASS>(23);
        return ::GetFileInformationByHandleEx(h, kFileCaseSensitiveInfo, &info, sizeof(info)) && (info.flags & 1);
    }
};

// `asked` in the one form that leaves nothing for Windows to work out: "\\?\"
// and the whole path. Windows itself puts the folder and the drive in front,
// works out "." and "..", and drops the dots and spaces at the end.
std::wstring inFull(const std::wstring& asked) {
    std::wstring full = asked;
    if (startsWith(full, L"\\??\\")) full[1] = L'\\';     // the same by another name
    const bool as_it_is = startsWith(full, L"\\\\?\\") && (full + L"\\").find(L"\\.\\", 4) == std::wstring::npos &&
                          (full + L"\\").find(L"\\..\\", 4) == std::wstring::npos;
    if (!as_it_is) {
        const std::wstring from = full;
        full = answer([&](wchar_t* out, DWORD size) { return ::GetFullPathNameW(from.c_str(), size, out, nullptr); });
    }
    if (startsWith(full, L"\\\\.\\")) full[2] = L'?';
    if (full.empty() || startsWith(full, L"\\\\?\\")) return full;
    return startsWith(full, L"\\\\") ? L"\\\\?\\UNC" + full.substr(1) : L"\\\\?\\" + full;
}

} // namespace

std::string pathFrom(const std::string& folder, const std::string& path) {
    const auto slash = [&](std::size_t at) { return path.size() > at && (path[at] == '\\' || path[at] == '/'); };
    if (slash(0) && (slash(1) || path.compare(1, 2, "??") == 0)) return path;
    const std::filesystem::path p(path);
    return p.is_relative() ? (std::filesystem::path(folder) / p).string() : path;
}

struct NamesOnce::Answers {};
NamesOnce::NamesOnce() = default;
NamesOnce::~NamesOnce() = default;

std::string realName(const std::string& path, bool follow_last) {
    if (path.empty()) return path;
    const std::wstring full = inFull(wide(path));
    if (full.empty()) throw std::runtime_error("Windows does not take this for a path: " + path);

    std::vector<std::wstring> parts;
    for (std::size_t at = 4; at < full.size();) {
        const std::size_t end = std::min(full.find(L'\\', at), full.size());
        std::wstring part = full.substr(at, end - at);
        // What follows a ":" names a part of the file's data, not another file.
        // The one in a drive is its own.
        if (!parts.empty()) part.resize(std::min(part.find(L':'), part.size()));
        if (!part.empty()) parts.push_back(part);
        at = end + 1;
    }
    // A server and its share are no folders that could be asked.
    const std::size_t least = !parts.empty() && folded(parts[0]) == L"unc" ? 3 : 1;

    // The longest part of the path that is there, and what the disk calls it.
    std::vector<std::wstring> rest;
    std::wstring name;
    bool folds = true;
    for (;;) {
        std::wstring at = L"\\\\?";
        for (const auto& part : parts) at += L"\\" + part;
        if (parts.size() == 1) at += L"\\";
        const Opened found(at, follow_last || !rest.empty());
        if (found.there()) {
            name = found.name();
            // Asked for through the network, or on a drive that stands for a share.
            if (name.empty() || startsWith(name, L"\\\\?\\UNC\\"))
                if (const std::wstring here = found.nameOnThisMachine(); !here.empty()) name = here;
            if (name.empty()) name = folded(at);
            folds = !found.tellsLettersApart();
            break;
        }
        if (parts.size() <= least) { name = folded(at); break; }
        rest.push_back(parts.back());
        parts.pop_back();
    }
    if (startsWith(name, L"\\\\?\\UNC\\") || startsWith(name, L"\\\\?\\unc\\")) {
        name = L"\\\\" + name.substr(8);
        // The server's and the share's name come back in the letters they were asked in.
        const std::size_t share = name.find(L'\\', name.find(L'\\', 2) + 1);
        name = folded(name.substr(0, share)) + (share == std::wstring::npos ? L"" : name.substr(share));
    } else if (name.size() > 5 && startsWith(name, L"\\\\?\\") && name[5] == L':') {
        name = name.substr(4);
    }
    for (auto part = rest.rbegin(); part != rest.rend(); ++part) {
        if (name.back() != L'\\') name += L'\\';
        name += folds ? folded(*part) : *part;
    }
    std::string out = narrow(name);
    if (out.empty()) throw std::runtime_error("this path leads to a name NAAb cannot write: " + path);
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}

std::string executablePath() {
    std::wstring path(MAX_PATH, L'\0');
    DWORD len = 0;
    while ((len = ::GetModuleFileNameW(nullptr, &path[0], static_cast<DWORD>(path.size()))) == path.size())
        path.resize(path.size() * 2);          // cut short: ask again with more room
    path.resize(len);
    std::string out = narrow(path);
    if (out.empty() && len > 0) {              // the folder's short name is plain letters, where it has one
        std::wstring brief(32768, L'\0');
        brief.resize(::GetShortPathNameW(path.c_str(), &brief[0], static_cast<DWORD>(brief.size())));
        out = narrow(brief);
    }
    const std::string plain = plainPath(out);
    return plain.size() < MAX_PATH ? plain : out;   // a longer one is opened only as Windows gave it
}

std::string plainPath(const std::string& path) {
    if (path.compare(0, 8, "\\\\?\\UNC\\") == 0) return "\\\\" + path.substr(8);
    const bool drive = path.size() > 6 && path[5] == ':' && path[6] == '\\';
    return drive && path.compare(0, 4, "\\\\?\\") == 0 ? path.substr(4) : path;
}

char pathSeparator() {
    return '\\';
}

// ============================================================================
// Terminal / ANSI
// ============================================================================

bool isatty(int fd) {
    return ::_isatty(fd) != 0;
}

bool lineWaiting(int, int) { return false; }   // not looked into here: a console keeps keys, not lines

void enableAnsiConsole() {
    // Enable ANSI/VT100 escape processing on Windows 10+ consoles.
    // Also set UTF-8 code pages for correct Unicode output.
    ::SetConsoleCP(65001);
    ::SetConsoleOutputCP(65001);

    HANDLE hOut = ::GetStdHandle(STD_OUTPUT_HANDLE);
    if (hOut == INVALID_HANDLE_VALUE) return;
    DWORD mode = 0;
    if (!::GetConsoleMode(hOut, &mode)) return;
    ::SetConsoleMode(hOut, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);

    // Also apply to stderr
    HANDLE hErr = ::GetStdHandle(STD_ERROR_HANDLE);
    if (hErr != INVALID_HANDLE_VALUE) {
        DWORD errMode = 0;
        if (::GetConsoleMode(hErr, &errMode)) {
            ::SetConsoleMode(hErr, errMode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        }
    }
}

// ============================================================================
// Atomic file write
// ============================================================================

bool atomicWrite(const std::string& path, const std::string& content) {
    std::string tmp_path = path + ".naab_tmp";

    {
        std::ofstream ofs(tmp_path, std::ios::out | std::ios::trunc | std::ios::binary);
        if (!ofs.is_open()) {
            throw std::runtime_error("atomicWrite: cannot open temp file: " + tmp_path);
        }
        ofs << content;
        if (!ofs.good()) {
            throw std::runtime_error("atomicWrite: write error for: " + tmp_path);
        }
    }  // ofs flushed and closed here

    // MoveFileExA with MOVEFILE_REPLACE_EXISTING is the closest Win32 equivalent
    // to POSIX rename() — it is atomic within the same volume.
    if (!::MoveFileExA(tmp_path.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        ::DeleteFileA(tmp_path.c_str());
        throw std::runtime_error(
            "atomicWrite: MoveFileEx failed for: " + path +
            " (error " + std::to_string(::GetLastError()) + ")");
    }

    return true;
}

} // namespace platform
} // namespace naab

#endif // _WIN32
