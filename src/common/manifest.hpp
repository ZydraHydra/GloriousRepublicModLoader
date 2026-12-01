#pragma once
// ============================================================================
// manifest.hpp — Plugin discovery (GRML + legacy RML + Tesmio) & topo sort
// ============================================================================
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace grml {

enum class PluginLoaderKind {
    GrmlNative,
    RmlNative,
    TesmioLegacy,
    RawNative
};

struct DiscoveredPlugin {
    std::string               id;
    std::string               name;
    // Display-only label: the Steam Workshop item name ($ITEM_NAME) when the
    // plugin lives in a Workshop item, "" otherwise. Consumers that render a mod
    // title should use `displayName` when set and fall back to `name`. Never use
    // this for ids, paths, INI resolution or the legacy RML/Tesmio init args.
    std::string               displayName;
    std::string               version;
    std::string               author;
    std::string               description;
    std::filesystem::path     dllPath;
    std::filesystem::path     manifestPath;
    std::filesystem::path     imagePath;
    std::filesystem::path     sourceRoot;
    std::string               workshopId;
    std::string               sha256;

    // For Tesmio plugins: the game build declared by their `TsmPluginTargetVersion`
    // data export (e.g. "1.2.0.8"), read from disk at load time. Empty when absent.
    std::string               tesmioTargetVersion;

    PluginLoaderKind          loaderKind{PluginLoaderKind::RawNative};
    bool                      hasGrmlManifest{false};
    bool                      hasGrmlInit{false};
    bool                      hasRmlQuery{false};
    bool                      hasRmlLoad{false};
    bool                      hasTsmInit{false};
    bool                      hasTsmStart{false};
    bool                      hasTsmApiVer{false};

    int                       defaultPriority{1000};
    bool                      enabledByDefault{true};
    bool                      enabled{true};

    std::vector<std::string>  dependencies;
    std::vector<std::string>  conflictsWith;
    std::vector<std::string>  loadAfter;
    std::vector<std::string>  loadBefore;
    std::vector<std::string>  supportedGameVersions;
    std::vector<std::string>  requiredOffsets;
    std::vector<std::string>  optionalOffsets;

    // RML manifest `hookIntents[].symbol` ids (e.g. "wrsr.observed.rva_005f3290"),
    // pre-registered as observed symbols so RML plugins can resolve them.
    std::vector<std::string>  hookIntentSymbols;

    std::string               warning;
    bool                      blockedByDependencyOrConflict{false};
};

// Returns true if the plugin declares support for `gameVersion` (or leaves
// supportedGameVersions empty / gameVersion is unknown).
bool isGameVersionSupported(const DiscoveredPlugin& p, std::string_view gameVersion) noexcept;

struct DiscoveryResult {
    std::vector<DiscoveredPlugin> plugins;
    std::vector<std::string>      warnings;
};

class IniFile;

// Reads the user-authored load order from grml.ini's [load_order] section
// (plugin id -> integer rank). Missing section/keys yield an empty map.
std::unordered_map<std::string, int> readUserLoadOrder(const IniFile& grmlConfig);

// Discovers all plugins across local `plugins/`, Workshop `784150` items, and
// `media_soviet/workshop_wip/`. All paths use std::filesystem::path (wide).
DiscoveryResult discoverAllPlugins(const std::filesystem::path& loaderBaseDir,
                                   const std::filesystem::path& gameExePath,
                                   const IniFile& grmlConfig);

// Orders enabled plugins using topological sort over dependencies, loadAfter,
// and loadBefore, checking conflictsWith and missing dependencies.
//
// `userRank` (optional) maps a plugin id to a user-chosen load-order rank
// (0 = loads first). When present it overrides the manifest `defaultPriority`
// as the topological queue priority. Topological constraints (dependencies,
// loadAfter/loadBefore) and conflicts always take precedence over user order,
// so a user rank is a soft preference that can never break resolution. Plugins
// without a rank sort after ranked ones, ordered by `defaultPriority`.
std::vector<DiscoveredPlugin> resolveLoadOrder(
    std::vector<DiscoveredPlugin> plugins,
    std::vector<std::string>& outWarnings,
    const std::unordered_map<std::string, int>& userRank = {});

const char* loaderKindDisplayName(const DiscoveredPlugin& p) noexcept;

} // namespace grml
