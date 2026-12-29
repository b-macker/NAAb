// See include/naab/macho.h. The numbers are Apple's: <mach-o/loader.h> and, for
// the signature, <kern/cs_blobs.h>, written out because no other system has them.

#include "naab/macho.h"

#include "naab/crypto_utils.h"

#include <cstdint>
#include <limits>

namespace naab {
namespace macho {
namespace {

constexpr std::uint32_t kMagic = 0xFEEDFACF, kSegment = 0x19, kNames = 0x02, kSignature = 0x1D;
constexpr std::size_t kHeader = 32, kSegmentEntry = 72, kNamesEntry = 24, kSignatureEntry = 16;
constexpr std::size_t kMemoryPage = 16384;   // on Apple's chips
constexpr std::size_t kHashedPage = 4096;
constexpr std::size_t kHash = 32;

// In a segment's entry; in that of the names; in the signature's.
constexpr std::size_t kName = 8, kMemorySize = 32, kFileOffset = 40, kFileSize = 48;
constexpr std::size_t kNamesOffset = 16, kNamesSize = 20;
constexpr std::size_t kDataOffset = 8, kDataSize = 12;

template <class T>
T get(const std::string& s, std::size_t at) {   // little endian
    T n = 0;
    for (std::size_t i = sizeof(T); i-- > 0;) n = static_cast<T>((n << 8) | static_cast<unsigned char>(s[at + i]));
    return n;
}

template <class T>
void put(std::string& s, std::size_t at, T n) {
    for (std::size_t i = 0; i < sizeof(T); ++i) s[at + i] = static_cast<char>((n >> (8 * i)) & 0xFF);
}

template <class T>
std::string big(T n) {   // the signature is big endian
    std::string s;
    for (std::size_t i = sizeof(T); i-- > 0;) s += static_cast<char>((n >> (8 * i)) & 0xFF);
    return s;
}

std::uint64_t up(std::uint64_t n, std::size_t to) { return (n + to - 1) / to * to; }

std::string hashOf(const std::string& bytes) {
    const std::string hex = security::CryptoUtils::sha256(bytes);
    std::string raw;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
        raw += static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16));
    return raw;
}

const std::string kNamed("naab-app\0", 9);

constexpr std::size_t kBlob = 20, kDirectory = 88;   // up to the name

std::size_t signatureSize(std::size_t covered) {
    return kBlob + kDirectory + kNamed.size() + up(covered, kHashedPage) / kHashedPage * kHash;
}

// What the linker writes: one list of the SHA-256 of every page.
std::string signatureOver(const std::string& file, std::size_t code) {
    const std::uint32_t pages = static_cast<std::uint32_t>(up(file.size(), kHashedPage) / kHashedPage);
    const std::uint32_t size = static_cast<std::uint32_t>(signatureSize(file.size()));
    std::string s = big<std::uint32_t>(0xFADE0CC0) + big(size) + big<std::uint32_t>(1)   // one part:
                  + big<std::uint32_t>(0) + big<std::uint32_t>(kBlob);
    s += big<std::uint32_t>(0xFADE0C02) + big<std::uint32_t>(size - kBlob)
       + big<std::uint32_t>(0x20400)                               // the version with the fields below
       + big<std::uint32_t>(0x20002)                               // ad hoc, made as the linker does
       + big<std::uint32_t>(kDirectory + static_cast<std::uint32_t>(kNamed.size()))   // the hashes
       + big<std::uint32_t>(kDirectory)                            // the name
       + big<std::uint32_t>(0) + big(pages)
       + big(static_cast<std::uint32_t>(file.size()))
       + std::string("\x20\x02\x00\x0C", 4)                        // 32 bytes, SHA-256, -, 2^12
       + std::string(4 * sizeof(std::uint32_t), '\0')
       + big<std::uint64_t>(0)                                     // for a file over 4 GB
       + big<std::uint64_t>(0) + big(static_cast<std::uint64_t>(code))
       + big<std::uint64_t>(1);                                    // a program, not a library
    s += kNamed;
    for (std::size_t at = 0; at < file.size(); at += kHashedPage) s += hashOf(file.substr(at, kHashedPage));
    return s;
}

}  // namespace

bool isProgram(const std::string& file) { return file.size() >= kHeader && get<std::uint32_t>(file, 0) == kMagic; }

std::optional<Layout> layoutOf(const std::string& file) {
    if (!isProgram(file)) return std::nullopt;
    Layout l;
    std::size_t at = kHeader;
    for (std::uint32_t left = get<std::uint32_t>(file, 16); left > 0; --left) {
        if (file.size() - at < 8) return std::nullopt;
        const auto kind = get<std::uint32_t>(file, at);
        const std::size_t size = get<std::uint32_t>(file, at + 4);
        if (size < 8 || size > file.size() - at) return std::nullopt;
        if (kind == kSegment && size >= kSegmentEntry) {
            const std::string name = file.substr(at + kName, 16);
            if (name == std::string("__LINKEDIT\0\0\0\0\0\0", 16)) l.linkedit = at;
            if (name == std::string("__TEXT\0\0\0\0\0\0\0\0\0\0", 16)) l.code = static_cast<std::size_t>(get<std::uint64_t>(file, at + kFileSize));
        }
        if (kind == kNames && size == kNamesEntry) {
            l.names_entry = at;
            l.names_end = static_cast<std::size_t>(get<std::uint32_t>(file, at + kNamesOffset)) + get<std::uint32_t>(file, at + kNamesSize);
        }
        if (kind == kSignature && size == kSignatureEntry) {
            l.signature_entry = at;
            l.signature = get<std::uint32_t>(file, at + kDataOffset);
        }
        at += size;
    }
    l.entries_end = at;
    if (!l.linkedit || !l.names_entry || !l.signature_entry || l.signature < at || l.signature % kSignatureAlign != 0 ||
        l.names_end > l.signature || l.signature - l.names_end >= kSignatureAlign) return std::nullopt;
    const auto begin = get<std::uint64_t>(file, l.linkedit + kFileOffset), length = get<std::uint64_t>(file, l.linkedit + kFileSize);
    const bool whole = begin <= l.signature && length == file.size() - begin &&
                       get<std::uint64_t>(file, l.linkedit + kMemorySize) == up(length, kMemoryPage) &&
                       l.signature + std::uint64_t{get<std::uint32_t>(file, l.signature_entry + kDataSize)} == file.size();
    return whole ? std::optional<Layout>(l) : std::nullopt;
}

std::string withData(std::string program, const Layout& layout, const std::string& data) {
    const std::size_t signature = static_cast<std::size_t>(up(program.size() + data.size(), kSignatureAlign));
    const std::size_t size = signatureSize(signature);
    if (signature > std::numeric_limits<std::uint32_t>::max() - size) return "";
    program += data;
    program.resize(signature, '\0');
    const auto length = signature + size - get<std::uint64_t>(program, layout.linkedit + kFileOffset);
    put<std::uint64_t>(program, layout.linkedit + kFileSize, length);
    put<std::uint64_t>(program, layout.linkedit + kMemorySize, up(length, kMemoryPage));
    put(program, layout.names_entry + kNamesSize,
        static_cast<std::uint32_t>(signature) - get<std::uint32_t>(program, layout.names_entry + kNamesOffset));
    put(program, layout.signature_entry + kDataOffset, static_cast<std::uint32_t>(signature));
    put(program, layout.signature_entry + kDataSize, static_cast<std::uint32_t>(size));
    return program + signatureOver(program, layout.code);
}

void blankSizes(std::string& program, const Layout& layout) {
    put<std::uint64_t>(program, layout.linkedit + kFileSize, 0);
    put<std::uint64_t>(program, layout.linkedit + kMemorySize, 0);
    put<std::uint32_t>(program, layout.names_entry + kNamesSize, 0);
    put<std::uint32_t>(program, layout.signature_entry + kDataOffset, 0);
    put<std::uint32_t>(program, layout.signature_entry + kDataSize, 0);
}

}  // namespace macho
}  // namespace naab
