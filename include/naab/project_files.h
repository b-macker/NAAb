#pragma once

// The one place that opens the files a run is made of: the program, the NAAb
// modules it uses, govern.json, every file it extends, and the signature beside
// each of them. They used to be opened where they were needed -- govern.json
// five times in one run -- so the text that was parsed and the text whose
// signature was checked could be two different texts (A372 in
// docs/open-investigations.md). A new reader of one of these files goes here.
//
// Not here: what a run writes and reads back (.naab_cache, telemetry,
// baselines), guidance documents and project-context files, which have rules of
// their own, and the scanner, which reads whatever --scan is pointed at.

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace naab {
namespace project {

// The most a rules file or a signed file may hold. Far above any real one; it
// is there because the whole text is read before it is parsed, and a govern.json
// that is a link to an endless device must not fill the memory.
inline constexpr std::size_t kMaxRulesBytes = 64ULL * 1024 * 1024;

// The first max_bytes of a file, exactly as they are on disk. nullopt when it
// cannot be opened. Throws std::ios_base::failure for one that opens and cannot
// be read, which on POSIX is what a folder does.
std::optional<std::string> readBytes(const std::string& path,
                                     std::size_t max_bytes = static_cast<std::size_t>(-1));

// The same as text. On Windows CRLF becomes LF, as the C runtime's text mode
// does, so a file means the same whatever its checkout did to its line endings,
// and a signature made on one system verifies on another.
std::optional<std::string> readText(const std::string& path,
                                    std::size_t max_bytes = static_cast<std::size_t>(-1));

// A NAAb module: at most 10 MB, and never through a symbolic link in its last
// component (naab/bounded_read.h). nullopt when it cannot be read.
std::optional<std::string> readModule(const std::string& path);

// Is there a signature file beside `path`? Says nothing about whether it holds.
bool isSigned(const std::string& path);

// While one of these lives, readBytes() and readText() open each file once on
// this thread and answer every later request for it with the same bytes, a file
// that was not there included. Loading a config parses each file of its extends
// chain, checks that file's signature (twice when a parent's trust policy
// applies) and takes its hash; without this, whoever can swap the file between
// two of those reads runs rules nobody signed. One inside another keeps the
// outer one's bytes.
class ReadOnce {
public:
    ReadOnce();
    ~ReadOnce();
    ReadOnce(const ReadOnce&) = delete;
    ReadOnce& operator=(const ReadOnce&) = delete;

    using Kept = std::map<std::pair<std::string, std::size_t>, std::optional<std::string>>;

private:
    Kept kept_;
    bool outermost_;
};

}  // namespace project
}  // namespace naab
