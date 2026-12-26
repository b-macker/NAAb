// The file format of an app made by naab-lang build (naab/app_image.h) and the
// names its files get from the reader (naab/project_files.h). What an app does
// when it runs is tests/cli/test_build_app.sh and tests/cli/test_sign_app.sh.

#include "naab/app_image.h"
#include "naab/crypto_utils.h"
#include "naab/project_files.h"
#include "naab/signed_text.h"

#include <gtest/gtest.h>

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
    EXPECT_EQ(back.signature, "");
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

TEST(AppContents, ThisProgramIsNotAnApp) {
    EXPECT_EQ(naab::app::openSelf().what, Opened::What::NotAnApp);
}

// The reader answers for the whole process once it is told it is an app, so this
// runs in a child.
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
