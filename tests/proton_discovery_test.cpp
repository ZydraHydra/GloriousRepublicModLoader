// proton_discovery_test.cpp — Unit tests for Proton/Wine auto-discovery helpers
// Build: cmake --build build --target run_tests
//
// These exercise the *pure* path logic used to discover Steam libraries on a
// Linux host running GRML under Proton/Wine. The actual host-filesystem
// enumeration cannot run on Windows, but every transformation that builds those
// paths is deterministic and tested here.
#include "common/pe_scanner.hpp"
#include "common/ini_util.hpp"

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using grml::linuxPathToWine;
using grml::splitUnixPathList;
using grml::libraryRootFromInstallPath;
using grml::protonLibraryVdfCandidates;
using grml::sameLibraryWorkshopRoot;
using grml::isNonEmptyDir;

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

// ── linuxPathToWine ───────────────────────────────────────────────────────────

TEST(LinuxToWine_BasicConversion)
{
    EXPECT(linuxPathToWine(fs::path("/run/media/deck/Steam/steamapps")) ==
           fs::path("Z:\\run\\media\\deck\\Steam\\steamapps"));
}

TEST(LinuxToWine_HomeDotLocalShare)
{
    EXPECT(linuxPathToWine(fs::path("/home/deck/.local/share/Steam")) ==
           fs::path("Z:\\home\\deck\\.local\\share\\Steam"));
}

TEST(LinuxToWine_WindowsPathPassesThrough)
{
    EXPECT(linuxPathToWine(fs::path("C:\\Program Files (x86)\\Steam")) ==
           fs::path("C:\\Program Files (x86)\\Steam"));
    EXPECT(linuxPathToWine(fs::path("Z:\\home\\deck")) == fs::path("Z:\\home\\deck"));
}

TEST(LinuxToWine_EmptyStaysEmpty)
{
    EXPECT(linuxPathToWine(fs::path("")).empty());
}

TEST(LinuxToWine_TrailingAndMixedSeparators)
{
    // Mixed separators and a trailing slash normalize to a single Z: path.
    const fs::path got = linuxPathToWine(fs::path("/home/deck/Steam/"));
    EXPECT(got.string().find("Z:") == 0);
    EXPECT(got.string().find("\\\\") == std::string::npos); // no UNC-style double sep
}

// ── splitUnixPathList ─────────────────────────────────────────────────────────

TEST(SplitUnixPathList_MultipleEntries)
{
    auto v = splitUnixPathList("/a:/b:/c");
    EXPECT(v.size() == 3);
    EXPECT(v[0] == fs::path("/a"));
    EXPECT(v[1] == fs::path("/b"));
    EXPECT(v[2] == fs::path("/c"));
}

TEST(SplitUnixPathList_SingleEntry)
{
    auto v = splitUnixPathList("/only/one");
    EXPECT(v.size() == 1);
    EXPECT(v[0] == fs::path("/only/one"));
}

TEST(SplitUnixPathList_EmptyYieldsNone)
{
    EXPECT(splitUnixPathList("").empty());
}

TEST(SplitUnixPathList_SkipsEmptySegments)
{
    auto v = splitUnixPathList(":/a::/b:");
    EXPECT(v.size() == 2);
    EXPECT(v[0] == fs::path("/a"));
    EXPECT(v[1] == fs::path("/b"));
}

// ── libraryRootFromInstallPath ────────────────────────────────────────────────

TEST(LibraryRootFromInstallPath_StripsSteamappsCommonGame)
{
    const fs::path install = "/home/deck/.local/share/Steam/steamapps/common/SovietRepublic";
    EXPECT(libraryRootFromInstallPath(install) ==
           fs::path("/home/deck/.local/share/Steam"));
}

TEST(LibraryRootFromInstallPath_NonMatchingYieldsEmpty)
{
    EXPECT(libraryRootFromInstallPath(fs::path("/home/deck/SomeOther/Game")).empty());
    EXPECT(libraryRootFromInstallPath(fs::path("")).empty());
}

TEST(LibraryRootFromInstallPath_WindowsLayout)
{
    const fs::path install = "D:\\SteamLibrary\\steamapps\\common\\SovietRepublic";
    EXPECT(libraryRootFromInstallPath(install) == fs::path("D:\\SteamLibrary"));
}

// ── protonLibraryVdfCandidates ────────────────────────────────────────────────

TEST(ProtonVdfCandidates_NativeAndLegacyAndFlatpak)
{
    const fs::path home = "/home/deck";
    const fs::path xdg  = "/home/deck/.local/share";
    auto v = protonLibraryVdfCandidates(home, xdg);
    EXPECT(v.size() == 3);
    EXPECT(v[0] == fs::path("/home/deck/.local/share/Steam/steamapps/libraryfolders.vdf"));
    EXPECT(v[1] == fs::path("/home/deck/.steam/steam/steamapps/libraryfolders.vdf"));
    EXPECT(v[2] == fs::path("/home/deck/.var/app/com.valvesoftware.Steam/.local/share/Steam/steamapps/libraryfolders.vdf"));
}

TEST(ProtonVdfCandidates_FallsBackToHomeDotLocalShare)
{
    const fs::path home = "/home/deck";
    const fs::path xdg; // empty -> derive from HOME
    auto v = protonLibraryVdfCandidates(home, xdg);
    EXPECT(v.size() == 3);
    EXPECT(v[0] == fs::path("/home/deck/.local/share/Steam/steamapps/libraryfolders.vdf"));
}

// ── VDF fixture integration (real parser + converter) ─────────────────────────

TEST(VdfFixture_LinuxPathsConvertToWine)
{
    auto tmp = fs::temp_directory_path() / "grml_test_proton_vdf";
    fs::create_directories(tmp);
    const fs::path vdf = tmp / "libraryfolders.vdf";

    const std::string content =
        "\"libraryfolders\"\n"
        "{\n"
        "  \"0\"\n"
        "  {\n"
        "    \"path\"      \"/home/deck/.local/share/Steam\"\n"
        "  }\n"
        "  \"1\"\n"
        "  {\n"
        "    \"path\"      \"/run/media/deck/SD/steamapps\"\n"
        "  }\n"
        "}\n";
    {
        FILE* f = nullptr;
        fopen_s(&f, vdf.string().c_str(), "wb");
        if (f) { std::fwrite(content.data(), 1, content.size(), f); std::fclose(f); }
    }

    auto libs = grml::parseLibraryFoldersVdf(vdf);
    EXPECT(libs.size() == 2);

    std::vector<fs::path> wine;
    for (const auto& l : libs) wine.push_back(linuxPathToWine(l));

    EXPECT(wine.size() == 2);
    EXPECT(wine[0] == fs::path("Z:\\home\\deck\\.local\\share\\Steam"));
    EXPECT(wine[1] == fs::path("Z:\\run\\media\\deck\\SD\\steamapps"));

    fs::remove_all(tmp);
}

// ── sameLibraryWorkshopRoot (game/workshop split-library safety) ──────────────

TEST(SameLibraryWorkshopRoot_DerivesFromGameExe)
{
    const fs::path game = "D:\\SteamLibrary\\steamapps\\common\\SovietRepublic\\SOVIET64.exe";
    EXPECT(sameLibraryWorkshopRoot(game) ==
           fs::path("D:\\SteamLibrary\\steamapps\\workshop\\content\\784150"));
}

TEST(SameLibraryWorkshopRoot_NonSteamLayoutYieldsEmpty)
{
    EXPECT(sameLibraryWorkshopRoot(fs::path("C:\\Games\\SovietRepublic\\SOVIET64.exe")).empty());
    EXPECT(sameLibraryWorkshopRoot(fs::path("")).empty());
}

TEST(SameLibraryWorkshopRoot_LinuxLayout)
{
    const fs::path game = "/home/deck/.local/share/Steam/steamapps/common/SovietRepublic/SOVIET64.exe";
    EXPECT(sameLibraryWorkshopRoot(game) ==
           fs::path("/home/deck/.local/share/Steam/steamapps/workshop/content/784150"));
}

// ── isNonEmptyDir (empty workshop folder must fall back) ──────────────────────

TEST(IsNonEmptyDir_EmptyDirIsFalse)
{
    auto tmp = fs::temp_directory_path() / "grml_test_ws_empty";
    fs::remove_all(tmp);
    fs::create_directories(tmp);
    std::error_code ec;
    EXPECT(!isNonEmptyDir(tmp, ec));
    fs::remove_all(tmp);
}

TEST(IsNonEmptyDir_DirWithEntryIsTrue)
{
    auto tmp = fs::temp_directory_path() / "grml_test_ws_full";
    fs::remove_all(tmp);
    fs::create_directories(tmp / "12345"); // a workshop item subfolder
    std::error_code ec;
    EXPECT(isNonEmptyDir(tmp, ec));
    fs::remove_all(tmp);
}

TEST(IsNonEmptyDir_MissingPathIsFalse)
{
    std::error_code ec;
    EXPECT(!isNonEmptyDir(fs::temp_directory_path() / "grml_test_ws_missing", ec));
}

// ── discoverSteamLibraries trace (diagnostics consistency) ────────────────────

TEST(DiscoverSteamLibraries_TraceConsistentWithRoots)
{
    std::vector<grml::SteamLibraryProbe> probes;
    auto roots = grml::discoverSteamLibraries(&probes);

    // Every trace entry has a source label and a path.
    for (const auto& pr : probes) {
        EXPECT(!pr.source.empty());
        EXPECT(!pr.path.wstring().empty());
    }
    // Count of found probes equals number of accepted roots (roots are unique).
    size_t foundCount = 0;
    for (const auto& pr : probes) foundCount += pr.found ? 1u : 0u;
    EXPECT(foundCount == roots.size());
    // Each accepted root appears as a FOUND probe.
    for (const auto& r : roots) {
        bool seen = false;
        for (const auto& pr : probes) {
            if (pr.found && pr.path == r) { seen = true; break; }
        }
        EXPECT(seen);
    }
}

// ── parseLibraryFoldersVdf: modern "apps" map must not leak appids as paths ───

TEST(VdfFixture_ModernAppsMapIgnored)
{
    auto tmp = fs::temp_directory_path() / "grml_test_proton_apps";
    fs::remove_all(tmp);
    fs::create_directories(tmp);
    const fs::path vdf = tmp / "libraryfolders.vdf";

    // Modern format: numeric top-level keys hold objects with a "path", plus an
    // "apps" sub-map of appid -> size. None of the appid/size lines may surface.
    const std::string content =
        "\"libraryfolders\"\n"
        "{\n"
        "  \"0\"\n"
        "  {\n"
        "    \"path\"\t\t\"C:\\\\Program Files (x86)\\\\Steam\"\n"
        "    \"apps\"\n"
        "    {\n"
        "      \"228980\"\t\t\"12759257499\"\n"
        "      \"4347052354\"\t\t\"5980193397\"\n"
        "    }\n"
        "  }\n"
        "}\n";
    {
        FILE* f = nullptr;
        fopen_s(&f, vdf.string().c_str(), "wb");
        if (f) { std::fwrite(content.data(), 1, content.size(), f); std::fclose(f); }
    }

    auto libs = grml::parseLibraryFoldersVdf(vdf);
    EXPECT(libs.size() == 1);
    EXPECT(libs[0] == fs::path("C:\\Program Files (x86)\\Steam"));

    fs::remove_all(tmp);
}

TEST(VdfFixture_LegacyNumericKeysStillParsed)
{
    auto tmp = fs::temp_directory_path() / "grml_test_proton_legacy";
    fs::remove_all(tmp);
    fs::create_directories(tmp);
    const fs::path vdf = tmp / "libraryfolders.vdf";

    // Legacy pre-2021 format: numeric key -> path value.
    const std::string content =
        "\"libraryfolders\"\n"
        "{\n"
        "  \"0\"\t\t\"C:\\\\Steam\"\n"
        "  \"1\"\t\t\"D:\\\\SteamLibrary\"\n"
        "}\n";
    {
        FILE* f = nullptr;
        fopen_s(&f, vdf.string().c_str(), "wb");
        if (f) { std::fwrite(content.data(), 1, content.size(), f); std::fclose(f); }
    }

    auto libs = grml::parseLibraryFoldersVdf(vdf);
    EXPECT(libs.size() == 2);
    EXPECT(libs[0] == fs::path("C:\\Steam"));
    EXPECT(libs[1] == fs::path("D:\\SteamLibrary"));

    fs::remove_all(tmp);
}

// ── main ──────────────────────────────────────────────────────────────────────

int main()
{
    std::printf("Running Proton/Wine discovery tests...\n");
    std::printf("  Passed: %d\n", g_passed);
    std::printf("  Failed: %d\n", g_failed);
    if (g_failed > 0) {
        std::printf("FAILED\n");
        return 1;
    }
    std::printf("ALL TESTS PASSED\n");
    return 0;
}