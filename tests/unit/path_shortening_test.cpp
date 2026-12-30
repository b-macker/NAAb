// ErrorSanitizer::sanitizeFilePaths() (A408): a path with a home or system
// folder in it is shown as its last three parts, the whole path, wherever in it
// that folder is. It used to cut out the part from "/home/" on and join what was
// left on both sides: "/tmp/X/home/ann/shop/a.naab" read "/tmp/Xann/shop/a.naab",
// a path that never was.
#include "naab/error_sanitizer.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <random>
#include <regex>
#include <string>
#include <vector>

namespace {

std::string shown(const std::string& text) { return naab::error::ErrorSanitizer::sanitizeFilePaths(text); }

struct Case { const char* text; const char* want; };

TEST(PathShortening, APathThatBeginsWithTheFolderIsShownAsBefore) {
    const Case cases[] = {
        {"/home/ann/shop/src/a.naab", "shop/src/a.naab"},
        {"/home/ann/a.naab", "home/ann/a.naab"},
        {"/usr/share/naab/note.md", "share/naab/note.md"},
        {"/data/data/com.termux/files/usr/tmp/x.naab", "usr/tmp/x.naab"},
        {"Failed to open: /home/ann/p/q/r.txt (not found)", "Failed to open: p/q/r.txt (not found)"},
        {"/home/ann/p/q/r.txt:12:3", "p/q/r.txt:12:3"},
        {"no path here", "no path here"},
        {"/home/", "/home/"},
        {"/opt/shop/a.naab", "/opt/shop/a.naab"},
    };
    for (const auto& c : cases) EXPECT_EQ(shown(c.text), c.want) << c.text;
}

TEST(PathShortening, AFolderInTheMiddleShortensTheWholePath) {
    const Case cases[] = {
        {"/tmp/X/home/ann/shop/a.naab", "ann/shop/a.naab"},
        {"/var/home/ann/shop/src/a.naab", "shop/src/a.naab"},
        {"/data/data/com.termux/files/home/tests/try-3/run-7/work/09-other", "run-7/work/09-other"},
        {"../../home/ann/shop/src/a.naab", "shop/src/a.naab"},
        {"src/home/index.js", "src/home/index.js"},             // three parts: nothing to take out
        {"  Allowed (resolved): /tmp/X/home/ann/shop", "  Allowed (resolved): home/ann/shop"},
        {"/srv/home/ann", "srv/home/ann"},
    };
    for (const auto& c : cases) EXPECT_EQ(shown(c.text), c.want) << c.text;
}

TEST(PathShortening, WhatStandsBeforeThePathStays) {
    const Case cases[] = {
        {"cannot open '/tmp/X/home/ann/shop/a.naab'", "cannot open 'ann/shop/a.naab'"},
        {"file=/tmp/X/home/ann/shop/a.naab", "file=ann/shop/a.naab"},
        {"file.read(\"/tmp/X/home/ann/shop/a.naab\", ...)", "file.read(\"ann/shop/a.naab\", ...)"},
        {"(/tmp/X/home/ann/shop/a.naab", "(ann/shop/a.naab"},
        {"'src/home/a/b/c.js'", "'a/b/c.js'"},
        {"/tmp/a=b/home/ann/shop/src/a.naab", "shop/src/a.naab"},   // the '=' is in a folder's name
        {"D:/a/msys64/home/ann/shop/a.naab", "ann/shop/a.naab"},    // the drive goes with its path
        {"see /tmp/X/home/ann/p/a.txt and /usr/local/share/y/b.txt", "see ann/p/a.txt and share/y/b.txt"},
    };
    for (const auto& c : cases) EXPECT_EQ(shown(c.text), c.want) << c.text;
}

// Two ways to write a path in one word: nobody can say where which begins.
TEST(PathShortening, TwoPathsInOneWordAreNotShown) {
    EXPECT_EQ(shown("cannot open C:\\Users\\ann\\C:\\Users\\bob\\x.txt here"), "cannot open ... here");
    EXPECT_EQ(shown("cannot open /home/ann/p/C:\\Users\\bob\\x.txt here"), "cannot open ... here");
}

// The address of a web page is no path, and its host was always shown.
TEST(PathShortening, AWebAddressKeepsItsHost) {
    const Case cases[] = {
        {"https://example.com/home/ann/shop/src/a.html", "https://example.com/.../shop/src/a.html"},
        {"https://example.com/home/ann", "https://example.com/home/ann"},
        {"http://localhost:8080/usr/a/b/c", "http://localhost:8080/.../a/b/c"},
        {"https://example.com/about/a/b/c", "https://example.com/about/a/b/c"},
    };
    for (const auto& c : cases) EXPECT_EQ(shown(c.text), c.want) << c.text;
}

TEST(PathShortening, DoneTwiceItIsTheSame) {
    // The writer of a record shortens a text whose hash was taken after shortening it.
    for (const char* text : {"/tmp/X/home/ann/shop/a.naab", "/var/usr/home/ann", "a/home/usr/lib/x",
                             "/data/data/a/usr/home/b/c", "https://h/home/a/b/c/d/e"})
        EXPECT_EQ(shown(shown(text)), shown(text)) << text;
}

// What it did before: the code of 19af982e as it was, for std::regex. Not to be
// brought up to date, because it is the measure.
std::string shownBefore(std::string sanitized) {
    static const std::vector<std::regex> prefix_patterns = [] {
        std::vector<std::regex> all;
        for (const char* prefix : {"/home/", "/usr/", R"(C:\\Users\\)", R"(C:\\Program Files\\)", "/data/data/"})
            all.emplace_back(std::string(prefix) + R"([^\s:]+)");
        return all;
    }();
    for (const auto& prefix_pattern : prefix_patterns) {
        std::string result;
        auto it = sanitized.cbegin();
        std::smatch m;
        while (std::regex_search(it, sanitized.cend(), m, prefix_pattern)) {
            result.append(it, m[0].first);
            std::filesystem::path fs_path(m[0].str());
            std::filesystem::path relative_path;
            int components = 0;
            for (auto pit = fs_path.end(); pit != fs_path.begin() && components < 3; --pit) {
                if (pit != fs_path.end()) {
                    relative_path = components == 0 ? *pit : *pit / relative_path;
                    components++;
                }
            }
            result += m[0].str().find('\\') == std::string::npos ? relative_path.generic_string()
                                                                  : relative_path.string();
            it = m[0].second;
        }
        result.append(it, sanitized.cend());
        sanitized = std::move(result);
    }
    return sanitized;
}

// Every ordinary part has a name of its own ("n3q"), so one that is shown is found.
TEST(PathShortening, NoPartIsShownThatWasNotShownBefore) {
    ASSERT_EQ(shownBefore("/tmp/X/home/ann/shop/a.naab"), "/tmp/Xann/shop/a.naab");   // the measure is the old one
    const std::vector<std::string> bits = {
        "/", "/", "/", "home", "usr", "data/data", "/home/", "/usr/", "/data/data/", "C:\\Users\\",
        "C:\\Program Files\\", "\\", ":", " ", "\n", "'", "\"", "(", "=", ",", "//", "https://", "file:///",
        "D:/", "..", ".", "~", "a", "9"};
    std::mt19937 rng(408);
    int hid = 0, less = 0;
    for (int round = 0; round < 20000; ++round) {
        std::vector<std::string> own;
        std::string text;
        for (int i = 0, n = 2 + static_cast<int>(rng() % 13); i < n; ++i) {
            if (rng() % 5 < 2) {
                own.push_back("n" + std::to_string(i) + "q");
                text += own.back();
            } else {
                text += bits[rng() % bits.size()];
            }
            if (rng() % 2) text += "/";
        }
        const std::string before = shownBefore(text), now = shown(text);
        for (const auto& name : own) {
            const bool was = before.find(name) != std::string::npos, is = now.find(name) != std::string::npos;
            ASSERT_FALSE(is && !was) << text << "\n  before: " << before << "\n  now:    " << now;
            hid += !is;
            less += was && !is;
        }
        ASSERT_EQ(shown(now), now) << text;   // done twice it is the same
    }
    EXPECT_GT(hid, 0);    // the test can tell: parts are hidden,
    EXPECT_GT(less, 0);   // and some of what was shown is not any more
}

}  // namespace
