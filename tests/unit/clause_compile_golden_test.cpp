// The bytecode of contract clauses, pinned (Bundle 23 PR 2, the plan's step 1).
//
// PR 2 factors the clause compiler (Compiler::compileClause) and the clause
// evaluator (VM::evaluateClause) out of the contract code, so pipeline shapes
// compile their requires/ensures the same way. A factoring must change no
// program: this test compiles programs with contract clauses and compares the
// disassembly of EVERY function the compiler made -- each clause's own
// function included -- with a golden captured from the compiler BEFORE the
// factoring (tests/unit/golden/clause_compile.txt). NAAB_UPDATE_GOLDEN=1
// rewrites the golden; only do that on a commit whose compiler you trust.
#include "naab/compiler.h"
#include "naab/governance.h"
#include "naab/lexer.h"
#include "naab/parser.h"
#include "naab/vm.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace {

#ifndef NAAB_SOURCE_DIR
#define NAAB_SOURCE_DIR "."
#endif

const char* kConfig = R"CFG({
  "mode": "enforce",
  "contracts": {
    "level": "hard",
    "functions": {
      "clamp":   {"requires": ["lo <= hi", "type(x) == \"int\""], "ensures": ["result >= lo && result <= hi"]},
      "keys_of": {"requires": ["len(d) > 0"], "ensures": ["len(result) == len(d)", "d[\"k\"] ?? true"]},
      "pick":    {"requires": ["\"a\" in opts || opts == []"], "ensures": ["result != null"]}
    }
  }
})CFG";

const char* kProgram = R"SRC(fn clamp(x, lo, hi) {
    if x < lo { return lo }
    if x > hi { return hi }
    return x
}
fn keys_of(d) {
    return d.keys()
}
fn pick(opts) {
    if len(opts) == 0 { return "none" }
    return opts[0]
}
main {
    print(clamp(5, 1, 3))
    print(keys_of({"k": 1}))
    print(pick(["a"]))
}
)SRC";

std::string disassembleAll(const std::vector<std::unique_ptr<naab::vm::CompiledFunction>>& fns) {
    std::ostringstream out;
    for (size_t i = 0; i < fns.size(); ++i) {
        const auto& f = *fns[i];
        out << "### function " << i << " name=[" << f.name << "] arity=" << f.arity
            << " max_arity=" << f.max_arity << " requires=" << f.contract_requires.size()
            << " ensures=" << f.contract_ensures.size() << "\n";
        for (const auto& c : f.contract_requires) out << "  requires: " << c.text << "\n";
        for (const auto& c : f.contract_ensures) out << "  ensures: " << c.text << "\n";
        out << "  constants:";
        for (const auto& k : f.chunk.constants) out << " [" << k.getTypeName() << ":" << k.toString() << "]";
        out << "\n";
        testing::internal::CaptureStdout();
        naab::vm::disassembleChunk(f.chunk, f.name.empty() ? "<clause>" : f.name);
        out << testing::internal::GetCapturedStdout();
    }
    return out.str();
}

}  // namespace

TEST(ClauseCompileGolden, ContractClauseBytecodeIsUnchanged) {
    const fs::path dir = fs::temp_directory_path() / ("naab_clause_golden_" + std::to_string(::getpid()));
    fs::create_directories(dir);
    { std::ofstream(dir / "govern.json") << kConfig; }
    const char* old_trust = std::getenv("NAAB_TRUST_STORE_DIR");
    const std::string saved = old_trust ? old_trust : "";
    setenv("NAAB_TRUST_STORE_DIR", (dir / "no-trust").string().c_str(), 1);

    naab::governance::GovernanceEngine engine;
    ASSERT_TRUE(engine.loadFromFile((dir / "govern.json").string()));
    naab::lexer::Lexer lexer(kProgram);
    auto tokens = lexer.tokenize();
    naab::parser::Parser parser(tokens);
    auto program = parser.parseProgram();
    naab::vm::Compiler compiler;
    compiler.setGovernance(&engine);
    compiler.setSourceText(kProgram);
    compiler.compile(*program, "golden.naab");
    auto fns = compiler.takeCompiledFunctions();
    const std::string got = disassembleAll(fns);

    if (old_trust) setenv("NAAB_TRUST_STORE_DIR", saved.c_str(), 1); else unsetenv("NAAB_TRUST_STORE_DIR");
    std::error_code ec;
    fs::remove_all(dir, ec);

    // Controls: the clauses were compiled at all (a contract-less compile would
    // match an empty golden), and each kind is present.
    size_t clause_fns = 0;
    for (const auto& f : fns) clause_fns += f->contract_requires.size() + f->contract_ensures.size();
    ASSERT_EQ(clause_fns, 8u) << "the contracts did not attach -- the golden would compare nothing";

    const fs::path golden = fs::path(NAAB_SOURCE_DIR) / "tests/unit/golden/clause_compile.txt";
    if (const char* u = std::getenv("NAAB_UPDATE_GOLDEN"); u && std::string(u) == "1") {
        fs::create_directories(golden.parent_path());
        std::ofstream(golden, std::ios::binary) << got;
        GTEST_SKIP() << "golden written: " << golden;
    }
    std::ifstream in(golden, std::ios::binary);
    ASSERT_TRUE(in.good()) << "no golden at " << golden;
    std::stringstream want;
    want << in.rdbuf();
    EXPECT_EQ(got, want.str()) << "the clause compiler's output changed";
}
