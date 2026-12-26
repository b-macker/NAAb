// See include/naab/project_files.h.

#include "naab/project_files.h"

#include "naab/bounded_read.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace naab {
namespace project {

static thread_local ReadOnce::Kept* t_kept = nullptr;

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
    return naab::readFileBounded(path);
}

bool isSigned(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(path + ".sig", ec);
}

}  // namespace project
}  // namespace naab
