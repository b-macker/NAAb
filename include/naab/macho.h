#pragma once

// A Mac program file with data added to it (naab-lang build).
//
// A Mac with Apple's chip runs a program only when the signature at the end of
// its file fits everything before it, and the file's own list says where the
// signature is. So the data takes the place of the old signature, and a new one
// follows it:
//
//   program | data | zeros up to a multiple of 16 | signature
//
// What comes before the signature is the program's table of names, and Apple's
// tools want no gap after it, so the table is said to reach that far.
//
// The new signature is the kind the linker makes ("ad hoc"): it says that the
// file is whole, and names nobody. Nothing here needs a Mac, or Apple's tools.

#include <cstddef>
#include <optional>
#include <string>

namespace naab {
namespace macho {

// The first bytes of a 64-bit program for one kind of Mac.
bool isProgram(const std::string& file);

// Where things are in one, for a file whose last part is its signature.
struct Layout {
    std::size_t signature = 0;       // the signature starts here and ends the file
    std::size_t linkedit = 0;        // the entry of the file's last segment, which holds it
    std::size_t names_entry = 0;     // the entry that says where the table of names is
    std::size_t names_end = 0;       // where that table ends
    std::size_t signature_entry = 0; // the entry that says where the signature is
    std::size_t code = 0;            // the size of the segment with the program's code
    std::size_t entries_end = 0;     // the entries are before this
};

// nullopt when the file says something else about itself than what is there: no
// signature, one that does not end the file, a last segment of another size, a gap.
std::optional<Layout> layoutOf(const std::string& file);

// `program`, which is the file up to its signature, with `data` and a signature
// after it; "" when that would be more than such a file can say of itself, 4 GB.
std::string withData(std::string program, const Layout& layout, const std::string& data);

// Zero in place of the five numbers withData() changes in the program. Each has
// one right value for a file with data in it: layoutOf() requires it of four, and
// the fifth, the table's size, is right when names_end is where the signature is.
void blankSizes(std::string& program, const Layout& layout);

constexpr std::size_t kSignatureAlign = 16;

}  // namespace macho
}  // namespace naab
