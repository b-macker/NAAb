#pragma once

// An app made by `naab-lang build`: one file holding NAAb, a program, the NAAb
// modules it imports and its rules. It is a copy of naab-lang with the files
// added at its end, and a mark inside the copy that says how many bytes belong
// to it and what their SHA-256 is.
//
// The mark is why a damaged app refuses instead of turning into something else:
// `strip`, or a download cut short, leaves a program that still starts, and
// without the mark it would start as a plain naab-lang.
//
// Nothing is unpacked when an app runs. main() hands the files to the reader of
// the run's files (naab/project_files.h) before anything else.

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace naab {
namespace app {

struct Contents {
    std::string naab_version;            // the NAAb that built it
    std::string program;                 // the name of the file that starts
    std::vector<std::string> rules;      // govern.json, then each file it extends, in order
    std::map<std::string, std::string> files;   // name -> bytes
    // Where each import leads: (folder of the importing file, the import as
    // written) -> name. Settled when the app is built, so running it searches
    // no disk.
    std::map<std::pair<std::string, std::string>, std::string> imports;
};

// The bytes added to the executable. The same contents give the same bytes: no
// time, user or folder is in them.
std::string pack(const Contents& c);

// The reverse. Throws std::runtime_error, saying what is wrong, on anything
// that pack() does not write.
Contents unpack(const std::string& data);

struct Opened {
    enum class What {
        NotAnApp,   // a NAAb program without added files, or something else
        Damaged,    // marked as an app, and its files are missing, cut or changed
        App
    } what = What::NotAnApp;
    std::string why;        // for Damaged and NotAnApp, one line
    Contents contents;      // for App
    std::string engine_sha256;   // openFile() only: the NAAb part, its mark blanked
};

// Is the running executable an app? Costs nothing when it is not one.
Opened openSelf();

// The same for a file, which is read and never run.
Opened openFile(const std::string& path);

// Writes `naab_lang` with `data` added as an executable at `out`. False, with
// `error` set, when it cannot; then `out` is as it was.
bool write(const std::string& naab_lang, const std::string& data, const std::string& out,
           std::string& error);

}  // namespace app
}  // namespace naab
