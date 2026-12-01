#pragma once
// ============================================================================
// hook_manager.hpp — Centralized MinHook Engine for GRML Plugins (GrmlHookApi)
// ============================================================================
#include <string>

#include "grml_api.h"

namespace grml::hooks {

const GrmlHookApi* hookApi() noexcept;
void registerCoreHook(const char* hookName, void* target);
void rollbackPluginHooks(const std::string& pluginId);
void shutdown();

} // namespace grml::hooks
