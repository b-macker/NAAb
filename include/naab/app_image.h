#pragma once

// An app made by `naab-lang build`: one file holding NAAb, a program, the NAAb
// modules it imports and its rules. It is a copy of naab-lang with the files
// added at its end (on a Mac: before the system's signature, naab/macho.h), and
// a mark inside the copy that says how many bytes belong to it and what their
// SHA-256 is.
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
    std::string naab_sha256;             // the NAAb part (Opened::engine_sha256)
    std::string program;                 // the name of the file that starts
    std::vector<std::string> rules;      // govern.json, then each file it extends, in order
    std::map<std::string, std::string> files;   // name -> bytes
    // Where each import leads: (folder of the importing file, the import as
    // written) -> name. Settled when the app is built, so running it searches
    // no disk.
    std::map<std::pair<std::string, std::string>, std::string> imports;
    // The files the program reads (app.files in the rules), apart from `files`: a
    // name below the folder it is started in -> bytes; and of those names, the
    // folders that were listed whole.
    std::map<std::string, std::string> data;
    std::vector<std::string> data_folders;

    // Filled in by unpack(). One signature covers the contents page, and with it
    // the whole app: which program starts, the rules in their order, where each
    // import leads, and the SHA-256 of every file and of the NAAb that runs them.
    std::string signature;               // "ed25519:..."; "" when it is not signed
    std::string signer;                  // the public key it was made with, as PEM
    std::string signed_text;             // what it covers
};

// The bytes added to the executable, signed when given a private key. Without
// one, the same contents give the same bytes: no time, user or folder is in
// them. Throws when the key cannot sign.
std::string pack(const Contents& c, const std::string& private_key_pem = "");

// The reverse. Throws std::runtime_error, saying what is wrong, on anything
// that pack() does not write, a signature that does not hold for the key beside
// it included. Whether that key is one to trust is not decided here.
Contents unpack(const std::string& data);

struct Opened {
    enum class What {
        NotAnApp,   // a NAAb program without added files, or something else
        Damaged,    // marked as an app, and any part of it is missing or changed
        App
    } what = What::NotAnApp;
    std::string why;        // for Damaged and NotAnApp, one line
    Contents contents;      // for App
    std::string engine_sha256;   // the NAAb part, with zeros for what build writes into it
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
