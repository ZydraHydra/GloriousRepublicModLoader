#pragma once
// ============================================================================
// launcher_log.hpp — Lightweight, thread-safe launcher log (header-only)
// ============================================================================
// Writes timestamped, leveled lines to <dataDir>\grml_launcher.log so the
// launcher (and the SteamCMD batch download) can be debugged before/without
// starting the game. Surfaced in the Diagnostics log viewer.
// ============================================================================
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

namespace grml::launcher_log {

inline std::mutex              g_mtx;
inline std::filesystem::path   g_path;
inline bool                    g_ready{false};

inline void init(const std::filesystem::path& dataDir)
{
    std::lock_guard lk(g_mtx);
    g_path  = dataDir / L"grml_launcher.log";
    g_ready = true;
}

inline void write(const char* level, const std::string& msg)
{
    std::lock_guard lk(g_mtx);
    if (!g_ready || g_path.empty()) return;

    using namespace std::chrono;
    const auto now = system_clock::now();
    const std::time_t t = system_clock::to_time_t(now);
    const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
    std::tm tm{};
    localtime_s(&tm, &t);
    char ts[40];
    std::snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d:%02d.%03d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<int>(ms.count()));

    std::ofstream f(g_path, std::ios::app);
    if (f) f << "[" << ts << "] [" << level << "] " << msg << "\n";
}

inline void info(const std::string& m)  { write("INFO", m); }
inline void warn(const std::string& m)  { write("WARN", m); }
inline void error(const std::string& m) { write("ERROR", m); }

} // namespace grml::launcher_log