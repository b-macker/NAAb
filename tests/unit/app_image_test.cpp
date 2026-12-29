// The file format of an app made by naab-lang build (naab/app_image.h) and the
// names its files get from the reader (naab/project_files.h). What an app does
// when it runs is tests/cli/test_build_app.sh and tests/cli/test_sign_app.sh.

#include "naab/app_image.h"
#include "naab/crypto_utils.h"
#include "naab/platform.h"
#include "naab/project_files.h"
#include "naab/signed_text.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>

namespace fs = std::filesystem;
using naab::app::Contents;
using naab::app::Opened;

namespace {

Contents sample() {
    Contents c;
    c.naab_version = "9.9";
    c.program = "bots/ask.naab";
    c.rules = {"govern.json", ".rules/1/base.json"};
    c.files = {{"bots/ask.naab", "main {}\r\n"}, {"lib/x.naab", std::string("a\0b", 3)},
               {"govern.json", "{}"}, {".rules/1/base.json", "{\"mode\":\"enforce\"}"}};
    c.imports = {{{"bots", "../lib/x"}, "lib/x.naab"}};
    return c;
}

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void spill(const fs::path& p, const std::string& bytes) {
    std::ofstream(p, std::ios::binary) << bytes;
}

std::string whyRefused(const std::string& data) {
    try {
        naab::app::unpack(data);
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return "";
}

std::string withLength(const std::string& part) {
    std::string len(8, '\0');
    std::size_t n = part.size();
    for (auto& byte : len) { byte = static_cast<char>(n & 0xFF); n >>= 8; }
    return len + part;
}

// A data block with a contents page, and a signature, of our own.
std::string withPage(const std::string& page, const std::string& bytes, const std::string& seal = "") {
    return withLength(page) + withLength(seal) + bytes;
}

class AppFile : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() / ("naab_app_" + std::to_string(std::random_device{}()));
        fs::create_directories(dir_);
        // This test program links the mark, as naab-lang does.
        const auto self = fs::path("/proc/self/exe");
        if (!fs::exists(self)) GTEST_SKIP() << "an app is made on Linux only";
        contents_ = sample();
        contents_.naab_sha256 = naab::app::openFile(self.string()).engine_sha256;
        std::string error;
        ASSERT_TRUE(naab::app::write(self.string(), naab::app::pack(contents_), app().string(), error)) << error;
    }
    void TearDown() override { fs::remove_all(dir_); }
    fs::path app() const { return dir_ / "app"; }
    fs::path dir_;
    Contents contents_;
};

}  // namespace

TEST(AppContents, ComeBackAsTheyWent) {
    const Contents c = sample(), back = naab::app::unpack(naab::app::pack(c));
    EXPECT_EQ(back.naab_version, c.naab_version);
    EXPECT_EQ(back.program, c.program);
    EXPECT_EQ(back.rules, c.rules);
    EXPECT_EQ(back.files, c.files);
    EXPECT_EQ(back.imports, c.imports);
    EXPECT_EQ(back.data, c.data);
    EXPECT_EQ(back.signature, "");
}

Contents withData() {
    Contents c = sample();
    c.data = {{"data/a.csv", "a,b\r\n"}, {"p/deep/b.md", std::string("b\0", 2)}, {"p/empty", ""}};
    c.data_folders = {"p"};
    return c;
}

TEST(AppContents, DataFilesComeBackApartFromTheOthers) {
    const Contents c = withData();
    const std::string data = naab::app::pack(c);
    const Contents back = naab::app::unpack(data);
    EXPECT_EQ(back.files, c.files);
    EXPECT_EQ(back.data, c.data);
    EXPECT_EQ(back.data_folders, c.data_folders);
    // An app without them is one that the NAAb before them reads as well.
    EXPECT_NE(data.find("\"format\":3"), std::string::npos);
    EXPECT_NE(naab::app::pack(sample()).find("\"format\":2"), std::string::npos);
    EXPECT_EQ(naab::app::pack(sample()).find("data_folders"), std::string::npos);
    std::string changed = data;
    changed[changed.find("a,b\r\n")] = 'z';
    EXPECT_NE(whyRefused(changed).find("SHA-256"), std::string::npos);
}

TEST(AppContents, OneSignatureOverThePage) {
    std::string key, pub, other_key, other_pub;
    ASSERT_TRUE(naab::security::CryptoUtils::ed25519Keygen(key, pub));
    ASSERT_TRUE(naab::security::CryptoUtils::ed25519Keygen(other_key, other_pub));
    const std::string data = naab::app::pack(sample(), key);
    const Contents c = naab::app::unpack(data);
    EXPECT_EQ(c.files, sample().files);
    EXPECT_EQ(c.signer, pub);
    const auto signature = naab::security::parseTextSignature(c.signature);
    ASSERT_TRUE(signature);
    EXPECT_GT(signature->signed_at, 0);
    EXPECT_TRUE(naab::security::signatureHolds(c.signed_text, *signature, pub));
    EXPECT_FALSE(naab::security::signatureHolds(c.signed_text, *signature, other_pub));
    // What is signed says what it is: the page alone is not what the key signed.
    const std::string page = c.signed_text.substr(c.signed_text.find('\n') + 1);
    EXPECT_EQ(page.front(), '{');
    EXPECT_FALSE(naab::security::signatureHolds(page, *signature, pub));

    // The same page with its signature: read. A signature for another page, by
    // another key than the one beside it, or over the page alone: not.
    std::string bytes;
    for (const auto& [name, text] : sample().files) bytes += text;
    const auto seal = [](const std::string& s, const std::string& k) {
        std::string pem;
        for (const char ch : k) pem += ch == '\n' ? std::string("\\n") : std::string(1, ch);
        return "{\"signature\":\"" + s + "\",\"key\":\"" + pem + "\"}";
    };
    EXPECT_EQ(whyRefused(withPage(page, bytes, seal(c.signature, pub))), "");
    std::string changed = page;
    changed.replace(changed.find("9.9"), 3, "9.8");
    EXPECT_EQ(whyRefused(withPage(changed, bytes)), "");   // unsigned, the changed page is a good one
    EXPECT_NE(whyRefused(withPage(changed, bytes, seal(c.signature, pub))).find("after it was signed"), std::string::npos);
    EXPECT_NE(whyRefused(withPage(page, bytes, seal(c.signature, other_pub))).find("after it was signed"), std::string::npos);
    EXPECT_NE(whyRefused(withPage(page, bytes, seal(naab::security::signText(page, key, 5), pub)))
                  .find("after it was signed"), std::string::npos);
    EXPECT_NE(whyRefused(withPage(page, bytes, seal("hmac:00", pub))).find("after it was signed"), std::string::npos);
    EXPECT_NE(whyRefused(withPage(page, bytes, "{}")).find("JSON"), std::string::npos);
    EXPECT_NE(whyRefused(withPage(page, bytes, std::string(5000, ' '))).find("signature's length"), std::string::npos);

    EXPECT_THROW(naab::app::pack(sample(), pub), std::runtime_error);
    EXPECT_THROW(naab::app::pack(sample(), "no key"), std::runtime_error);
}

TEST(TextSignature, TheTimeIsSignedAndOldFormsAreRead) {
    std::string key, pub;
    ASSERT_TRUE(naab::security::CryptoUtils::ed25519Keygen(key, pub));
    using namespace naab::security;
    auto s = parseTextSignature(signText("rules", key, 1700000000));
    ASSERT_TRUE(s);
    EXPECT_EQ(s->signed_at, 1700000000);
    EXPECT_TRUE(signatureHolds("rules", *s, pub));
    EXPECT_FALSE(signatureHolds("Rules", *s, pub));
    s->signed_at += 1;
    EXPECT_FALSE(signatureHolds("rules", *s, pub));
    s->signed_at = 0;
    EXPECT_FALSE(signatureHolds("rules", *s, pub));   // taking the time away does not make it an old one
    // One made before signatures had a time covers the text alone.
    const auto old = parseTextSignature("ed25519:" + CryptoUtils::ed25519Sign("rules", key));
    ASSERT_TRUE(old);
    EXPECT_EQ(old->signed_at, 0);
    EXPECT_TRUE(signatureHolds("rules", *old, pub));
    EXPECT_EQ(parseTextSignature("ed25519:AAAA:soon")->signed_at, 0);
    EXPECT_FALSE(parseTextSignature("hmac:abcd"));
    EXPECT_FALSE(parseTextSignature(""));
}

TEST(AppContents, SameContentsSameBytes) {
    EXPECT_EQ(naab::app::pack(sample()), naab::app::pack(sample()));
}

TEST(AppContents, RefusesWhatPackDoesNotWrite) {
    const std::string ok = R"({"format":2,"naab":"1","naab_sha256":"0","program":"p","rules":["p"],"imports":[],"files":[{"name":"p","size":1,)"
        R"("sha256":"ca978112ca1bbdcafac231b39a23dc4da786eff8147c4e72b9807785afee48bb"}]})";
    EXPECT_EQ(whyRefused(withPage(ok, "a")), "");   // the control: this page is a good one
    const auto changed = [&](const std::string& from, const std::string& to) {
        std::string page = ok;
        const auto at = page.find(from);
        EXPECT_NE(at, std::string::npos) << from;
        page.replace(at, from.size(), to);
        return whyRefused(withPage(page, "a"));
    };
    EXPECT_NE(changed("\"format\":2", "\"format\":1").find("format 1"), std::string::npos);
    EXPECT_NE(changed("\"size\":1", "\"size\":2").find("size"), std::string::npos);
    EXPECT_NE(changed("\"size\":1", "\"size\":0").find("SHA-256"), std::string::npos);
    EXPECT_NE(changed("ca978112", "ca978113").find("SHA-256"), std::string::npos);
    EXPECT_NE(changed("\"program\":\"p\"", "\"program\":\"q\"").find("no program"), std::string::npos);
    EXPECT_NE(changed("\"rules\":[\"p\"]", "\"rules\":[]").find("no rules"), std::string::npos);
    EXPECT_NE(changed("\"rules\":[\"p\"]", "\"rules\":[\"r\"]").find("rules file"), std::string::npos);
    EXPECT_NE(changed("\"imports\":[]", "\"imports\":[[\"\",\"x\",\"x\"]]").find("leads nowhere"), std::string::npos);
    for (const char* name : {"", "/p", "../p", "a/../p", "a//p", "./p", "a/", "a\\nb", "a\\u001bb"})
        EXPECT_NE(changed("\"name\":\"p\"", "\"name\":\"" + std::string(name) + "\"").find("name"), std::string::npos) << name;
    EXPECT_NE(whyRefused(withPage(ok, "ab")).find("no file claims"), std::string::npos);
    EXPECT_NE(whyRefused(withPage(ok, "a").substr(0, 40)).find("length"), std::string::npos);
    EXPECT_NE(whyRefused("short").find("too short"), std::string::npos);
    EXPECT_NE(whyRefused(withPage("{", "")).find("JSON"), std::string::npos);
    EXPECT_NE(whyRefused(withPage(std::string(5000, '['), "")).find("nesting"), std::string::npos);
}

TEST_F(AppFile, OpensWhole) {
    const auto o = naab::app::openFile(app().string());
    ASSERT_EQ(o.what, Opened::What::App) << o.why;
    EXPECT_EQ(o.contents.files, sample().files);
    // What the app was made from is the same NAAb, with nothing added.
    const auto plain = naab::app::openFile("/proc/self/exe");
    EXPECT_EQ(plain.what, Opened::What::NotAnApp);
    EXPECT_EQ(plain.engine_sha256, o.engine_sha256);
    EXPECT_NE(fs::status(app()).permissions() & fs::perms::owner_exec, fs::perms::none);
}

TEST_F(AppFile, CutChangedOrLongerIsDamaged) {
    const std::string whole = slurp(app());
    const std::size_t added = naab::app::pack(contents_).size();
    const auto what = [&](const std::string& bytes) {
        spill(dir_ / "x", bytes);
        return naab::app::openFile((dir_ / "x").string()).what;
    };
    EXPECT_EQ(what(whole), Opened::What::App);
    EXPECT_EQ(what(whole.substr(0, whole.size() - added)), Opened::What::Damaged);   // what strip leaves
    EXPECT_EQ(what(whole.substr(0, whole.size() - 1)), Opened::What::Damaged);
    EXPECT_EQ(what(whole + "x"), Opened::What::Damaged);
    for (const std::size_t back : {std::size_t{1}, added / 2, added}) {
        std::string one = whole;
        one[one.size() - back] = static_cast<char>(one[one.size() - back] ^ 1);
        EXPECT_EQ(what(one), Opened::What::Damaged) << back;
    }
    // And in the NAAb it holds, the greater part of the file.
    for (const std::size_t at : {std::size_t{9}, whole.size() / 2}) {
        std::string one = whole;
        one[at] = static_cast<char>(one[at] ^ 1);
        EXPECT_EQ(what(one), Opened::What::Damaged) << at;
    }
}

TEST_F(AppFile, AnAppInAnAppIsNotTwoMarks) {
    // A program may hold the text that finds the mark.
    // Taken from the app, not spelled here: this test program would then hold
    // the text twice itself, and write() refuses to choose.
    const std::string half = "NAAb-app", whole = slurp(app());
    std::size_t at = whole.find(half + "-mark");
    ASSERT_NE(at, std::string::npos);
    Contents c = contents_;
    c.files["lib/x.naab"] = whole.substr(at, 64);
    std::string error;
    ASSERT_TRUE(naab::app::write("/proc/self/exe", naab::app::pack(c), (dir_ / "y").string(), error)) << error;
    EXPECT_EQ(naab::app::openFile((dir_ / "y").string()).what, Opened::What::App);
}

TEST_F(AppFile, AnythingElseIsNotAnApp) {
    spill(dir_ / "x", "#!/bin/sh\n");
    EXPECT_EQ(naab::app::openFile((dir_ / "x").string()).what, Opened::What::NotAnApp);
    EXPECT_EQ(naab::app::openFile((dir_ / "absent").string()).what, Opened::What::NotAnApp);
    EXPECT_EQ(naab::app::openFile(dir_.string()).what, Opened::What::NotAnApp);
    std::string error;
    EXPECT_FALSE(naab::app::write((dir_ / "x").string(), "data", (dir_ / "z").string(), error));
    EXPECT_FALSE(fs::exists(dir_ / "z"));
}

// ---- A Mac's app -----------------------------------------------------------
// A made-up program file for a Mac, small and with everything such a file must say
// about itself, so that this runs on every system. The Mac job of ci.yml makes a
// real one and asks Apple's own tool.
namespace {

template <class T>
void number(std::string& s, T n) { for (std::size_t i = 0; i < sizeof(T); ++i) s += static_cast<char>((n >> (8 * i)) & 0xFF); }
template <class T>
T read(const std::string& s, std::size_t at, bool big = false) {
    T n = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) n = static_cast<T>((n << 8) | static_cast<unsigned char>(s[at + (big ? i : sizeof(T) - 1 - i)]));
    return n;
}
std::string named(std::string s) { s.resize(16, '\0'); return s; }

// Where the numbers are that change when files are added.
constexpr std::size_t kSegment = 32 + 72, kNames = kSegment + 72, kSignature = kNames + 24, kEntriesEnd = kSignature + 16;

std::string macProgram(bool with_signature = true) {
    // The mark of this test program, which is as naab-lang's.
    const std::string self = slurp(naab::platform::executablePath());
    const std::size_t at = self.find(std::string("NAAb-app") + "-mark");
    if (at == std::string::npos) return "";
    const std::string code = std::string(40000, 'c') + self.substr(at, 64) + std::string(1000, 'd');
    const std::string names = "\0_main\0", signature(50, 's');
    const std::uint64_t names_at = kEntriesEnd + code.size(), names_end = names_at + 8;
    const std::uint64_t signature_at = (names_end + 15) / 16 * 16, size = signature_at + signature.size();
    std::string f;
    for (const std::uint32_t n : {0xFEEDFACFu, 0x0100000Cu, 0u, 2u, with_signature ? 4u : 3u, 184u, 0u, 0u}) number(f, n);
    const auto segment = [&](const std::string& name, std::uint64_t begin, std::uint64_t length) {
        number(f, std::uint32_t{0x19}); number(f, std::uint32_t{72}); f += named(name);
        for (const std::uint64_t n : {begin, (length + 16383) / 16384 * 16384, begin, length}) number(f, n);
        f += std::string(16, '\0');
    };
    segment("__TEXT", 0, names_at);
    segment("__LINKEDIT", names_at, size - names_at);
    for (const std::uint32_t n : {2u, 24u, 0u, 0u, static_cast<std::uint32_t>(names_at), 8u}) number(f, n);
    for (const std::uint32_t n : {with_signature ? 0x1Du : 0x26u, 16u, static_cast<std::uint32_t>(signature_at), 50u}) number(f, n);
    f += code + std::string(names, 0, 8);
    f.resize(names_end, '\0');
    f.resize(signature_at, '\0');
    return f + signature;
}

class MacApp : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() / ("naab_mac_" + std::to_string(std::random_device{}()));
        fs::create_directories(dir_);
        spill(dir_ / "naab", macProgram());
        const auto plain = naab::app::openFile((dir_ / "naab").string());
        ASSERT_EQ(plain.why, "it is NAAb itself, with nothing added");
        contents_ = sample();
        contents_.data["prices.csv"] = std::string(20000, 'p');   // more than one page of memory
        contents_.naab_sha256 = plain.engine_sha256;
        std::string error;
        ASSERT_TRUE(naab::app::write((dir_ / "naab").string(), naab::app::pack(contents_), (dir_ / "app").string(), error)) << error;
    }
    void TearDown() override { fs::remove_all(dir_); }
    Opened open(const std::string& bytes) {
        spill(dir_ / "x", bytes);
        return naab::app::openFile((dir_ / "x").string());
    }
    fs::path dir_;
    Contents contents_;
};

}  // namespace

TEST_F(MacApp, HoldsItsFilesBeforeASignatureThatFits) {
    const auto o = naab::app::openFile((dir_ / "app").string());
    ASSERT_EQ(o.what, Opened::What::App) << o.why;
    EXPECT_EQ(o.contents.files, sample().files);

    const std::string app = slurp(dir_ / "app");
    const std::size_t at = read<std::uint32_t>(app, kSignature + 8), size = read<std::uint32_t>(app, kSignature + 12);
    ASSERT_EQ(at + size, app.size());
    EXPECT_EQ(at % 16, 0u);
    const auto begin = read<std::uint64_t>(app, kSegment + 40), length = read<std::uint64_t>(app, kSegment + 48);
    EXPECT_EQ(begin + length, app.size());
    EXPECT_EQ(read<std::uint64_t>(app, kSegment + 32), (length + 16383) / 16384 * 16384);
    EXPECT_EQ(read<std::uint32_t>(app, kNames + 16) + read<std::uint32_t>(app, kNames + 20), at);

    const std::string s = app.substr(at);
    EXPECT_EQ(read<std::uint32_t>(s, 0, true), 0xFADE0CC0u);
    EXPECT_EQ(read<std::uint32_t>(s, 4, true), size);
    const std::string d = s.substr(read<std::uint32_t>(s, 16, true));
    EXPECT_EQ(read<std::uint32_t>(d, 0, true), 0xFADE0C02u);
    EXPECT_EQ(read<std::uint32_t>(d, 4, true), d.size());
    EXPECT_EQ(read<std::uint32_t>(d, 32, true), at);   // it covers all before it
    const std::size_t hashes = read<std::uint32_t>(d, 16, true), pages = read<std::uint32_t>(d, 28, true);
    ASSERT_EQ(pages, (at + 4095) / 4096);
    ASSERT_EQ(hashes + 32 * pages, d.size());
    EXPECT_EQ(std::string(d.c_str() + read<std::uint32_t>(d, 20, true)), "naab-app");
    for (std::size_t i = 0; i < pages; ++i) {
        std::string hex;
        for (const char c : d.substr(hashes + 32 * i, 32)) {
            char two[3];
            std::snprintf(two, sizeof two, "%02x", static_cast<unsigned char>(c));
            hex += two;
        }
        EXPECT_EQ(hex, naab::security::CryptoUtils::sha256(app.substr(i * 4096, std::min<std::size_t>(4096, at - i * 4096)))) << i;
    }
}

TEST_F(MacApp, CutChangedOrLongerIsDamaged) {
    const std::string whole = slurp(dir_ / "app");
    ASSERT_EQ(open(whole).what, Opened::What::App);
    EXPECT_EQ(open(whole.substr(0, whole.size() - 1)).what, Opened::What::Damaged);
    EXPECT_EQ(open(whole.substr(0, kEntriesEnd + 40000 + 64)).what, Opened::What::Damaged);   // right after the mark
    EXPECT_EQ(open(whole + "x").what, Opened::What::Damaged);
    // A length of the names that is 8 less leaves a gap a Mac may start with.
    std::string gap = whole, less;
    number(less, read<std::uint32_t>(whole, kNames + 20) - 8);
    EXPECT_EQ(open(gap.replace(kNames + 20, 4, less)).what, Opened::What::Damaged);
    // Every byte before the signature; what is after it is the Mac's to judge.
    const std::size_t end = read<std::uint32_t>(whole, kSignature + 8);
    std::vector<std::size_t> places{40000, kEntriesEnd, end - 1};
    for (std::size_t i = 0; i < kEntriesEnd; ++i) places.push_back(i);
    for (std::size_t i = end - naab::app::pack(contents_).size() - 40; i < end; i += 61) places.push_back(i);
    for (const std::size_t i : places) {
        std::string one = whole;
        one[i] = static_cast<char>(one[i] ^ 1);
        EXPECT_NE(open(one).what, Opened::What::App) << i;
    }
}

// A Mac's own tool may sign it again, in somebody's name: another signature of
// another length, and the numbers that say so.
TEST_F(MacApp, SignedAgainItIsTheSameApp) {
    std::string app = slurp(dir_ / "app");
    const std::size_t at = read<std::uint32_t>(app, kSignature + 8);
    app = app.substr(0, at) + std::string(9000, 'D');
    std::string size, length;
    number(size, std::uint32_t{9000});
    const std::uint64_t all = app.size() - read<std::uint64_t>(app, kSegment + 40);
    number(length, (all + 16383) / 16384 * 16384);
    app.replace(kSignature + 12, 4, size);
    app.replace(kSegment + 32, 8, length);
    length.clear();
    number(length, all);
    app.replace(kSegment + 48, 8, length);
    EXPECT_EQ(open(app).what, Opened::What::App) << open(app).why;
}

TEST_F(MacApp, AProgramWithoutASignatureIsLeftAlone) {
    spill(dir_ / "bare", macProgram(false));
    std::string error;
    EXPECT_FALSE(naab::app::write((dir_ / "bare").string(), "data", (dir_ / "z").string(), error));
    EXPECT_NE(error.find("not signed"), std::string::npos) << error;
    EXPECT_FALSE(fs::exists(dir_ / "z"));
}

TEST(AppContents, ThisProgramIsNotAnApp) {
    EXPECT_EQ(naab::app::openSelf().what, Opened::What::NotAnApp);
}

// The reader answers for the whole process once it is told it is an app, so these
// run in a child.
TEST(PackedFiles, AnswerFromTheAppAlone) {
    const auto child = [] {
        using namespace naab::project;
        const auto dir = fs::temp_directory_path() / ("naab_packed_" + std::to_string(std::random_device{}()));
        fs::create_directories(dir);
        const std::string root = (dir / "app").string();
        const auto c = sample();
        if (inApp() || isPacked(root)) std::_Exit(10);
        runFrom({root, c.files, c.rules, c.imports});
        int rc = 0;
        const auto expect = [&](bool ok, int code) { if (!ok && rc == 0) rc = code; };
        expect(inApp() && appFile() == root, 11);
        expect(isPacked(root) && isPacked(root + "/x") && !isPacked(root + "x") && !isPacked(dir.string()), 12);
        expect(packedRules() == root + "/govern.json", 13);
        expect(readBytes(root + "/lib/x.naab") == c.files.at("lib/x.naab"), 14);
        expect(readBytes(root + "/lib/x.naab", 1) == "a", 15);
        expect(readModule(root + "/lib/x.naab").has_value(), 16);
        expect(!readText(root + "/absent") && !readModule(root + "/absent") && !isSigned(packedRules()), 17);
        expect(packedImport(root + "/bots", "../lib/x") == root + "/lib/x.naab", 18);
        expect(!packedImport(root, "../lib/x") && !packedImport(dir.string(), "../lib/x"), 19);
        expect(packedParentRules(root) == root + "/.rules/1/base.json", 20);
        expect(!packedParentRules(root + "/.rules/1") && !packedParentRules(root + "/bots"), 21);
        // A real folder of that name changes nothing: the app is asked, not the disk.
        fs::create_directories(root + "/lib");
        spill(root + "/lib/x.naab", "from the disk");
        spill(root + "/lib/y.naab", "from the disk");
        expect(readBytes(root + "/lib/x.naab") == c.files.at("lib/x.naab") && !readBytes(root + "/lib/y.naab"), 22);
        spill(dir / "other", "a file of the user's");
        expect(readBytes((dir / "other").string()) == "a file of the user's", 23);
        fs::remove_all(dir);
        std::_Exit(rc);
    };
    EXPECT_EXIT(child(), ::testing::ExitedWithCode(0), "");
}

TEST(PackedFiles, DataIsFoundByTheNamesAProgramUses) {
    const auto child = [] {
        using namespace naab::project;
        using Is = PackedName::Is;
        const auto dir = fs::canonical(fs::temp_directory_path()) / ("naab_packed_" + std::to_string(std::random_device{}()));
        fs::create_directories(dir / "home" / "data");
        fs::create_directories(dir / "home" / "p");
        spill(dir / "home" / "data" / "a.csv", "the user's");
        spill(dir / "home" / "p" / "more", "the user's");
        fs::current_path(dir / "home");
        const auto c = withData();
        if (packedData("data/a.csv")) std::_Exit(10);
        Packed app;
        app.root = (dir / "app").string(); app.files = c.files; app.rules = c.rules; app.imports = c.imports;
        app.data = c.data; app.data_folders = c.data_folders;
        runFrom(std::move(app));
        int rc = 0;
        const auto expect = [&](bool ok, int code) { if (!ok && rc == 0) rc = code; };
        const auto is = [](const std::string& name) { const auto at = packedData(name); return at ? std::optional(at->is) : std::nullopt; };
        const std::string home = fs::current_path().generic_string();
        for (const std::string name : {"data/a.csv", "./data/a.csv", "data//a.csv", "p/../data/a.csv", "data/./a.csv"}) {
            const auto at = packedData(name);
            expect(at && at->is == Is::File && at->bytes && *at->bytes == c.data.at("data/a.csv"), 11);
            expect(at && at->path == home + "/data/a.csv", 12);
        }
        expect(is(home + "/data/a.csv") == Is::File && is(home + "/../home/data/a.csv") == Is::File, 13);
        expect(is("p") == Is::Folder && is("p/") == Is::Folder && is("p/deep") == Is::Folder && is("p/empty") == Is::File, 14);
        const auto p = packedData("p");
        expect(p && p->names == std::vector<std::string>{"deep", "empty"}, 15);
        // Of a folder the app holds whole, it says what is not there too.
        expect(is("p/more") == Is::Nothing && is("p/deep/none") == Is::Nothing, 16);
        // The rest is the user's, and no other folder or start has the app's names.
        for (const std::string name : {"data", "data/other.csv", "data/a.csv2", "pp", "x/p/empty", "../p/empty", "../data/a.csv", ".", "", "/p/empty"})
            expect(!is(name), 17);
        expect(packedNamesIn("data") == std::vector<std::string>{"a.csv"} && packedNamesIn("other").empty(), 18);
        fs::current_path(dir);
        expect(!is("data/a.csv") && is("home/data/a.csv") == Is::File, 19);
#ifdef _WIN32
        expect(is("home\\DATA\\A.csv") == Is::File && is("HOME/P/MORE") == Is::Nothing, 20);
#else
        expect(!is("home/DATA/a.csv"), 20);
#endif
        // None of them is a file of the project: no module, no rules.
        expect(!readModule((dir / "app").string() + "/data/a.csv"), 21);
        fs::current_path(fs::temp_directory_path());
        fs::remove_all(dir);
        std::_Exit(rc);
    };
    EXPECT_EXIT(child(), ::testing::ExitedWithCode(0), "");
}
