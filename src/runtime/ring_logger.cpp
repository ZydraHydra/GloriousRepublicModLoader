#include "runtime/ring_logger.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <vector>

namespace grml::logger {

namespace {

constexpr size_t kMaxRingEntries = 512;

std::mutex           g_mutex;
HANDLE               g_file = INVALID_HANDLE_VALUE;
std::deque<LogEntry> g_ring;

const char* levelLabel(int32_t lvl) noexcept
{
    switch (lvl) {
    case GRML_LOG_TRACE: return "TRACE";
    case GRML_LOG_WARN:  return "WARN ";
    case GRML_LOG_ERROR: return "ERROR";
    default:             return "INFO ";
    }
}

SYSTEMTIME resolveLogStartTime(HANDLE hf, const FILETIME& lastWriteUtc) noexcept
{
    FILETIME localFt{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&lastWriteUtc, &localFt) ||
        !FileTimeToSystemTime(&localFt, &st)) {
        GetLocalTime(&st);
        return st;
    }

    char buf[64]{};
    DWORD rd = 0;
    int hh = 0, mm = 0, ss = 0;
    if (ReadFile(hf, buf, sizeof(buf) - 1, &rd, nullptr) && rd > 0 &&
        std::sscanf(buf, "[%2d:%2d:%2d.", &hh, &mm, &ss) == 3 &&
        hh >= 0 && hh < 24 && mm >= 0 && mm < 60 && ss >= 0 && ss < 60) {
        // Session crossed midnight if the first log entry's time is ahead of last-write time.
        const int startSec = hh * 3600 + mm * 60 + ss;
        const int endSec   = st.wHour * 3600 + st.wMinute * 60 + st.wSecond;
        if (startSec > endSec + 60) {
            ULARGE_INTEGER uli{{localFt.dwLowDateTime, localFt.dwHighDateTime}};
            uli.QuadPart -= 24ULL * 3600ULL * 10'000'000ULL;
            localFt = {uli.LowPart, uli.HighPart};
            FileTimeToSystemTime(&localFt, &st);
        }
        st.wHour   = static_cast<WORD>(hh);
        st.wMinute = static_cast<WORD>(mm);
        st.wSecond = static_cast<WORD>(ss);
    }
    return st;
}

std::filesystem::path nextAvailableArchivePath(const std::filesystem::path& logsDir,
                                               const SYSTEMTIME& st)
{
    std::error_code ec;
    const auto base = std::format(L"grml-{:04}{:02}{:02}-{:02}{:02}{:02}",
                                  st.wYear, st.wMonth, st.wDay,
                                  st.wHour, st.wMinute, st.wSecond);

    auto candidate = logsDir / (base + L".log");
    for (int suffix = 1; std::filesystem::exists(candidate, ec); ++suffix) {
        candidate = logsDir / std::format(L"{}-{}.log", base, suffix);
    }
    return candidate;
}

void pruneArchives(const std::filesystem::path& logsDir, size_t keepCount)
{
    std::error_code ec;
    std::vector<std::filesystem::path> archives;
    for (const auto& entry : std::filesystem::directory_iterator(logsDir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const auto& p = entry.path();
        if (p.extension() == L".log" && p.filename().wstring().starts_with(L"grml-")) {
            archives.push_back(p);
        }
    }
    if (archives.size() <= keepCount) return;

    std::nth_element(archives.begin(), archives.begin() + keepCount, archives.end(),
                     [](const auto& a, const auto& b) {
                         return a.filename().wstring() > b.filename().wstring();
                     });
    for (size_t i = keepCount; i < archives.size(); ++i) {
        std::filesystem::remove(archives[i], ec);
    }
}

// Moves the current grml.log into <dataDir>\logs\grml-<timestamp>.log (if non-empty),
// then prunes the archive to keep only the newest `keepArchivedLogs` files.
void archiveAndPrune(const std::filesystem::path& logFilePath, size_t keepArchivedLogs)
{
    std::error_code ec;
    const auto logsDir = logFilePath.parent_path() / L"logs";

    if (keepArchivedLogs > 0) {
        HANDLE hf = CreateFileW(logFilePath.c_str(), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf != INVALID_HANDLE_VALUE) {
            BY_HANDLE_FILE_INFORMATION info{};
            const bool ok = GetFileInformationByHandle(hf, &info) != FALSE;
            const uint64_t size = ok
                ? (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow
                : 0;

            SYSTEMTIME startTime{};
            if (size > 0) {
                startTime = resolveLogStartTime(hf, info.ftLastWriteTime);
            }
            CloseHandle(hf);

            if (size > 0) {
                std::filesystem::create_directories(logsDir, ec);
                if (!ec) {
                    const auto dest = nextAvailableArchivePath(logsDir, startTime);
                    std::filesystem::rename(logFilePath, dest, ec);
                    if (ec) {
                        // Fallback if rename failed (e.g., another process holds a handle without FILE_SHARE_DELETE).
                        std::filesystem::copy_file(logFilePath, dest,
                                                   std::filesystem::copy_options::overwrite_existing, ec);
                        if (!ec) std::filesystem::remove(logFilePath, ec);
                    }
                }
            }
        }
    }

    if (std::filesystem::is_directory(logsDir, ec)) {
        pruneArchives(logsDir, keepArchivedLogs);
    }
}

} // namespace

void init(const std::filesystem::path& logFilePath, size_t keepArchivedLogs)
{
    std::lock_guard lock(g_mutex);
    if (g_file != INVALID_HANDLE_VALUE) {
        CloseHandle(g_file);
        g_file = INVALID_HANDLE_VALUE;
    }

    std::error_code ec;
    if (logFilePath.has_parent_path()) {
        std::filesystem::create_directories(logFilePath.parent_path(), ec);
    }

    archiveAndPrune(logFilePath, keepArchivedLogs);

    g_file = CreateFileW(logFilePath.c_str(),
                         GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr,
                         CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL,
                         nullptr);
}

void flush()
{
    std::lock_guard lock(g_mutex);
    if (g_file != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(g_file);
    }
}

void shutdown()
{
    std::lock_guard lock(g_mutex);
    if (g_file != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(g_file);
        CloseHandle(g_file);
        g_file = INVALID_HANDLE_VALUE;
    }
}

void logMessageV(int32_t level, const char* component, const char* fmt, va_list args)
{
    if (!fmt) return;

    char msgBuf[1536]{};
    if (std::vsnprintf(msgBuf, sizeof(msgBuf), fmt, args) < 0) {
        msgBuf[0] = '\0';
    }

    const char* comp = (component && *component) ? component : "GRML";

    std::lock_guard lock(g_mutex);

    SYSTEMTIME st{};
    GetLocalTime(&st);

    char tsBuf[16]{};
    std::snprintf(tsBuf, sizeof(tsBuf), "%02u:%02u:%02u.%03u",
                  st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

    char lineBuf[2048]{};
    const int lineLen = std::snprintf(lineBuf, sizeof(lineBuf), "[%s] [%s] [%s] %s\r\n",
                                      tsBuf, levelLabel(level), comp, msgBuf);

    if (g_file != INVALID_HANDLE_VALUE && lineLen > 0) {
        const DWORD bytesToWrite = static_cast<DWORD>(
            std::min<size_t>(static_cast<size_t>(lineLen), sizeof(lineBuf) - 1));
        DWORD written = 0;
        WriteFile(g_file, lineBuf, bytesToWrite, &written, nullptr);
        if (level >= GRML_LOG_ERROR) {
            FlushFileBuffers(g_file);
        }
    }

    LogEntry entry;
    std::memcpy(entry.timestamp, tsBuf, sizeof(entry.timestamp));
    entry.level     = level;
    entry.component = comp;
    entry.message   = msgBuf;
    if (g_ring.size() >= kMaxRingEntries) {
        g_ring.pop_front();
    }
    g_ring.push_back(std::move(entry));
}

void logMessage(int32_t level, const char* component, const char* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    logMessageV(level, component, fmt, args);
    va_end(args);
}

std::vector<LogEntry> snapshotRecent(size_t maxCount)
{
    std::lock_guard lock(g_mutex);
    const size_t total = g_ring.size();
    const size_t start = (total > maxCount) ? (total - maxCount) : 0;
    return {g_ring.begin() + static_cast<ptrdiff_t>(start), g_ring.end()};
}

} // namespace grml::logger