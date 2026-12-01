// config_registry_test.cpp — Unit tests for path-based mod config redirection
// Build: cmake --build build --target run_tests
#include "common/ini_util.hpp"
#include "runtime/config_registry.hpp"

#include <cstdio>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

static int g_passed = 0;
static int g_failed = 0;

#define TEST(name) \
    static void name(); \
    struct name##_runner { \
        name##_runner() { \
            std::printf("  [ RUN  ] %s\n", #name); \
            name(); \
            std::printf("  [  OK  ] %s\n", #name); \
            ++g_passed; \
        } \
    } name##_instance; \
    static void name()

#define EXPECT(cond) \
    do { \
        if (!(cond)) { \
            std::printf("  [ FAIL ] %s:%d  %s\n", __FILE__, __LINE__, #cond); \
            ++g_failed; \
        } \
    } while (0)

static fs::path makeMod(fs::path root, const std::string& id, const std::string& iniName)
{
    fs::path dir = root / id;
    fs::create_directories(dir);
    fs::path dll = dir / (id + ".dll");
    fs::path ini = dir / iniName;
    std::FILE* f = std::fopen(dll.string().c_str(), "wb");
    if (f) std::fclose(f);
    f = std::fopen(ini.string().c_str(), "wb");
    if (f) { std::fprintf(f, "[general]\nkey=1\n"); std::fclose(f); }
    return dll;
}

// ── sanitize / resolve ────────────────────────────────────────────────────────

TEST(SanitizePluginId_ReplacesUnsafeChars)
{
    EXPECT(grml::sanitizePluginIdStem("local.waittime") == "local.waittime");
    EXPECT(grml::sanitizePluginIdStem("a b/c") == "a_b_c");
    EXPECT(grml::sanitizePluginIdStem("!!!") == "___");
    EXPECT(grml::sanitizePluginIdStem("").empty());
}

TEST(ResolvePluginConfigPath_CreatesConfigsDir)
{
    auto root = fs::temp_directory_path() / "grml_test_cfgpath";
    fs::remove_all(root);
    auto p = grml::resolvePluginConfigPath(root, "local.waittime");
    EXPECT(!p.empty());
    EXPECT(fs::exists(p.parent_path()));
    EXPECT(p.filename() == L"local.waittime.ini");
    fs::remove_all(root);
}

TEST(ResolvePluginConfigPath_EmptyWhenNoDataRootOrId)
{
    EXPECT(grml::resolvePluginConfigPath({}, "x").empty());
    EXPECT(grml::resolvePluginConfigPath(fs::temp_directory_path(), "").empty());
}

// ── seeding ───────────────────────────────────────────────────────────────────

TEST(EnsureSeeded_CopiesDefaultWhenCanonicalMissing)
{
    auto root = fs::temp_directory_path() / "grml_test_seed";
    fs::remove_all(root);
    fs::create_directories(root);
    fs::path def = root / "default.ini";
    std::FILE* f = std::fopen(def.string().c_str(), "wb");
    if (f) { std::fprintf(f, "[general]\nvehicle=38\n"); std::fclose(f); }
    fs::path canon = root / "configs" / "local.waittime.ini";

    EXPECT(grml::ensurePluginConfigSeeded(canon, def));
    EXPECT(fs::exists(canon));

    grml::IniFile ini;
    EXPECT(ini.loadFromFile(canon));
    EXPECT(ini.getInt("general", "vehicle", 0) == 38);
    fs::remove_all(root);
}

TEST(EnsureSeeded_KeepsExistingCanonical)
{
    auto root = fs::temp_directory_path() / "grml_test_seed_keep";
    fs::remove_all(root);
    fs::create_directories(root);
    fs::path def = root / "default.ini";
    std::FILE* f = std::fopen(def.string().c_str(), "wb");
    if (f) { std::fprintf(f, "[general]\nvehicle=38\n"); std::fclose(f); }
    fs::path canon = root / "configs" / "x.ini";
    fs::create_directories(canon.parent_path());
    f = std::fopen(canon.string().c_str(), "wb");
    if (f) { std::fprintf(f, "[general]\nvehicle=99\n"); std::fclose(f); }

    EXPECT(grml::ensurePluginConfigSeeded(canon, def));
    grml::IniFile ini;
    EXPECT(ini.loadFromFile(canon));
    EXPECT(ini.getInt("general", "vehicle", 0) == 99); // unchanged
    fs::remove_all(root);
}

// ── normalization / prefix / game-path detection ──────────────────────────────

TEST(NormalizeConfigKey_LowercasesAndCollapsesSeparators)
{
    EXPECT(grml::normalizeConfigKey(L"C:\\Mods\\\\MyMod\\X.INI") == L"c:\\mods\\mymod\\x.ini");
    EXPECT(grml::normalizeConfigKey(L"C:/Mods/MyMod/x.ini") == L"c:\\mods\\mymod\\x.ini");
}

TEST(StripPluginsPrefix_RemovesVirtualPrefix)
{
    EXPECT(grml::stripPluginsPrefix(L"plugins\\waittime.ini") == L"waittime.ini");
    EXPECT(grml::stripPluginsPrefix(L"plugins/waittime.ini") == L"waittime.ini");
    EXPECT(grml::stripPluginsPrefix(L"other\\waittime.ini") == L"other\\waittime.ini");
}

TEST(IsGameOrSavePath_DetectsMediaSoviet)
{
    EXPECT(grml::isGameOrSavePath(L"c:\\game\\media_soviet\\config.ini"));
    EXPECT(grml::isGameOrSavePath(L"c:\\game\\media_soviet\\save\\autosave1\\header.bin"));
    EXPECT(!grml::isGameOrSavePath(L"c:\\workshop\\784150\\123\\plugins\\waittime.ini"));
}

// ── registry lookup ───────────────────────────────────────────────────────────

TEST(Registry_ResolvesByAbsolutePath)
{
    auto root = fs::temp_directory_path() / "grml_test_reg";
    fs::remove_all(root);
    fs::path dataRoot = root / "data";
    fs::path dll = makeMod(root, "local.waittime", "waittime.ini");

    std::vector<std::pair<std::string, fs::path>> dlls{{"local.waittime", dll}};
    auto& reg = grml::ConfigRegistry::get();
    reg.rebuild(dlls, dataRoot);
    EXPECT(reg.size() == 1);

    const auto* e = reg.lookup(grml::normalizeConfigKey(dll.parent_path().wstring() + L"\\waittime.ini"));
    EXPECT(e != nullptr);
    if (e) {
        EXPECT(e->id == "local.waittime");
        EXPECT(e->canonicalPath.filename() == L"local.waittime.ini");
    }
    reg.clear();
    fs::remove_all(root);
}

TEST(Registry_ResolvesByPluginsRelativeForm)
{
    auto root = fs::temp_directory_path() / "grml_test_reg_rel";
    fs::remove_all(root);
    fs::path dataRoot = root / "data";
    fs::path dll = makeMod(root, "local.waittime", "waittime.ini");

    std::vector<std::pair<std::string, fs::path>> dlls{{"local.waittime", dll}};
    auto& reg = grml::ConfigRegistry::get();
    reg.rebuild(dlls, dataRoot);

    const auto* e = reg.lookup(L"plugins\\waittime.ini");
    EXPECT(e != nullptr);
    if (e) EXPECT(e->id == "local.waittime");
    reg.clear();
    fs::remove_all(root);
}

TEST(Registry_UnknownPathReturnsNull)
{
    auto root = fs::temp_directory_path() / "grml_test_reg_unknown";
    fs::remove_all(root);
    fs::path dataRoot = root / "data";
    fs::path dll = makeMod(root, "local.waittime", "waittime.ini");

    std::vector<std::pair<std::string, fs::path>> dlls{{"local.waittime", dll}};
    auto& reg = grml::ConfigRegistry::get();
    reg.rebuild(dlls, dataRoot);

    EXPECT(reg.lookup(L"c:\\game\\media_soviet\\config.ini") == nullptr);
    EXPECT(reg.lookup(L"c:\\other\\unknown.ini") == nullptr);
    reg.clear();
    fs::remove_all(root);
}

int main()
{
    std::printf("Running config registry tests...\n");
    std::printf("  Passed: %d\n", g_passed);
    std::printf("  Failed: %d\n", g_failed);
    if (g_failed > 0) { std::printf("FAILED\n"); return 1; }
    std::printf("ALL TESTS PASSED\n");
    return 0;
}