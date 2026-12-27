// NAAb Module Resolver Implementation - Phase 3.1 & 3.2
// Resolves and loads NAAb modules from filesystem

#include "naab/module_resolver.h"
#include "naab/paths.h"
#include "naab/lexer.h"
#include "naab/parser.h"
#include "naab/project_files.h"
#include "naab/governance.h"   // A23/A25: gate module network + filesystem reads
#include "naab/sandbox.h"
#include "naab/curl_egress.h"
#include <fmt/core.h>
#include <mutex>
#include <shared_mutex>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <functional>
#include <cstdio>
#include <curl/curl.h>
#include <toml++/toml.h>

namespace naab {
namespace modules {

// ============================================================================
// ModuleCache Implementation
// ============================================================================

bool ModuleCache::has(const std::string& canonical_path) const {
    std::shared_lock lock(mutex_);
    return cache_.find(canonical_path) != cache_.end();
}

std::shared_ptr<Module> ModuleCache::get(const std::string& canonical_path) {
    std::shared_lock lock(mutex_);
    auto it = cache_.find(canonical_path);
    if (it != cache_.end()) {
        return it->second;
    }
    return nullptr;
}

void ModuleCache::put(const std::string& canonical_path, std::shared_ptr<Module> module) {
    std::unique_lock lock(mutex_);
    cache_[canonical_path] = std::move(module);
}

void ModuleCache::clear() {
    std::unique_lock lock(mutex_);
    cache_.clear();
}

std::vector<std::string> ModuleCache::getPaths() const {
    std::shared_lock lock(mutex_);
    std::vector<std::string> paths;
    paths.reserve(cache_.size());
    for (const auto& [path, _] : cache_) {
        paths.push_back(path);
    }
    return paths;
}

// ============================================================================
// CircularDependencyError Implementation
// ============================================================================

std::string CircularDependencyError::formatMessage(
    const std::string& path,
    const std::vector<std::string>& chain) {

    std::stringstream ss;
    ss << "Circular dependency detected:\n";

    for (size_t i = 0; i < chain.size(); ++i) {
        ss << "  " << (i + 1) << ". " << chain[i] << "\n";
    }

    ss << "  " << (chain.size() + 1) << ". " << path << " (circular!)";

    return ss.str();
}

// ============================================================================
// ModuleResolver Implementation
// ============================================================================

ModuleResolver::ModuleResolver() {
    initializeSearchPaths();
}

void ModuleResolver::initializeSearchPaths() {
    if (project::inApp()) return;  // an app's modules come from inside it (resolve())
    // Phase 3.2: Initialize default search paths

    // 1. Current directory naab_modules/ (will be added per-file)
    // 2. Global modules: ~/.naab/modules/
    {
        fs::path global_modules = fs::path(naab::paths::home()) / ".naab" / "modules";
        if (fs::exists(global_modules)) {
            search_paths_.push_back(global_modules);
        }
    }

    // 3. System modules: /usr/local/naab/modules/
    fs::path system_modules = "/usr/local/naab/modules";
    if (fs::exists(system_modules)) {
        search_paths_.push_back(system_modules);
    }
}

std::string ModuleResolver::canonicalizePath(const fs::path& path) {
    if (project::isPacked(path.string())) return path.string();
    try {
        return fs::canonical(path).string();
    } catch (const fs::filesystem_error&) {
        // If canonical fails, use absolute path
        return fs::absolute(path).string();
    }
}

// Helper: Check if a string looks like a URL
static bool isUrl(const std::string& spec) {
    return spec.substr(0, 8) == "https://" || spec.substr(0, 7) == "http://";
}

// V-DOS-003 (R24): hard cap on downloaded module size (10 MB).
static constexpr curl_off_t MAX_MODULE_DOWNLOAD_BYTES = 10LL * 1024 * 1024;

// Helper: Generate cache path from URL
static fs::path urlToCachePath(const std::string& url) {
    // Hash the URL for a unique cache filename
    std::hash<std::string> hasher;
    size_t hash = hasher(url);

    // V-DOS-003 (R24): extract filename defensively — strip BOTH POSIX and
    // Windows separators so that a URL like "http://evil/\..\..\evil.naab"
    // cannot escape the cache directory on Windows. The hash prefix already
    // guarantees filename uniqueness, so aggressive sanitization is safe.
    std::string filename;
    auto last_sep = url.find_last_of("/\\");
    if (last_sep != std::string::npos) {
        filename = url.substr(last_sep + 1);
    }
    // Replace any residual path-affecting characters
    for (char& c : filename) {
        if (c == '/' || c == '\\' || c == ':' || c == '\0') c = '_';
    }
    // Reject traversal sequences outright
    if (filename.find("..") != std::string::npos) {
        filename = "module";
    }
    // Ensure .naab extension
    if (filename.size() < 5 || filename.substr(filename.size() - 5) != ".naab") {
        filename += ".naab";
    }

    std::string home = naab::paths::home();
    fs::path cache_dir = fs::path(home) / ".naab" / "cache";
    return cache_dir / (std::to_string(hash) + "_" + filename);
}

// V-DOS-003 (R24): bounded write callback. Tracks cumulative bytes and aborts
// the transfer (by returning a short write count) once the 10 MB cap is hit.
// This is defense-in-depth on top of CURLOPT_MAXFILESIZE_LARGE, which only
// enforces the cap when the server advertises Content-Length.
struct BoundedCurlSink {
    std::ofstream* file;
    curl_off_t written = 0;
};

static size_t writeFileCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    auto* sink = static_cast<BoundedCurlSink*>(userp);
    if (sink->written >= MAX_MODULE_DOWNLOAD_BYTES) {
        return 0; // signal curl to abort
    }
    curl_off_t remaining = MAX_MODULE_DOWNLOAD_BYTES - sink->written;
    size_t writable = total;
    if (static_cast<curl_off_t>(writable) > remaining) {
        writable = static_cast<size_t>(remaining);
    }
    sink->file->write(static_cast<char*>(contents), static_cast<std::streamsize>(writable));
    sink->written += static_cast<curl_off_t>(writable);
    // Returning less than `total` signals curl to abort with CURLE_WRITE_ERROR.
    return writable;
}

// `governed`: the address gate applies exactly where checkUrlModuleGovernance()
// does -- an active governance engine. An ungoverned run imports as before.
static bool downloadUrl(const std::string& url, const fs::path& dest, bool governed) {
    // Create cache directory
    fs::create_directories(dest.parent_path());

    std::ofstream file(dest, std::ios::binary);
    if (!file.is_open()) return false;

    CURL* curl = curl_easy_init();
    if (!curl) { file.close(); return false; }

    BoundedCurlSink sink{&file, 0};

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeFileCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    // A module is code: only http(s), on the first request and on every hop.
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    // The proxy the process started with, never the live environment.
    naab::net::applySnapshotProxy(curl, url);
    naab::net::applySystemCa(curl);
    // isPrivateOrLoopbackHost() below reads the URL STRING; libcurl connects to
    // what the name RESOLVES to and follows redirects itself. Measured before
    // this gate, under an enforce config with network enabled: an import from
    // 127.0.0.1 was refused while the same module imported and ran from 127.1,
    // 2130706433 and 0x7f000001. #229 closed this for http.get with a
    // per-socket check and the import path kept its string check (A11, A23);
    // both now use the one gate (curl_egress.h), which sees only the resolved
    // address, on every hop.
    if (governed) curl_easy_setopt(curl, CURLOPT_OPENSOCKETFUNCTION, naab::net::refusePrivateOpenSocket);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "NAAb/1.0");
    // V-DOS-003 (R24): pre-flight size cap via Content-Length. The write
    // callback above enforces the same cap for chunked/unknown-length servers.
    curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, MAX_MODULE_DOWNLOAD_BYTES);

    CURLcode res = curl_easy_perform(curl);

    long response_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response_code);

    curl_easy_cleanup(curl);
    file.close();

    if (res != CURLE_OK || response_code < 200 || response_code >= 300) {
        fs::remove(dest);
        return false;
    }
    return true;
}

// A23: a URL module import is network egress that ends in code execution;
// downloadUrl() called libcurl with no gate. Route the URL through the same
// sandbox network posture http.get uses, BEFORE any download or cache hit.
static bool isPrivateOrLoopbackHost(const std::string& host) {
    if (host == "localhost" || host == "localhost.localdomain") return true;
    // A first-pass check on the URL string, for a clear message. It does not
    // see 127.1, octal or 32-bit forms, a name that resolves to a private
    // address, or a redirect; the per-socket gate in downloadUrl() does.
    unsigned a=0,b=0,c=0,d=0;
    if (sscanf(host.c_str(), "%u.%u.%u.%u", &a,&b,&c,&d) == 4) {
        if (a==127 || a==10 || a==0) return true;
        if (a==172 && b>=16 && b<=31) return true;
        if (a==192 && b==168) return true;
        if (a==169 && b==254) return true;
    }
    return false;
}

static void checkUrlModuleGovernance(const std::string& url) {
    auto* gov = governance::GovernanceEngine::getCurrent();
    if (!gov || !gov->isActive()) return;
    if (gov->getRules().capabilities.network.https_only && url.substr(0, 8) != "https://") {
        throw std::runtime_error(
            "Security: URL module import denied by governance\n\n"
            "  URL: " + url + "\n"
            "  capabilities.network.https_only is set; only https:// imports are allowed.\n");
    }
    bool is_https = url.substr(0, 8) == "https://";
    size_t hs = url.find("://"); hs = (hs == std::string::npos) ? 0 : hs + 3;
    size_t he = url.find_first_of(":/", hs);
    std::string host = (he == std::string::npos) ? url.substr(hs) : url.substr(hs, he - hs);
    int port = is_https ? 443 : 80;
    if (he != std::string::npos && url[he] == ':') {
        size_t pe = url.find('/', he + 1);
        try { port = std::stoi(url.substr(he + 1, pe == std::string::npos ? std::string::npos : pe - he - 1)); } catch (...) {}
    }
    if (!host.empty() && isPrivateOrLoopbackHost(host)) {
        throw std::runtime_error(
            "Security: URL module import to a private network denied\n\n"
            "  URL: " + url + "\n  Host: " + host + "\n\n"
            "  Imports from private, loopback, and link-local addresses are blocked (SSRF).\n");
    }
    auto* sandbox = security::ScopedSandbox::getCurrent();
    if (sandbox && !host.empty() && !sandbox->canConnect(host, port)) {
        throw std::runtime_error(
            "Security: URL module import denied by sandbox\n\n"
            "  URL: " + url + "\n  Host: " + host + "\n\n"
            "  The current sandbox does not permit network connections.\n");
    }
}

// Decision 25 (A192(a), Bundle 19): while a governance plugin loads, every
// place its imports look is recorded on the loading engine, so the program
// cannot create a lookalike there ahead of the real helper (no-op otherwise).
static void lookingFor(const fs::path& p) {
    if (governance::GovernanceEngine::loadingPluginsOnThisThread())
        governance::GovernanceEngine::notePluginLookupCandidate(p.string());
}

std::optional<fs::path> ModuleResolver::resolve(
    const std::string& module_spec,
    const fs::path& current_file_dir) {

    // In an app every import was settled when it was built. No disk is
    // searched: a module of the same name in the folder the app runs in, or in
    // the user's own ~/.naab/modules, would run under the author's rules.
    if (project::inApp()) {
        const auto packed = project::packedImport(current_file_dir.string(), module_spec);
        if (packed) return fs::path(*packed);
        return std::nullopt;
    }

    // 0. URL imports: download and cache
    if (isUrl(module_spec)) {
        // A23: gate before touching the cache or the network, so a poisoned
        // cache entry from an earlier permissive run cannot be replayed either.
        checkUrlModuleGovernance(module_spec);
        fs::path cached = urlToCachePath(module_spec);
        if (fs::exists(cached)) {
            return cached;  // Already cached
        }
        auto* gov = governance::GovernanceEngine::getCurrent();
        if (downloadUrl(module_spec, cached, gov && gov->isActive())) {
            return cached;
        }
        throw std::runtime_error(
            "Failed to download module: " + module_spec + "\n\n"
            "  Help: Check that the URL is correct and accessible.\n"
            "  Cache directory: ~/.naab/cache/\n");
    }

    // 1. Try relative path resolution
    auto relative = resolveRelative(module_spec, current_file_dir);
    if (relative) return relative;

    // 2. Try naab_modules/ resolution
    auto from_modules = resolveFromModules(module_spec, current_file_dir);
    if (from_modules) return from_modules;

    // 3. Try global modules
    auto from_global = resolveFromGlobal(module_spec);
    if (from_global) return from_global;

    // 4. Try system modules
    auto from_system = resolveFromSystem(module_spec);
    if (from_system) return from_system;

    // 5. Try custom search paths
    for (const auto& search_path : search_paths_) {
        fs::path candidate = search_path / module_spec;
        lookingFor(candidate);
        if (fs::exists(candidate) && fs::is_regular_file(candidate)) {
            return candidate;
        }

        // Try with .naab extension
        fs::path with_ext = search_path / (module_spec + ".naab");
        lookingFor(with_ext);
        if (fs::exists(with_ext) && fs::is_regular_file(with_ext)) {
            return with_ext;
        }
    }

    return std::nullopt;
}

std::optional<fs::path> ModuleResolver::resolveRelative(
    const std::string& spec,
    const fs::path& current_dir) {

    // First try paths starting with ./ or ../
    if (spec.rfind("./", 0) == 0 || spec.rfind("../", 0) == 0) {
        fs::path candidate = current_dir / spec;

        // Try exact path
        lookingFor(candidate);
        if (fs::exists(candidate) && fs::is_regular_file(candidate)) {
            return candidate;
        }

        // Try with .naab extension
        fs::path with_ext = fs::path(candidate.string() + ".naab");
        lookingFor(with_ext);
        if (fs::exists(with_ext) && fs::is_regular_file(with_ext)) {
            return with_ext;
        }

        return std::nullopt;
    }

    // Also try bare relative paths (e.g., "modules/logger.naab")
    // These are resolved relative to the current file's directory
    fs::path candidate = current_dir / spec;
    lookingFor(candidate);
    if (fs::exists(candidate) && fs::is_regular_file(candidate)) {
        return candidate;
    }

    // Try with .naab extension
    fs::path with_ext = fs::path(candidate.string() + ".naab");
    lookingFor(with_ext);
    if (fs::exists(with_ext) && fs::is_regular_file(with_ext)) {
        return with_ext;
    }

    return std::nullopt;
}

std::optional<fs::path> ModuleResolver::resolveFromModules(
    const std::string& spec,
    const fs::path& current_dir) {

    // Don't try naab_modules for relative paths
    if (spec.rfind("./", 0) == 0 || spec.rfind("../", 0) == 0) {
        return std::nullopt;
    }

    // Search current directory and parents
    fs::path dir = current_dir;

    while (true) {
        fs::path naab_modules = dir / "naab_modules";
        // Recorded whether or not naab_modules/ exists yet: a program that
        // creates it with a lookalike inside is the case this guards. The
        // package-directory form (naab_modules/<spec>/...) is covered by
        // recording the directory itself, which protects everything under it.
        lookingFor(naab_modules / spec);
        lookingFor(naab_modules / (spec + ".naab"));

        if (fs::exists(naab_modules) && fs::is_directory(naab_modules)) {
            fs::path candidate = naab_modules / spec;

            if (fs::exists(candidate) && fs::is_regular_file(candidate)) {
                return candidate;
            }

            // Try with .naab extension
            fs::path with_ext = naab_modules / (spec + ".naab");
            if (fs::exists(with_ext) && fs::is_regular_file(with_ext)) {
                return with_ext;
            }

            // Check for package directory with naab.toml
            if (fs::exists(candidate) && fs::is_directory(candidate)) {
                fs::path manifest = candidate / "naab.toml";
                if (fs::exists(manifest)) {
                    try {
                        auto config = toml::parse_file(manifest.string());
                        auto main_file = config["exports"]["main"].value_or(std::string("src/lib.naab"));
                        fs::path entry = candidate / main_file;
                        if (fs::exists(entry)) return entry;
                    } catch (...) {
                        // If TOML parse fails, fall through to defaults
                    }
                }
                // Fallback: look for common entry point names
                for (const char* name : {"src/lib.naab", "lib.naab", "index.naab", "main.naab"}) {
                    fs::path entry = candidate / name;
                    if (fs::exists(entry)) return entry;
                }
            }
        }

        // Move to parent directory
        if (dir == dir.parent_path()) {
            break;  // Reached root
        }
        dir = dir.parent_path();
    }

    return std::nullopt;
}

std::optional<fs::path> ModuleResolver::resolveFromGlobal(const std::string& spec) {
    const std::string home = naab::paths::home();
    if (home == ".") {
        return std::nullopt;
    }

    fs::path global_modules = fs::path(home) / ".naab" / "modules";
    lookingFor(global_modules / spec);
    lookingFor(global_modules / (spec + ".naab"));

    if (!fs::exists(global_modules)) {
        return std::nullopt;
    }

    fs::path candidate = global_modules / spec;
    if (fs::exists(candidate) && fs::is_regular_file(candidate)) {
        return candidate;
    }

    fs::path with_ext = global_modules / (spec + ".naab");
    if (fs::exists(with_ext) && fs::is_regular_file(with_ext)) {
        return with_ext;
    }

    return std::nullopt;
}

std::optional<fs::path> ModuleResolver::resolveFromSystem(const std::string& spec) {
    fs::path system_modules = "/usr/local/naab/modules";
    lookingFor(system_modules / spec);
    lookingFor(system_modules / (spec + ".naab"));

    if (!fs::exists(system_modules)) {
        return std::nullopt;
    }

    fs::path candidate = system_modules / spec;
    if (fs::exists(candidate) && fs::is_regular_file(candidate)) {
        return candidate;
    }

    fs::path with_ext = system_modules / (spec + ".naab");
    if (fs::exists(with_ext) && fs::is_regular_file(with_ext)) {
        return with_ext;
    }

    return std::nullopt;
}

std::unique_ptr<ast::Program> ModuleResolver::parseModuleFile(const fs::path& path,
                                                              std::string* source_out) {
    // A25: a module read is a filesystem read and must obey the same governance
    // as file.read(). Gate at the one point every engine's import path reaches
    // to read bytes from disk, so `import "x.naab"` cannot bypass
    // capabilities.filesystem.mode:none / blocked_paths. A governance plugin
    // file is the operator's, not the program's import (A116).
    const bool operator_plugin = governance::GovernanceEngine::loadingPluginsOnThisThread();
    // A module inside an app is not a file of the folder it runs in, which is
    // what the path rules are about: `allowed_paths: ["./out"]` would refuse the
    // app's own modules. naab-lang build loaded it under these same gates, so
    // an app holds none that its project was not allowed to read.
    const bool packed = project::isPacked(path.string());
    // Decision 25: a file a plugin load reads is protected like the plugin.
    if (operator_plugin) governance::GovernanceEngine::notePluginModuleRead(path.string());
    if (auto* gov = governance::GovernanceEngine::getCurrent();
        gov && gov->isActive() && !operator_plugin && !packed) {
        // The capability manifest pins modules (Bundle 11 PR 2): an unlisted
        // module is refused as a module, before the path gate.
        std::string m_err = gov->checkManifestModule(path.string(), nullptr);
        if (!m_err.empty()) throw std::runtime_error(m_err);
        std::string fs_err = gov->checkFilesystemAllowed("read");
        if (!fs_err.empty()) throw std::runtime_error(fs_err);
        std::string path_err = gov->checkPathAccess(path.string(), "read");
        if (!path_err.empty()) throw std::runtime_error(path_err);
    }

    // V-RT-014 (R24): size-cap the read and reject symlinks (e.g. a malicious
    // workspace symlinking utils.naab -> /dev/zero would OOM the loader).
    auto src = naab::project::readModule(path.string());
    if (!src) {
        throw std::runtime_error("Failed to open module file: " + path.string());
    }
    std::string source = std::move(*src);
    // ... and a listed one must be the text the manifest approved.
    if (auto* gov = governance::GovernanceEngine::getCurrent();
        gov && gov->isActive() && !operator_plugin && !packed) {
        std::string m_err = gov->checkManifestModule(path.string(), &source);
        if (!m_err.empty()) throw std::runtime_error(m_err);
    }

    // Lex and parse
    lexer::Lexer lexer(source);
    auto tokens = lexer.tokenize();

    parser::Parser parser(tokens);
    parser.setSource(source, path.string());

    auto program = parser.parseProgram();
    if (source_out) *source_out = std::move(source);
    return program;
}

std::shared_ptr<Module> ModuleResolver::loadModule(const fs::path& module_path) {
    std::string canonical = canonicalizePath(module_path);

    // Check if already loaded
    if (cache_.has(canonical)) {
        return cache_.get(canonical);
    }

    // Check for circular dependency
    if (isInImportStack(canonical)) {
        throw CircularDependencyError(canonical, import_stack_);
    }

    // Push to import stack
    pushImportStack(canonical);

    try {
        // Create module
        auto module = std::make_shared<Module>(canonical);

        // Parse module
        module->ast = parseModuleFile(module_path, &module->source);
        module->is_loaded = true;

        // Cache it
        cache_.put(canonical, module);

        // Pop from stack
        popImportStack();

        return module;

    } catch (...) {
        popImportStack();
        throw;
    }
}

std::shared_ptr<Module> ModuleResolver::getModule(const std::string& canonical_path) {
    return cache_.get(canonical_path);
}

void ModuleResolver::addSearchPath(const fs::path& path) {
    if (fs::exists(path) && fs::is_directory(path)) {
        search_paths_.push_back(path);
    }
}

void ModuleResolver::pushImportStack(const std::string& module_path) {
    import_stack_.push_back(module_path);
}

void ModuleResolver::popImportStack() {
    if (!import_stack_.empty()) {
        import_stack_.pop_back();
    }
}

bool ModuleResolver::isInImportStack(const std::string& module_path) const {
    return std::find(import_stack_.begin(), import_stack_.end(), module_path)
           != import_stack_.end();
}

// ============================================================================
// ModuleConfig Implementation
// ============================================================================

std::optional<ModuleConfig> ModuleConfig::loadFrom(const fs::path& config_file) {
    if (!fs::exists(config_file)) {
        return std::nullopt;
    }

    std::ifstream file(config_file);
    if (!file.is_open()) {
        return std::nullopt;
    }

    ModuleConfig config;
    std::string line;

    while (std::getline(file, line)) {
        // Skip empty lines and comments
        if (line.empty() || line[0] == '#') {
            continue;
        }

        // Parse key=value format
        size_t eq_pos = line.find('=');
        if (eq_pos == std::string::npos) {
            continue;
        }

        std::string key = line.substr(0, eq_pos);
        std::string value = line.substr(eq_pos + 1);

        // Trim whitespace
        key.erase(0, key.find_first_not_of(" \t"));
        key.erase(key.find_last_not_of(" \t") + 1);
        value.erase(0, value.find_first_not_of(" \t"));
        value.erase(value.find_last_not_of(" \t") + 1);

        if (key == "module_path") {
            config.custom_paths.push_back(value);
        } else if (key.find("alias.") == 0) {
            std::string alias_name = key.substr(6);
            config.path_aliases[alias_name] = value;
        }
    }

    return config;
}

std::optional<ModuleConfig> ModuleConfig::findAndLoad(const fs::path& start_dir) {
    fs::path dir = start_dir;

    while (true) {
        fs::path config_file = dir / ".naabrc";

        if (fs::exists(config_file)) {
            return loadFrom(config_file);
        }

        // Move to parent
        if (dir == dir.parent_path()) {
            break;  // Reached root
        }
        dir = dir.parent_path();
    }

    return std::nullopt;
}

} // namespace modules
} // namespace naab
