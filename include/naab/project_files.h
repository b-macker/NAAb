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
//
// In an app made by `naab-lang build` the same files come from inside the app.

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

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

// Bytes as readText() gives them.
std::string asText(std::string bytes);

// A NAAb module: at most 10 MB, and never through a symbolic link in its last
// component (naab/bounded_read.h). nullopt when it cannot be read.
std::optional<std::string> readModule(const std::string& path);

// Is there a signature file beside `path`, or a signature over the app that
// holds it? Says nothing about whether it holds.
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

// ---- An app (naab/app_image.h) ----------------------------------------------
//
// Its files are named below the app's own file: /home/me/ask/main.naab, where
// /home/me/ask is the app. Nothing on a disk can lie below a file, so such a name
// is never a file of the person running it. The functions above answer for
// these names from the app alone: one it does not hold is not there.
//
// The files its program reads (`app.files` in the rules) are kept apart from
// those, so that none can be taken for a module, and are found by packedData()
// under the names the program gives them: "data/prices.csv".

struct PackedSignature {
    std::string text;          // "ed25519:..."; "" when the app is not signed
    std::string signed_text;   // what it covers (app::Contents::signed_text)
    std::string signer;        // the fingerprint of the key that made it
};

struct Packed {
    std::string root;                    // the app's own file
    std::map<std::string, std::string> files;                 // name -> bytes
    std::vector<std::string> rules;      // govern.json, then each file it extends, in order
    // (folder of the importing file, the import as written) -> name
    std::map<std::pair<std::string, std::string>, std::string> imports;
    std::map<std::string, std::string> data;      // name below the folder the app is started in -> bytes
    std::vector<std::string> data_folders;        // of those names, the folders the app holds whole
    PackedSignature signature;
    bool needs_python = true;            // false when packed sources contain no Python blocks/calls
    bool needs_subprocess = true;        // false when packed sources start no external language/program
};

// From here on this process is that app. Called once, before any file is read.
void runFrom(Packed app);

// Is this process an app? Its own file; "" when it is not one.
bool inApp();
const std::string& appFile();
bool appNeedsPython();
bool appNeedsSubprocess();

// Is `path` the app's own file or a name below it?
bool isPacked(const std::string& path);

const PackedSignature& packedSignature();

// The path of the app's govern.json.
std::string packedRules();

// Where `spec`, imported by a file in `folder`, leads; the file that the rules
// file in `folder` extends. nullopt when the app holds none.
std::optional<std::string> packedImport(const std::string& folder, const std::string& spec);
std::optional<std::string> packedParentRules(const std::string& folder);

// ---- The app's data files ----------------------------------------------------

// What the app itself has at a name its program uses, whatever the person's
// folder has there: a file; a folder it holds whole; or nothing, for a name in
// such a folder that the app does not hold. It is read only, and code that is
// given one must not go to the disk for that name.
struct PackedName {
    enum class Is { File, Folder, Nothing } is = Is::Nothing;
    std::string path;                     // absolute, "/" between folders
    const std::string* bytes = nullptr;   // of a File; kept for the life of the process
    std::vector<std::string> names;       // in a Folder, sorted
};
// nullopt when the name is not the app's, and so the person's.
std::optional<PackedName> packedData(const std::string& path);

// The app's names in a folder that is the person's: "prices.csv" in data, when
// only data/prices.csv was packed. A listing shows them beside the person's.
std::vector<std::string> packedNamesIn(const std::string& folder);

// A path in the letters packed names are compared in: Windows and a Mac take "Data"
// and "data" for one name, whatever the person's own folder is called.
std::string oneCase(std::string path);

}  // namespace project
}  // namespace naab
