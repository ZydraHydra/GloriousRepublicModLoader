// ini_path_test.cpp — Unit tests for resolveRelativeIniPath + backup INI logic
// Build: cmake --build build --target run_tests
#include "common/ui_schema.hpp"
#include "common/ini_util.hpp"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <string>
#include <unordered_map>

namespace fs = std::filesystem;
using grml::resolveRelativeIniPath;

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

// ── resolveRelativeIniPath tests ──────────────────────────────────────────────

TEST(PluginFoundInMap_ResolvesToDllDir)
{
    std::unordered_map<std::string, fs::path> map;
    map["MyMod"] = fs::path("C:\\Mods\\MyMod\\MyMod.dll");
    auto result = resolveRelativeIniPath("MyMod", "settings.ini", map, fs::path("C:\\GRML\\plugins"));
    EXPECT(result == fs::path("C:\\Mods\\MyMod\\settings.ini"));
}

TEST(PluginNotFound_FallsBackToPluginsDir)
{
    std::unordered_map<std::string, fs::path> map;
    auto result = resolveRelativeIniPath("Unknown", "config.ini", map, fs::path("C:\\GRML\\plugins"));
    EXPECT(result == fs::path("C:\\GRML\\plugins\\config.ini"));
}

TEST(AbsolutePath_ReturnedAsIs)
{
    std::unordered_map<std::string, fs::path> map;
    map["MyMod"] = fs::path("C:\\Mods\\MyMod\\MyMod.dll");
    auto result = resolveRelativeIniPath("MyMod", "D:\\Shared\\global.ini", map, fs::path("C:\\GRML\\plugins"));
    EXPECT(result == fs::path("D:\\Shared\\global.ini"));
}

TEST(EmptyPluginsDirAndNotInMap_ReturnsFilenameAsIs)
{
    std::unordered_map<std::string, fs::path> map;
    auto result = resolveRelativeIniPath("Unknown", "config.ini", map, fs::path(""));
    EXPECT(result == fs::path("config.ini"));
}

// ── Backup write / read tests ─────────────────────────────────────────────────

TEST(BackupWrite_CreatesFileWhenPrimaryMissing)
{
    auto tmp = fs::temp_directory_path() / "grml_test_backup_write";
    fs::create_directories(tmp);
    fs::path primary   = tmp / "primary.ini";
    fs::path backup    = tmp / "backup.ini";

    std::vector<grml::IniKeyUpdate> updates = {
        {"Settings", "volume", "75"},
        {"Settings", "quality", "high"},
    };

    bool ok = grml::updateIniFilePreservingComments(backup, updates);
    EXPECT(ok);
    EXPECT(fs::exists(backup));

    grml::IniFile ini;
    EXPECT(ini.loadFromFile(backup));
    EXPECT(ini.getInt("Settings", "volume", 0) == 75);
    EXPECT(ini.getString("Settings", "quality", "") == "high");

    fs::remove_all(tmp);
}

TEST(BackupReadFallback_SucceedsWhenPrimaryMissing)
{
    auto tmp = fs::temp_directory_path() / "grml_test_backup_read";
    fs::create_directories(tmp);
    fs::path primary = tmp / "primary.ini";   // does NOT exist
    fs::path backup  = tmp / "backup.ini";

    std::vector<grml::IniKeyUpdate> updates = {
        {"General", "enabled", "1"},
    };
    grml::updateIniFilePreservingComments(backup, updates);

    grml::IniFile ini;
    bool primaryOk = ini.loadFromFile(primary);
    EXPECT(!primaryOk);

    bool backupOk = ini.loadFromFile(backup);
    EXPECT(backupOk);
    EXPECT(ini.getBool("General", "enabled", false));

    fs::remove_all(tmp);
}

TEST(PrimaryAndBackup_ConsistentAfterSave)
{
    auto tmp = fs::temp_directory_path() / "grml_test_consistency";
    fs::create_directories(tmp);
    fs::path primary = tmp / "primary.ini";
    fs::path backup  = tmp / "backup.ini";

    std::vector<grml::IniKeyUpdate> updates = {
        {"Audio", "music", "80"},
        {"Audio", "sfx", "90"},
        {"Video", "vsync", "1"},
    };

    grml::updateIniFilePreservingComments(primary, updates);
    grml::updateIniFilePreservingComments(backup, updates);

    grml::IniFile iniP, iniB;
    EXPECT(iniP.loadFromFile(primary));
    EXPECT(iniB.loadFromFile(backup));

    EXPECT(iniP.getInt("Audio", "music", 0) == iniB.getInt("Audio", "music", 0));
    EXPECT(iniP.getInt("Audio", "sfx", 0)   == iniB.getInt("Audio", "sfx", 0));
    EXPECT(iniP.getBool("Video", "vsync", false) == iniB.getBool("Video", "vsync", false));

    fs::remove_all(tmp);
}

// ── Workshop item title ($ITEM_NAME) tests ───────────────────────────────────

TEST(WorkshopTitle_ReadsQuotedItemName)
{
    auto tmp = fs::temp_directory_path() / "grml_test_ws_title";
    fs::create_directories(tmp);
    grml::writeFileBytesW(tmp / "workshopconfig.ini",
                          "$ITEM_TYPE\t\"WORKSHOP_ITEMTYPE_MOD\"\r\n"
                          "$ITEM_NAME\t\"Realism Overhaul\"\r\n"
                          "$ITEM_DESC\t\"Changes things\"\r\n");

    EXPECT(grml::readWorkshopItemTitle(tmp) == "Realism Overhaul");

    fs::remove_all(tmp);
}

TEST(WorkshopTitle_MissingFileOrKeyReturnsEmpty)
{
    auto tmp = fs::temp_directory_path() / "grml_test_ws_title_missing";
    fs::create_directories(tmp);
    EXPECT(grml::readWorkshopItemTitle(tmp).empty());

    grml::writeFileBytesW(tmp / "workshopconfig.ini", "$ITEM_TYPE \"WORKSHOP_ITEMTYPE_MOD\"\r\n");
    EXPECT(grml::readWorkshopItemTitle(tmp).empty());

    grml::writeFileBytesW(tmp / "workshopconfig.ini", "$ITEM_NAME \"\"\r\n");
    EXPECT(grml::readWorkshopItemTitle(tmp).empty());

    fs::remove_all(tmp);
}

TEST(WorkshopTitle_TrimsAndFlattensWhitespace)
{
    auto tmp = fs::temp_directory_path() / "grml_test_ws_title_trim";
    fs::create_directories(tmp);
    grml::writeFileBytesW(tmp / "workshopconfig.ini", "$ITEM_NAME \"  Spaced\r\nTitle\t\"\r\n");

    EXPECT(grml::readWorkshopItemTitle(tmp) == "Spaced  Title");

    fs::remove_all(tmp);
}

TEST(WorkshopTitle_KeepsUtf8Bytes)
{
    auto tmp = fs::temp_directory_path() / "grml_test_ws_title_utf8";
    fs::create_directories(tmp);
    // "Ökonomie" in UTF-8, as written by the game / packaging script.
    grml::writeFileBytesW(tmp / "workshopconfig.ini", "$ITEM_NAME \"\xC3\x96konomie\"\r\n");

    EXPECT(grml::readWorkshopItemTitle(tmp) == "\xC3\x96konomie");

    fs::remove_all(tmp);
}

// ── main ──────────────────────────────────────────────────────────────────────

int main()
{
    std::printf("Running INI path + backup tests...\n");
    std::printf("  Passed: %d\n", g_passed);
    std::printf("  Failed: %d\n", g_failed);
    if (g_failed > 0) {
        std::printf("FAILED\n");
        return 1;
    }
    std::printf("ALL TESTS PASSED\n");
    return 0;
}