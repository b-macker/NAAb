// A315: an `extends` child keeps what its parent sets in the sections the
// merge never named. mergeRules() copies a parent's settings one field at a
// time, so a section it does not name was the child's alone; applyExtendsFloor()
// now keeps each one at least as strict as the parent's. These cases read the
// merged rules; tests/governance_v4/test_extends_inherit.sh shows the same
// sections by what a run refuses (each beside the parent used directly).
//
// Kill table (each floor line in applyExtendsFloor removed, rebuilt, run):
//   K1 patch_check unions removed            -> PatchCheckPathsAreInherited
//   K2 api key/tls inheritance removed       -> ApiCredentialsAreInherited
//   K3 parent paths not made absolute        -> ParentFilesResolveAgainstTheParent
//   K4 transcript block removed              -> TranscriptIsInherited
//   K5 scorers block removed                 -> ScorersTakeTheStricterThresholds
//   K6 inherited_matrices not added          -> LanguageChoiceKeepsTheParentMatrix
//   K7 agent_id / default_env conflict passes -> AChildNamingAnotherRoleIsRefused
//   K8 environment conflict passes           -> AChildChangingAnEnvironmentIsRefused
//   K9 project_context both-enabled ignored  -> ProjectContextSkipsOnlyWhatBothSkip
//   K11 app.files union removed              -> TheFilesOfAnAppStayReadOnly
//   K10 meta agent-addition AND removed      -> AgentAdditionNeedsTheParent

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

#include "naab/governance.h"

namespace fs = std::filesystem;
using naab::governance::GovernanceEngine;

namespace {

class ExtendsInheritance : public ::testing::Test {
protected:
    fs::path dir_;
    std::string saved_trust_;
    bool had_trust_ = false;

    void SetUp() override {
        dir_ = fs::temp_directory_path() /
               ("naab_extinh_" + std::to_string(::getpid()) + "_" +
                ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(dir_);
        fs::create_directories(dir_ / "policies");
        if (const char* t = std::getenv("NAAB_TRUST_STORE_DIR")) { had_trust_ = true; saved_trust_ = t; }
        setenv("NAAB_TRUST_STORE_DIR", (dir_ / "no-trust").string().c_str(), 1);
    }
    void TearDown() override {
        if (had_trust_) setenv("NAAB_TRUST_STORE_DIR", saved_trust_.c_str(), 1);
        else unsetenv("NAAB_TRUST_STORE_DIR");
        fs::remove_all(dir_);
    }
    // parent at policies/base.json, child at govern.json extending it
    bool load(GovernanceEngine& e, const std::string& parent_extra, const std::string& child_extra) {
        std::ofstream(dir_ / "policies" / "base.json")
            << "{\"version\":\"5.0\",\"mode\":\"enforce\"" << parent_extra << "}";
        std::ofstream(dir_ / "govern.json")
            << "{\"version\":\"5.0\",\"mode\":\"enforce\",\"extends\":\"./policies/base.json\""
            << child_extra << "}";
        return e.loadFromFile((dir_ / "govern.json").string());
    }
};

}  // namespace

TEST_F(ExtendsInheritance, PatchCheckPathsAreInherited) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e, ",\"patch_check\":{\"protected_paths\":[\"schema.json\"],\"test_paths\":[\"spec/\"]}",
                     ",\"patch_check\":{\"protected_paths\":[\"other.json\"]}"));
    const auto& pc = e.getRules().patch_check;
    EXPECT_NE(std::find(pc.protected_paths.begin(), pc.protected_paths.end(), "schema.json"), pc.protected_paths.end());
    EXPECT_NE(std::find(pc.protected_paths.begin(), pc.protected_paths.end(), "other.json"), pc.protected_paths.end());
    const auto tp = pc.effectiveTestPaths();
    for (const char* p : {"tests/", "test/", "spec/"})
        EXPECT_NE(std::find(tp.begin(), tp.end(), p), tp.end()) << p;
}

// app.files are read only to the program (A395).
TEST_F(ExtendsInheritance, TheFilesOfAnAppStayReadOnly) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e, ",\"app\":{\"files\":[\"data/prices.csv\"]}", ",\"app\":{\"files\":[\"prompts/\"]}"));
    const auto& files = e.getRules().app_files;
    for (const char* p : {"data/prices.csv", "prompts/"})
        EXPECT_NE(std::find(files.begin(), files.end(), p), files.end()) << p;
}

TEST(PatchCheckConfig, ListedTestPathsAddToTheDefaults) {
    naab::governance::GovernanceRules::PatchCheckConfig pc;
    pc.test_paths = {"spec/"};
    const auto tp = pc.effectiveTestPaths();
    ASSERT_EQ(tp.size(), 3u);
    EXPECT_EQ(tp[0], "tests/");
    EXPECT_EQ(tp[1], "test/");
    EXPECT_EQ(tp[2], "spec/");
    pc.test_paths = {"test/"};  // a default listed again is not duplicated
    EXPECT_EQ(pc.effectiveTestPaths().size(), 2u);
}

TEST_F(ExtendsInheritance, ApiCredentialsAreInherited) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e, ",\"api\":{\"keys\":[{\"key\":\"k1\",\"name\":\"ops\",\"scopes\":[\"check\"]}],"
                        "\"tls_cert\":\"cert.pem\",\"tls_key\":\"key.pem\",\"mcp_guidance\":false}", ""));
    const auto& api = e.getRules().api;
    ASSERT_EQ(api.keys.size(), 1u);
    EXPECT_EQ(api.keys[0].name, "ops");
    EXPECT_FALSE(api.mcp_guidance);
    // A child with its own keys keeps them (it runs its own server).
    GovernanceEngine e2;
    ASSERT_TRUE(load(e2, ",\"api\":{\"keys\":[{\"key\":\"k1\",\"name\":\"ops\",\"scopes\":[\"check\"]}]}",
                     ",\"api\":{\"keys\":[{\"key\":\"k2\",\"name\":\"mine\",\"scopes\":[\"stats\"]}]}"));
    ASSERT_EQ(e2.getRules().api.keys.size(), 1u);
    EXPECT_EQ(e2.getRules().api.keys[0].name, "mine");
}

TEST_F(ExtendsInheritance, ParentFilesResolveAgainstTheParent) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e, ",\"api\":{\"tls_cert\":\"cert.pem\",\"tls_key\":\"key.pem\"},"
                        "\"governance_plugins\":[{\"file\":\"plug.naab\",\"rules\":[]}]", ""));
    const auto want_dir = fs::weakly_canonical(dir_ / "policies");
    const auto& r = e.getRules();
    ASSERT_EQ(r.governance_plugins.size(), 1u);
    EXPECT_EQ(fs::weakly_canonical(r.governance_plugins[0].file_path), want_dir / "plug.naab");
    EXPECT_EQ(fs::weakly_canonical(r.api.tls_cert_path), want_dir / "cert.pem");
    EXPECT_EQ(fs::weakly_canonical(r.api.tls_key_path), want_dir / "key.pem");
}

TEST_F(ExtendsInheritance, TranscriptIsInherited) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e, ",\"telemetry\":{\"transcript\":{\"enabled\":true,\"output_file\":\"tr.jsonl\",\"agents\":[\"a\"]}}",
                     ",\"telemetry\":{\"transcript\":{\"enabled\":true,\"agents\":[\"b\"]}}"));
    const auto& t = e.getRules().transcript;
    EXPECT_TRUE(t.enabled);
    EXPECT_EQ(t.output_file, "tr.jsonl");
    EXPECT_NE(std::find(t.agents.begin(), t.agents.end(), "a"), t.agents.end());
    EXPECT_NE(std::find(t.agents.begin(), t.agents.end(), "b"), t.agents.end());
    GovernanceEngine e2;  // a parent recording every agent keeps every agent recorded
    ASSERT_TRUE(load(e2, ",\"telemetry\":{\"transcript\":{\"enabled\":true,\"output_file\":\"tr.jsonl\"}}",
                     ",\"telemetry\":{\"transcript\":{\"enabled\":true,\"agents\":[\"b\"]}}"));
    EXPECT_TRUE(e2.getRules().transcript.agents.empty());
}

TEST_F(ExtendsInheritance, ScorersTakeTheStricterThresholds) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e, ",\"scorers\":{\"s\":{\"red_threshold\":25,\"yellow_threshold\":10},\"only_parent\":{}}",
                     ",\"scorers\":{\"s\":{\"red_threshold\":40,\"yellow_threshold\":5}}"));
    const auto& sc = e.getRules().scorers;
    const naab::governance::ScorerConfig* s = nullptr;
    bool parent_only = false;
    for (const auto& x : sc) { if (x.name == "s") s = &x; if (x.name == "only_parent") parent_only = true; }
    ASSERT_NE(s, nullptr);
    EXPECT_EQ(s->red_threshold, 25);
    EXPECT_EQ(s->yellow_threshold, 5);
    EXPECT_TRUE(parent_only);
}

TEST_F(ExtendsInheritance, LanguageChoiceKeepsTheParentMatrix) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e, ",\"polyglot_optimization\":{\"enforcement_level\":\"hard\","
                        "\"task_language_matrix\":{\"sorting\":{\"python\":90}}}",
                     ",\"polyglot_optimization\":{\"enforcement_level\":\"advisory\","
                        "\"task_language_matrix\":{\"sorting\":{\"python\":10}}}"));
    const auto& po = e.getRules().polyglot_optimization;
    EXPECT_EQ(po.enforcement_level, "hard");
    ASSERT_EQ(po.inherited_matrices.size(), 1u);
    EXPECT_EQ(po.inherited_matrices[0].at("sorting").at("python").score, 90);
}

TEST_F(ExtendsInheritance, AChildNamingAnotherRoleIsRefused) {
    GovernanceEngine ok;
    ASSERT_TRUE(load(ok, ",\"agents\":{\"r\":{\"shell_allowed\":false}},\"governance\":{\"agent_id\":\"r\",\"default_env\":\"prod\"},"
                         "\"environments\":{\"prod\":{\"mode\":\"enforce\"}}", ""));
    EXPECT_EQ(ok.getRules().agent_id_config, "r");
    EXPECT_EQ(ok.getRules().default_env, "prod");
    GovernanceEngine bad;
    EXPECT_FALSE(load(bad, ",\"agents\":{\"r\":{\"shell_allowed\":false},\"s\":{}},\"governance\":{\"agent_id\":\"r\"}",
                      ",\"governance\":{\"agent_id\":\"s\"}"));
    GovernanceEngine bad_env;
    EXPECT_FALSE(load(bad_env, ",\"governance\":{\"default_env\":\"prod\"},\"environments\":{\"prod\":{},\"dev\":{}}",
                      ",\"governance\":{\"default_env\":\"dev\"}"));
}

TEST_F(ExtendsInheritance, AChildChangingAnEnvironmentIsRefused) {
    GovernanceEngine add;  // a child may add keys and environments
    ASSERT_TRUE(load(add, ",\"environments\":{\"prod\":{\"mode\":\"enforce\"}}",
                     ",\"environments\":{\"prod\":{\"sandbox_level\":\"standard\"},\"ci\":{\"mode\":\"enforce\"}}"));
    const auto& env = add.getRules().environments;
    ASSERT_TRUE(env.count("prod"));
    EXPECT_EQ(env.at("prod").at("mode"), "enforce");
    EXPECT_TRUE(env.count("ci"));
    GovernanceEngine change;
    EXPECT_FALSE(load(change, ",\"environments\":{\"prod\":{\"mode\":\"enforce\"}}",
                      ",\"environments\":{\"prod\":{\"mode\":\"audit\"}}"));
}

TEST_F(ExtendsInheritance, ProjectContextSkipsOnlyWhatBothSkip) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e, ",\"project_context\":{\"enabled\":true,\"suppress_rules\":[\"a\"]}",
                     ",\"project_context\":{\"enabled\":true,\"suppress_rules\":[\"a\",\"b\"],\"dry_run\":true}"));
    const auto& pc = e.getRules().project_context;
    EXPECT_TRUE(pc.enabled);
    EXPECT_FALSE(pc.dry_run);
    ASSERT_EQ(pc.suppress_rules.size(), 1u);
    EXPECT_EQ(pc.suppress_rules[0], "a");
    GovernanceEngine off;  // a child that switches it off gets the parent's
    ASSERT_TRUE(load(off, ",\"project_context\":{\"enabled\":true}", ",\"project_context\":{\"enabled\":false}"));
    EXPECT_TRUE(off.getRules().project_context.enabled);
}

TEST_F(ExtendsInheritance, AgentAdditionNeedsTheParent) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e, "", ",\"meta\":{\"allow_agent_addition_mid_run\":true}"));
    EXPECT_FALSE(e.getRules().meta.allow_agent_addition_mid_run);
    GovernanceEngine both;
    ASSERT_TRUE(load(both, ",\"meta\":{\"allow_agent_addition_mid_run\":true}",
                     ",\"meta\":{\"allow_agent_addition_mid_run\":true}"));
    EXPECT_TRUE(both.getRules().meta.allow_agent_addition_mid_run);
}
