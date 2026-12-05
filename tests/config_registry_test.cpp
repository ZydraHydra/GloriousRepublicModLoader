// config_registry_test.cpp — Unit tests for path-based mod config redirection
// Build: cmake --build build --target run_tests
#include "common/ini_util.hpp"
#include "common/ui_schema.hpp"
#include "common/vfs_index.hpp"
#include "common/zip_reader.hpp"
#include "runtime/config_registry.hpp"

#include <windows.h>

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

// Creates a multi-DLL pack folder: one DLL per entry plus a shared set of INIs.
static void makePack(const fs::path& dir,
                     const std::vector<std::string>& dllStems,
                     const std::vector<std::string>& iniStems)
{
    fs::create_directories(dir);
    for (const auto& s : dllStems) {
        std::FILE* f = std::fopen((dir / (s + ".dll")).string().c_str(), "wb");
        if (f) std::fclose(f);
    }
    for (const auto& s : iniStems) {
        std::FILE* f = std::fopen((dir / (s + ".ini")).string().c_str(), "wb");
        if (f) { std::fprintf(f, "[general]\nkey=1\n"); std::fclose(f); }
    }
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

// ── multi-DLL pack: token/boundary INI matching ────────────────────────────────

TEST(FindModIniPath_MatchesTokenPackIni)
{
    auto root = fs::temp_directory_path() / "grml_test_pack";
    fs::remove_all(root);
    const fs::path dir = root / "pack";
    makePack(dir, {"wr_vias", "wr_faixas", "wr_pontes"}, {"vias", "faixas", "pontes"});

    const auto vias = grml::findModIniPath(dir / "wr_vias.dll", {}, nullptr);
    EXPECT(vias.filename() == L"vias.ini");
    const auto faixas = grml::findModIniPath(dir / "wr_faixas.dll", {}, nullptr);
    EXPECT(faixas.filename() == L"faixas.ini");
    const auto pontes = grml::findModIniPath(dir / "wr_pontes.dll", {}, nullptr);
    EXPECT(pontes.filename() == L"pontes.ini");
    fs::remove_all(root);
}

TEST(FindModIniPath_AmbiguousTokenFallsBackToStem)
{
    auto root = fs::temp_directory_path() / "grml_test_pack_amb";
    fs::remove_all(root);
    const fs::path dir = root / "pack";
    // Both INI stems normalize to "vias" -> ambiguous -> no unique match.
    makePack(dir, {"wr_vias"}, {"vias", "via_s"});

    const auto ini = grml::findModIniPath(dir / "wr_vias.dll", {}, nullptr);
    EXPECT(ini.filename() == L"wr_vias.ini"); // non-existent stem fallback
    fs::remove_all(root);
}

TEST(Registry_ResolvesTokenPackConfigs)
{
    auto root = fs::temp_directory_path() / "grml_test_reg_pack";
    fs::remove_all(root);
    const fs::path dataRoot = root / "data";
    const fs::path dir = root / "pack";
    makePack(dir, {"wr_vias", "wr_faixas", "wr_pontes"}, {"vias", "faixas", "pontes"});

    std::vector<std::pair<std::string, fs::path>> dlls{
        {"tesmio.wr.vias", dir / "wr_vias.dll"},
        {"tesmio.wr.faixas", dir / "wr_faixas.dll"},
        {"tesmio.wr.pontes", dir / "wr_pontes.dll"},
    };
    auto& reg = grml::ConfigRegistry::get();
    reg.rebuild(dlls, dataRoot);
    EXPECT(reg.size() == 3);

    const auto* e = reg.lookup(grml::normalizeConfigKey((dir / "vias.ini").wstring()));
    EXPECT(e != nullptr);
    if (e) {
        EXPECT(e->id == "tesmio.wr.vias");
        EXPECT(e->defaultPath.filename() == L"vias.ini");
    }
    reg.clear();
    fs::remove_all(root);
}

// ── backup / rotation ─────────────────────────────────────────────────────────

static fs::path writeFile(const fs::path& p, const std::string& body)
{
    fs::create_directories(p.parent_path());
    std::FILE* f = std::fopen(p.string().c_str(), "wb");
    if (f) { std::fwrite(body.data(), 1, body.size(), f); std::fclose(f); }
    return p;
}

TEST(BackupConfigFile_CreatesSnapshot)
{
    auto root = fs::temp_directory_path() / "grml_test_bk";
    fs::remove_all(root);
    fs::path dataRoot = root / "data";
    fs::path cfg = writeFile(dataRoot / "configs" / "local.waittime.ini", "[general]\nvehicle=38\n");
    writeFile(dataRoot / "grml.ini", "[general]\nmax_save_backups = 3\n");

    grml::backupConfigFile(cfg);
    auto bdir = dataRoot / "configs" / "backups" / "local.waittime";
    EXPECT(fs::is_directory(bdir));
    int n = 0;
    for (const auto& e : fs::directory_iterator(bdir)) (void)e, ++n;
    EXPECT(n == 1);
    fs::remove_all(root);
}

TEST(BackupConfigFile_NoSnapshotWhenMissing)
{
    auto root = fs::temp_directory_path() / "grml_test_bk_missing";
    fs::remove_all(root);
    fs::path dataRoot = root / "data";
    fs::path cfg = dataRoot / "configs" / "nope.ini";
    grml::backupConfigFile(cfg);
    EXPECT(!fs::exists(dataRoot / "configs" / "backups"));
    fs::remove_all(root);
}

TEST(BackupConfigFile_RotatesToMax)
{
    auto root = fs::temp_directory_path() / "grml_test_bk_rot";
    fs::remove_all(root);
    fs::path dataRoot = root / "data";
    writeFile(dataRoot / "grml.ini", "[general]\nmax_save_backups = 2\n");
    fs::path cfg = writeFile(dataRoot / "configs" / "x.ini", "[g]\nk=1\n");
    auto bdir = dataRoot / "configs" / "backups" / "x";

    // Three writes -> three snapshots, but retention keeps only 2.
    grml::backupConfigFile(cfg);
    grml::backupConfigFile(cfg);
    grml::backupConfigFile(cfg);

    int n = 0;
    for (const auto& e : fs::directory_iterator(bdir)) (void)e, ++n;
    EXPECT(n == 2);
    fs::remove_all(root);
}

TEST(BackupConfigFile_ExcludesBackupsDir)
{
    auto root = fs::temp_directory_path() / "grml_test_bk_excl";
    fs::remove_all(root);
    fs::path dataRoot = root / "data";
    fs::path inside = writeFile(dataRoot / "configs" / "backups" / "x" / "y.ini", "[g]\nk=1\n");
    grml::backupConfigFile(inside);
    // Must not create backups/backups/...
    EXPECT(!fs::exists(dataRoot / "configs" / "backups" / "backups"));
    fs::remove_all(root);
}

TEST(MigrateConfigBackups_MovesLegacy)
{
    auto root = fs::temp_directory_path() / "grml_test_bk_mig";
    fs::remove_all(root);
    fs::path dataRoot = root / "data";
    fs::path legacy = writeFile(dataRoot / "configs" / "backup" / "local.waittime.ini", "[g]\nk=1\n");
    grml::migrateConfigBackups(dataRoot);
    EXPECT(!fs::exists(legacy)); // legacy file removed
    auto bdir = dataRoot / "configs" / "backups" / "local.waittime";
    EXPECT(fs::is_directory(bdir));
    int n = 0;
    for (const auto& e : fs::directory_iterator(bdir)) (void)e, ++n;
    EXPECT(n == 1);
    fs::remove_all(root);
}

TEST(NormalizeConfigKeyInto_ZeroAllocMatches)
{
    wchar_t buf[256]{};
    const size_t len = grml::normalizeConfigKeyInto(L"C:/Mods\\\\MyMod/X.INI", buf, 256);
    EXPECT(len > 0);
    EXPECT(std::wstring_view(buf, len) == L"c:\\mods\\mymod\\x.ini");
    EXPECT(grml::normalizeConfigKeyInto(L"C:/Mods/MyMod/X.INI", buf, 5) == 0);
}

TEST(Registry_RebuildWithManifestMatchesManifestStem)
{
    auto root = fs::temp_directory_path() / "grml_test_reg_man";
    fs::remove_all(root);
    fs::path dataRoot = root / "data";
    fs::path modDir   = root / "mod";
    fs::create_directories(modDir);

    writeFile(modDir / "plugin.dll", "");
    writeFile(modDir / "my_custom.grml.json", "{}");
    writeFile(modDir / "my_custom.ini", "[general]\na=1\n");
    writeFile(modDir / "other.ini", "[general]\na=2\n");

    std::vector<grml::ConfigPluginSource> plugins{
        {"local.custom", modDir / "plugin.dll", modDir / "my_custom.grml.json"},
    };
    auto& reg = grml::ConfigRegistry::get();
    reg.rebuild(plugins, dataRoot);
    EXPECT(reg.size() == 1);

    const auto* e = reg.lookup(grml::normalizeConfigKey((modDir / "my_custom.ini").wstring()));
    EXPECT(e != nullptr);
    if (e) {
        EXPECT(e->id == "local.custom");
        EXPECT(!e->canonicalExists.load());
        reg.markCanonicalPresent("local.custom");
        EXPECT(e->canonicalExists.load());
    }
    reg.clear();
    fs::remove_all(root);
}

TEST(VfsIndex_DirIndexMarksSubdirAsDirectory)
{
    auto root = fs::temp_directory_path() / "grml_test_vfs_dir";
    fs::remove_all(root);
    const fs::path loaderDir    = root / "loader";
    const fs::path gameDir      = root / "game";
    const fs::path overridesDir = loaderDir / "media_overrides";
    fs::create_directories(gameDir);
    writeFile(overridesDir / "packA" / "media_soviet" / "custom_sub" / "nested.txt", "hello");
    writeFile(loaderDir / "grml_vfs.ini",
              "[settings]\nenabled = 1\n[Priority]\n0 = local:packA\n[Enabled]\nlocal:packA = 1\n");

    auto& vfs = grml::vfs::VfsIndex::get();
    vfs.build(loaderDir, gameDir, false, {}, overridesDir);

    const auto& di = vfs.dirIndex();
    const auto rootIt = di.find(std::wstring_view(L"media_soviet"));
    EXPECT(rootIt != di.end());
    if (rootIt != di.end()) {
        bool foundSub = false;
        for (const auto& c : rootIt->second) {
            if (c.name == L"custom_sub") {
                foundSub = true;
                EXPECT(c.isDirectory);
                EXPECT((c.fileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
            }
        }
        EXPECT(foundSub);
    }

    const auto subIt = di.find(std::wstring_view(L"media_soviet\\custom_sub"));
    EXPECT(subIt != di.end());
    if (subIt != di.end()) {
        bool foundFile = false;
        for (const auto& c : subIt->second) {
            if (c.name == L"nested.txt") {
                foundFile = true;
                EXPECT(!c.isDirectory);
                EXPECT((c.fileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0);
                EXPECT(c.fileSizeLow == 5);
            }
        }
        EXPECT(foundFile);
    }

    fs::remove_all(root);
}

TEST(VfsIndex_DiscoversNestedLayouts)
{
    auto root = fs::temp_directory_path() / "grml_test_vfs_nested";
    fs::remove_all(root);
    const fs::path loaderDir    = root / "loader";
    const fs::path gameDir      = root / "game";
    const fs::path overridesDir = loaderDir / "media_overrides";
    fs::create_directories(gameDir);

    // Layout A nested one level deep: <root>/MyMod/media_soviet/...
    writeFile(overridesDir / "packNested" / "MyMod" / "media_soviet" /
                  "buildings_types" / "incinerator_big.ini",
              "[b]\nx=1\n");
    // Layout B: override/ at the pack root.
    writeFile(overridesDir / "packOverride" / "override" / "shaders" / "default_hdr.inix",
              "shader\n");
    // One pack mixing a top-level media_soviet/ and a deeper override/ wrapper.
    writeFile(overridesDir / "packBoth" / "media_soviet" / "a.ini", "a\n");
    writeFile(overridesDir / "packBoth" / "sub" / "override" / "b.ini", "b\n");
    // One pack whose two wrappers both contain the SAME relative path — these
    // must collapse to a single file/key (no duplicate keys for the UI lists).
    writeFile(overridesDir / "packDup" / "media_soviet" / "dup.ini", "one\n");
    writeFile(overridesDir / "packDup" / "override" / "dup.ini", "two\n");
    // A decoy folder that must NOT be treated as an override wrapper.
    writeFile(overridesDir / "packNested" / "MyMod" / "docs" / "readme.txt", "hi\n");

    writeFile(loaderDir / "grml_vfs.ini",
              "[settings]\nenabled = 1\n"
              "[Priority]\n"
              "0 = local:packNested\n"
              "1 = local:packOverride\n"
              "2 = local:packBoth\n"
              "3 = local:packDup\n"
              "[Enabled]\n"
              "local:packNested = 1\n"
              "local:packOverride = 1\n"
              "local:packBoth = 1\n"
              "local:packDup = 1\n");

    auto& vfs = grml::vfs::VfsIndex::get();
    vfs.build(loaderDir, gameDir, false, {}, overridesDir);

    const auto& map = vfs.map();
    EXPECT(map.find(std::wstring(L"media_soviet\\buildings_types\\incinerator_big.ini")) != map.end());
    EXPECT(map.find(std::wstring(L"media_soviet\\shaders\\default_hdr.inix")) != map.end());
    EXPECT(map.find(std::wstring(L"media_soviet\\a.ini")) != map.end());
    EXPECT(map.find(std::wstring(L"media_soviet\\b.ini")) != map.end());
    // The decoy docs/readme.txt lives outside any wrapper and must be ignored.
    EXPECT(map.find(std::wstring(L"media_soviet\\docs\\readme.txt")) == map.end());

    // packDup ships the same relative path via two wrappers. Both files are kept
    // (distinct original paths / origins) but share one normalized VFS key, and
    // only one entry may win in the effective map.
    {
        const grml::vfs::PackInfo* dup = nullptr;
        for (const auto& pk : vfs.packs()) {
            if (pk.id == "local:packDup") dup = &pk;
        }
        EXPECT(dup != nullptr);
        if (dup) {
            size_t dupKeyCount = 0;
            bool sawMediaOrigin = false;
            bool sawOverrideOrigin = false;
            for (const auto& f : dup->files) {
                if (f.key == "media_soviet\\dup.ini") ++dupKeyCount;
                if (f.origin == "media_soviet\\dup.ini") sawMediaOrigin = true;
                if (f.origin == "override\\dup.ini") sawOverrideOrigin = true;
            }
            EXPECT(dupKeyCount == 2);          // both kept, not collapsed
            EXPECT(dup->files.size() == 2);
            EXPECT(sawMediaOrigin);
            EXPECT(sawOverrideOrigin);
        }
        // The effective map still holds exactly one winner for that key.
        size_t mapDupCount = 0;
        for (const auto& kv : map) {
            if (kv.first == std::wstring(L"media_soviet\\dup.ini")) ++mapDupCount;
        }
        EXPECT(mapDupCount == 1);
    }

    fs::remove_all(root);
}

TEST(VfsIndex_AllowlistMatchesOriginCaseInsensitively)
{
    auto root = fs::temp_directory_path() / "grml_test_vfs_case";
    fs::remove_all(root);
    const fs::path loaderDir    = root / "loader";
    const fs::path gameDir      = root / "game";
    const fs::path overridesDir = loaderDir / "media_overrides";
    fs::create_directories(gameDir);

    // Layout B (override/) with an uppercase file name. Its normalized VFS key
    // is "media_soviet\mixedcase.ini", but its ORIGINAL path is
    // "override\MixedCase.INI" — so only the origin (not the key) can match.
    writeFile(overridesDir / "packCase" / "override" / "MixedCase.INI", "x\n");

    // The allowlist is stored lowercased (as readBareSectionKeys does on a
    // round-trip), so it holds "override\mixedcase.ini".
    writeFile(loaderDir / "grml_vfs.ini",
              "[settings]\nenabled = 1\n"
              "[Priority]\n0 = local:packCase\n"
              "[Enabled]\nlocal:packCase = 1\n"
              "[EnabledFiles]\noverride\\mixedcase.ini\n");

    auto& vfs = grml::vfs::VfsIndex::get();
    vfs.build(loaderDir, gameDir, false, {}, overridesDir);

    // The file must be indexed despite the case difference between the
    // original-case origin and the lowercased allowlist entry.
    EXPECT(vfs.map().find(std::wstring(L"media_soviet\\mixedcase.ini")) != vfs.map().end());

    fs::remove_all(root);
}

TEST(ZipKnownMediaFolders)
{
    EXPECT(grml::vfs::zip::isKnownMediaFolder("cwc"));
    EXPECT(grml::vfs::zip::isKnownMediaFolder("dlc1"));
    EXPECT(grml::vfs::zip::isKnownMediaFolder("shaders_d3d11"));
    EXPECT(grml::vfs::zip::isKnownMediaFolder("terrain3"));
    EXPECT(grml::vfs::zip::isKnownMediaFolder("tutorial_map7"));
    EXPECT(!grml::vfs::zip::isKnownMediaFolder("resourcesx"));
    EXPECT(!grml::vfs::zip::isKnownMediaFolder("readme"));

    EXPECT(grml::vfs::zip::isStrongMediaFolder("cwc"));
    EXPECT(grml::vfs::zip::isStrongMediaFolder("dlc2"));
    EXPECT(!grml::vfs::zip::isStrongMediaFolder("menu"));
    EXPECT(!grml::vfs::zip::isStrongMediaFolder("resources"));
}

TEST(VfsIndex_DiscoversBareRootFolder)
{
    auto root = fs::temp_directory_path() / "grml_test_vfs_bare";
    fs::remove_all(root);
    const fs::path loaderDir    = root / "loader";
    const fs::path gameDir      = root / "game";
    const fs::path overridesDir = loaderDir / "media_overrides";
    fs::create_directories(gameDir);

    // Bare-root mod: <root>/UIReskin/{cwc,menu}/... with NO media_soviet/override
    // wrapper. The folder's subfolders are all known media folders (cwc is strong).
    writeFile(overridesDir / "UIReskin" / "cwc" / "buildings" / "x.png", "x");
    writeFile(overridesDir / "UIReskin" / "menu" / "y.png", "y");
    // Decoy: a lone generic known folder (resources) with no strong signal and a
    // non-media file — must NOT be treated as a bare-root media pack.
    writeFile(overridesDir / "packGeneric" / "resources" / "readme.txt", "z");

    writeFile(loaderDir / "grml_vfs.ini",
              "[settings]\nenabled = 1\n"
              "[Priority]\n0 = local:UIReskin\n"
              "[Enabled]\nlocal:UIReskin = 1\n");

    auto& vfs = grml::vfs::VfsIndex::get();
    vfs.build(loaderDir, gameDir, false, {}, overridesDir);

    const auto& map = vfs.map();
    EXPECT(map.find(std::wstring(L"media_soviet\\cwc\\buildings\\x.png")) != map.end());
    EXPECT(map.find(std::wstring(L"media_soviet\\menu\\y.png")) != map.end());

    bool sawCwcOrigin = false, sawMenuOrigin = false, genericFound = false;
    for (const auto& pk : vfs.packs()) {
        if (pk.id == "local:packGeneric") genericFound = true;
        if (pk.id != "local:UIReskin") continue;
        for (const auto& f : pk.files) {
            if (f.origin == "cwc\\buildings\\x.png") sawCwcOrigin = true;
            if (f.origin == "menu\\y.png") sawMenuOrigin = true;
        }
    }
    EXPECT(sawCwcOrigin);
    EXPECT(sawMenuOrigin);
    EXPECT(!genericFound);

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