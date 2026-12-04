#include "runtime/loading_screen.hpp"
#include "runtime/ring_logger.hpp"
#include "runtime/save_events.hpp"
#include "runtime/ui_host.hpp"
#include "common/ini_util.hpp"

#include <windows.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

namespace grml::overlay {

namespace {

// ── Built-in Pre-Menu Loading Screen State ───────────────────────────────────
std::atomic<bool>        g_coreReady{false};
std::atomic<bool>        g_pluginsReady{false};
std::atomic<bool>        g_loadingScreenEnabled{true};
std::atomic<int>         g_loadingScreenMinMs{1500};
std::atomic<bool>        g_loadingScreenShowDetails{true};
std::atomic<bool>        g_loadingScreenHoldMenu{false};
std::atomic<bool>        g_loadingScreenClosed{false};
std::atomic<bool>        g_loadingScreenDismissed{false};
std::atomic<bool>        g_loadingScreenActive{false};
std::atomic<int>         g_loadingPanelL{0};
std::atomic<int>         g_loadingPanelT{0};
std::atomic<int>         g_loadingPanelR{0};
std::atomic<int>         g_loadingPanelB{0};
std::atomic<int>         g_loadingCloseL{0};
std::atomic<int>         g_loadingCloseT{0};
std::atomic<int>         g_loadingCloseR{0};
std::atomic<int>         g_loadingCloseB{0};
std::atomic<LoadingPhase> g_loadingPhase{LoadingPhase::Booting};
std::atomic<size_t>      g_loadingCurrent{0};
std::atomic<size_t>      g_loadingTotal{0};
std::atomic<DWORD>       g_loadingStartTick{0};
std::atomic<DWORD>       g_lastLoadingLogRefresh{0};

std::mutex               g_loadingNameMutex;
std::string              g_loadingCurrentName;
std::mutex               g_loadingModsMutex;
std::vector<LoadingModEntry> g_loadingMods;
std::mutex               g_loadingGameVersionMutex;
std::string              g_loadingGameVersion;
std::mutex               g_loadingSaveTargetMutex;
std::wstring             g_loadingSaveTarget;
std::vector<logger::LogEntry> g_loadingLogCache;

} // namespace

// ── Configuration & progress feed ────────────────────────────────────────────

void setLoadingScreenConfig(bool enabled,
                            int minDisplayMs,
                            bool showDetails,
                            bool holdMenu)
{
    g_loadingScreenEnabled.store(enabled, std::memory_order_relaxed);
    g_loadingScreenMinMs.store(std::clamp(minDisplayMs, 0, 10000), std::memory_order_relaxed);
    g_loadingScreenShowDetails.store(showDetails, std::memory_order_relaxed);
    g_loadingScreenHoldMenu.store(holdMenu, std::memory_order_relaxed);
    if (!enabled || !holdMenu) {
        g_loadingScreenClosed.store(false, std::memory_order_relaxed);
    }
}

void setLoadingScreenGameVersion(const std::string& gameVersion)
{
    std::lock_guard lock(g_loadingGameVersionMutex);
    g_loadingGameVersion = gameVersion;
}

void setLoadingScreenSaveTarget(const std::wstring& saveName)
{
    std::lock_guard lock(g_loadingSaveTargetMutex);
    g_loadingSaveTarget = saveName;
}

void setCoreReady(bool ready) noexcept
{
    g_coreReady.store(ready, std::memory_order_release);
    if (ready) {
        g_loadingPhase.store(LoadingPhase::CoreReady, std::memory_order_release);
    }
}

void setPluginsReady(bool ready) noexcept
{
    g_pluginsReady.store(ready, std::memory_order_release);
    if (ready) {
        g_loadingPhase.store(LoadingPhase::Ready, std::memory_order_release);
    }
}

bool isCoreReady() noexcept
{
    return g_coreReady.load(std::memory_order_acquire);
}

bool isPluginsReady() noexcept
{
    return g_pluginsReady.load(std::memory_order_acquire);
}

void setLoadingPhase(LoadingPhase phase) noexcept
{
    g_loadingPhase.store(phase, std::memory_order_release);
}

void setLoadingProgress(size_t current, size_t total, const std::string& currentName)
{
    g_loadingCurrent.store(current, std::memory_order_relaxed);
    g_loadingTotal.store(total, std::memory_order_relaxed);
    {
        std::lock_guard lock(g_loadingNameMutex);
        g_loadingCurrentName = currentName;
    }
}

void beginLoadingMods(size_t total)
{
    g_loadingCurrent.store(0, std::memory_order_relaxed);
    g_loadingTotal.store(total, std::memory_order_relaxed);
    {
        std::lock_guard lock(g_loadingNameMutex);
        g_loadingCurrentName.clear();
    }
    {
        std::lock_guard lock(g_loadingModsMutex);
        g_loadingMods.clear();
    }
    g_loadingPhase.store(LoadingPhase::LoadingPlugins, std::memory_order_release);
}

void finishLoadingMod(const std::string& name,
                      const std::string& version,
                      const std::string& author,
                      const std::string& loaderApi,
                      const std::string& status,
                      bool failed)
{
    std::lock_guard lock(g_loadingModsMutex);
    g_loadingMods.push_back({name, version, author, loaderApi, status, failed});
}

// ── Input ────────────────────────────────────────────────────────────────────

bool isLoadingScreenActive() noexcept
{
    return g_loadingScreenActive.load(std::memory_order_relaxed);
}

void dismissLoadingScreenForSaveLoad() noexcept
{
    // The debug hold-open keeps the screen up for inspection even across a
    // direct-save launch; otherwise hand the display back to the game as soon
    // as the load sequence starts so its own loading screen is visible.
    if (g_loadingScreenHoldMenu.load(std::memory_order_relaxed)) return;
    g_loadingScreenDismissed.store(true, std::memory_order_relaxed);
    g_loadingScreenActive.store(false, std::memory_order_relaxed);
}

bool handleLoadingScreenClick(int clientX, int clientY) noexcept
{
    if (!g_loadingScreenHoldMenu.load(std::memory_order_relaxed) ||
        !g_loadingScreenActive.load(std::memory_order_relaxed) ||
        g_loadingScreenClosed.load(std::memory_order_relaxed)) {
        return false;
    }

    const bool inClose = clientX >= g_loadingCloseL.load(std::memory_order_relaxed) &&
                         clientX <= g_loadingCloseR.load(std::memory_order_relaxed) &&
                         clientY >= g_loadingCloseT.load(std::memory_order_relaxed) &&
                         clientY <= g_loadingCloseB.load(std::memory_order_relaxed);
    const bool outside = clientX < g_loadingPanelL.load(std::memory_order_relaxed) ||
                         clientX > g_loadingPanelR.load(std::memory_order_relaxed) ||
                         clientY < g_loadingPanelT.load(std::memory_order_relaxed) ||
                         clientY > g_loadingPanelB.load(std::memory_order_relaxed);
    if (!inClose && !outside) return false;

    g_loadingScreenClosed.store(true, std::memory_order_relaxed);
    return true;
}

// ── Rendering ────────────────────────────────────────────────────────────────

// Minimal fullscreen cover shown during a launcher quick-load (direct save)
// when the full loading screen is disabled. The main menu may already be up and
// the load can take a moment to start, so this makes it obvious that a specific
// save is being launched rather than looking like a hang.
static void renderQuickLaunchOverlay()
{
    g_loadingScreenActive.store(true, std::memory_order_relaxed);

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    ImGui::GetIO().MouseDrawCursor = true;

    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* bg    = ImGui::GetBackgroundDrawList();
    bg->AddRectFilled(
        vp->WorkPos,
        ImVec2(vp->WorkPos.x + vp->WorkSize.x, vp->WorkPos.y + vp->WorkSize.y),
        IM_COL32(6, 7, 10, 235));

    std::wstring saveTarget;
    {
        std::lock_guard lock(g_loadingSaveTargetMutex);
        saveTarget = g_loadingSaveTarget;
    }
    const std::string name =
        saveTarget.empty() ? std::string("...") : wideToUtf8(saveTarget);

    const float cx = vp->WorkPos.x + vp->WorkSize.x * 0.5f;
    const float cy = vp->WorkPos.y + vp->WorkSize.y * 0.5f;

    const char* title = "QUICK LAUNCHING SAVE";
    if (ImFont* bold = ui::fontBold()) ImGui::PushFont(bold);
    const ImVec2 ts = ImGui::CalcTextSize(title);
    bg->AddText(ImVec2(cx - ts.x * 0.5f, cy - ts.y - 8.f),
                IM_COL32(232, 196, 118, 255), title);
    if (ui::fontBold()) ImGui::PopFont();

    const ImVec2 ns = ImGui::CalcTextSize(name.c_str());
    bg->AddText(ImVec2(cx - ns.x * 0.5f, cy + 8.f),
                IM_COL32(236, 238, 242, 255), name.c_str());

    ui::submitFrame();
}

// Minimal fullscreen cover shown during a normal launch when the full loading
// screen is disabled, so it is obvious GRML is still loading mods rather than
// the game looking like a hang. The cover also keeps the menu input gated
// (isLoadingScreenActive) until every plugin is ready.
static void renderModsLoadingOverlay()
{
    g_loadingScreenActive.store(true, std::memory_order_relaxed);

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    ImGui::GetIO().MouseDrawCursor = true;

    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* bg    = ImGui::GetBackgroundDrawList();
    bg->AddRectFilled(
        vp->WorkPos,
        ImVec2(vp->WorkPos.x + vp->WorkSize.x, vp->WorkPos.y + vp->WorkSize.y),
        IM_COL32(6, 7, 10, 235));

    const float cx = vp->WorkPos.x + vp->WorkSize.x * 0.5f;
    const float cy = vp->WorkPos.y + vp->WorkSize.y * 0.5f;

    const char* title = "LOADING MODS...";
    if (ImFont* bold = ui::fontBold()) ImGui::PushFont(bold);
    const ImVec2 ts = ImGui::CalcTextSize(title);
    bg->AddText(ImVec2(cx - ts.x * 0.5f, cy - ts.y * 0.5f),
                IM_COL32(232, 196, 118, 255), title);
    if (ui::fontBold()) ImGui::PopFont();

    ui::submitFrame();
}

void renderLoadingScreen()
{
    const bool closed    = g_loadingScreenClosed.load(std::memory_order_relaxed);
    const bool dismissed = g_loadingScreenDismissed.load(std::memory_order_relaxed);
    if (closed || dismissed) {
        g_loadingScreenActive.store(false, std::memory_order_relaxed);
        return;
    }

    // With the full loading screen disabled, still cover a launcher quick-load
    // with the minimal message so the wait is not mistaken for a stall.
    if (!g_loadingScreenEnabled.load(std::memory_order_relaxed)) {
        if (save_events::hasPendingAutoLoad()) {
            renderQuickLaunchOverlay();
        } else if (!isPluginsReady()) {
            renderModsLoadingOverlay();
        } else {
            g_loadingScreenActive.store(false, std::memory_order_relaxed);
        }
        return;
    }

    const DWORD now = static_cast<DWORD>(GetTickCount64());
    if (g_loadingStartTick.load(std::memory_order_relaxed) == 0) {
        g_loadingStartTick.store(now, std::memory_order_relaxed);
    }
    const DWORD elapsed = now - g_loadingStartTick.load(std::memory_order_relaxed);
    const bool pluginsReady = g_pluginsReady.load(std::memory_order_acquire);
    const DWORD minDisplayMs = static_cast<DWORD>(g_loadingScreenMinMs.load(std::memory_order_relaxed));
    const bool holdMenu = g_loadingScreenHoldMenu.load(std::memory_order_relaxed);

    const bool menuReady = ui::mainMenuReady();
    const bool inGame = ui::inGameActive();
    const bool autoLoadPending = save_events::hasPendingAutoLoad();
    const bool saveLoadInProgress = save_events::isSaveLoadInProgress();

    // Keep the overlay up while the game is still booting. For a normal launch
    // it fades once the main menu is ready. Direct-save hands off as soon as the
    // load sequence starts (see dismissLoadingScreenForSaveLoad) so the game's
    // own loading screen is visible and interactive.
    if (pluginsReady && elapsed >= minDisplayMs && !holdMenu) {
        if (inGame) {
            g_loadingScreenDismissed.store(true, std::memory_order_relaxed);
            g_loadingScreenActive.store(false, std::memory_order_relaxed);
            return;
        }
        if (menuReady && !autoLoadPending && !saveLoadInProgress) {
            g_loadingScreenDismissed.store(true, std::memory_order_relaxed);
            g_loadingScreenActive.store(false, std::memory_order_relaxed);
            return;
        }
    }

    g_loadingScreenActive.store(true, std::memory_order_relaxed);

    const bool showDetails = g_loadingScreenShowDetails.load(std::memory_order_relaxed);

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    ImGui::GetIO().MouseDrawCursor = true;

    if (now - g_lastLoadingLogRefresh.load(std::memory_order_relaxed) >= 200) {
        g_loadingLogCache = logger::snapshotRecent(512);
        g_lastLoadingLogRefresh.store(now, std::memory_order_relaxed);
    }

    std::string currentName;
    {
        std::lock_guard lock(g_loadingNameMutex);
        currentName = g_loadingCurrentName;
    }
    std::vector<LoadingModEntry> modEntries;
    {
        std::lock_guard lock(g_loadingModsMutex);
        modEntries = g_loadingMods;
    }
    std::string gameVersion;
    {
        std::lock_guard lock(g_loadingGameVersionMutex);
        gameVersion = g_loadingGameVersion;
    }
    std::wstring saveTarget;
    {
        std::lock_guard lock(g_loadingSaveTargetMutex);
        saveTarget = g_loadingSaveTarget;
    }

    const size_t current = g_loadingCurrent.load(std::memory_order_relaxed);
    const size_t total = g_loadingTotal.load(std::memory_order_relaxed);
    const LoadingPhase phase = g_loadingPhase.load(std::memory_order_relaxed);

    float progress = 0.05f;
    const char* phaseText = "Initializing GRML";
    switch (phase) {
    case LoadingPhase::Booting:
        progress = 0.08f;
        phaseText = "Installing core hooks";
        break;
    case LoadingPhase::CoreReady:
        progress = 0.32f;
        phaseText = "Core ready";
        break;
    case LoadingPhase::LoadingPlugins:
        progress = (total > 0)
            ? (0.35f + 0.55f * (static_cast<float>(current) / static_cast<float>(total)))
            : 0.55f;
        phaseText = "Loading mods";
        break;
    case LoadingPhase::Ready:
        progress = 1.0f;
        phaseText = "Ready";
        break;
    }
    progress = std::clamp(progress, 0.f, 1.f);

    // While the game is still booting the log follows new output. Once the main
    // menu (or in-game state) is reached the screen is only held open for
    // inspection, so the log becomes purely manual.
    const bool menuHold = menuReady && !autoLoadPending && !saveLoadInProgress;
    const bool pinLogToBottom = !menuHold && !inGame;

    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::GetBackgroundDrawList()->AddRectFilled(
        vp->WorkPos,
        ImVec2(vp->WorkPos.x + vp->WorkSize.x, vp->WorkPos.y + vp->WorkSize.y),
        IM_COL32(6, 7, 10, 225));

    const float panelW = std::max(640.f, vp->WorkSize.x * 0.80f);
    const float panelH = std::max(400.f, vp->WorkSize.y * 0.80f);
    ImGui::SetNextWindowPos(
        ImVec2(vp->WorkPos.x + (vp->WorkSize.x - panelW) * 0.5f,
               vp->WorkPos.y + (vp->WorkSize.y - panelH) * 0.5f),
        ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(panelW, panelH), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(19, 21, 25, 255));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(25, 27, 32, 255));
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(42, 46, 53, 255));
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("###GRML_LoadingScreen", nullptr, flags)) {
        const ImVec2 panelPos = ImGui::GetWindowPos();
        ImDrawList* panelDl = ImGui::GetWindowDrawList();
        g_loadingPanelL.store(static_cast<int>(panelPos.x), std::memory_order_relaxed);
        g_loadingPanelT.store(static_cast<int>(panelPos.y), std::memory_order_relaxed);
        g_loadingPanelR.store(static_cast<int>(panelPos.x + panelW), std::memory_order_relaxed);
        g_loadingPanelB.store(static_cast<int>(panelPos.y + panelH), std::memory_order_relaxed);

        // The main menu swallows ImGui input, so poll the physical button as a
        // fallback for closing the held-open panel.
        static bool s_prevLeftDown = false;
        const bool leftDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        if (holdMenu && leftDown && !s_prevLeftDown) {
            int cx = 0, cy = 0;
            if (ui::cursorClientPos(cx, cy)) {
                handleLoadingScreenClick(cx, cy);
            }
        }
        s_prevLeftDown = leftDown;

        if (holdMenu && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            const ImVec2 mouse = ImGui::GetMousePos();
            if (mouse.x < panelPos.x || mouse.y < panelPos.y ||
                mouse.x > panelPos.x + panelW || mouse.y > panelPos.y + panelH) {
                g_loadingScreenClosed.store(true, std::memory_order_relaxed);
            }
        }

        // ── Topbar (same visual language as F9) ──────────────────────────────
        const float topH = 44.f;
        panelDl->AddRectFilled(panelPos,
                               ImVec2(panelPos.x + panelW, panelPos.y + topH),
                               IM_COL32(24, 27, 32, 255), 6.f,
                               ImDrawFlags_RoundCornersTop);
        panelDl->AddLine(ImVec2(panelPos.x, panelPos.y + topH - 1.f),
                         ImVec2(panelPos.x + panelW, panelPos.y + topH - 1.f),
                         IM_COL32(42, 46, 53, 255), 1.f);

        const char* brandText = "GLORIOUS REPUBLIC MOD LOADER";
        if (ImFont* bold = ui::fontBold()) ImGui::PushFont(bold);
        const ImVec2 brandSz = ImGui::CalcTextSize(brandText);
        panelDl->AddText(ImVec2(panelPos.x + 14.f, panelPos.y + (topH - brandSz.y) * 0.5f),
                         IM_COL32(232, 196, 118, 255), brandText);
        if (ui::fontBold()) ImGui::PopFont();

        char metaBuf[160]{};
        std::snprintf(metaBuf, sizeof(metaBuf), "v%s  |  SOVIET64 %s",
                      GRML_BUILD_VERSION, gameVersion.empty() ? "unknown" : gameVersion.c_str());
        const ImVec2 metaSz = ImGui::CalcTextSize(metaBuf);
        panelDl->AddText(ImVec2(panelPos.x + 14.f + brandSz.x + 8.f,
                                panelPos.y + (topH - metaSz.y) * 0.5f),
                         IM_COL32(154, 160, 170, 255), metaBuf);

        const float closeGap = holdMenu ? 30.f : 0.f;
        const char* stateText = (phase == LoadingPhase::Ready) ? "READY" : "PRE-MENU";
        const ImVec2 stateSz = ImGui::CalcTextSize(stateText);
        const float stateW = stateSz.x + 18.f;
        const float stateH = 22.f;
        const ImVec2 stateMin(panelPos.x + panelW - stateW - 12.f - closeGap,
                              panelPos.y + (topH - stateH) * 0.5f);
        panelDl->AddRectFilled(stateMin,
                               ImVec2(stateMin.x + stateW, stateMin.y + stateH),
                               IM_COL32(212, 168, 83, 255), 4.f);
        panelDl->AddText(ImVec2(stateMin.x + 9.f, stateMin.y + (stateH - stateSz.y) * 0.5f),
                         IM_COL32(22, 20, 16, 255), stateText);

        if (holdMenu) {
            const float btnSz = 24.f;
            const float btnX = panelPos.x + panelW - 10.f - btnSz;
            const float btnY = panelPos.y + (topH - btnSz) * 0.5f;
            g_loadingCloseL.store(static_cast<int>(btnX), std::memory_order_relaxed);
            g_loadingCloseT.store(static_cast<int>(btnY), std::memory_order_relaxed);
            g_loadingCloseR.store(static_cast<int>(btnX + btnSz), std::memory_order_relaxed);
            g_loadingCloseB.store(static_cast<int>(btnY + btnSz), std::memory_order_relaxed);
            ImGui::SetCursorScreenPos(ImVec2(btnX, btnY));
            if (ImGui::InvisibleButton("##grml_loading_close", ImVec2(btnSz, btnSz))) {
                g_loadingScreenClosed.store(true, std::memory_order_relaxed);
            }
            const bool closeHov = ImGui::IsItemHovered();
            if (closeHov) {
                panelDl->AddRectFilled(ImVec2(btnX, btnY),
                                       ImVec2(btnX + btnSz, btnY + btnSz),
                                       IM_COL32(179, 57, 43, 220), 4.f);
            }
            const ImU32 xCol = closeHov ? IM_COL32(255, 255, 255, 255)
                                        : IM_COL32(154, 160, 170, 255);
            const float xPad = 7.f;
            panelDl->AddLine(ImVec2(btnX + xPad, btnY + xPad),
                             ImVec2(btnX + btnSz - xPad, btnY + btnSz - xPad), xCol, 1.5f);
            panelDl->AddLine(ImVec2(btnX + btnSz - xPad, btnY + xPad),
                             ImVec2(btnX + xPad, btnY + btnSz - xPad), xCol, 1.5f);
        }

        // ── Content pane ────────────────────────────────────────────────────
        ImGui::SetCursorPos(ImVec2(0.f, topH));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(19, 21, 25, 255));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.f, 14.f));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.f);
        if (ImGui::BeginChild("##grml_loading_content", ImVec2(panelW, panelH - topH),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                              ImGuiWindowFlags_NoScrollbar)) {
            char progressLabel[160]{};
            if (phase == LoadingPhase::LoadingPlugins && total > 0) {
                std::snprintf(progressLabel, sizeof(progressLabel), "%s  %zu/%zu",
                              phaseText, current, total);
            } else {
                std::snprintf(progressLabel, sizeof(progressLabel), "%s", phaseText);
            }

            if (ui::beginPanelCard("##card_loading_progress", "Boot Sequence")) {
                ImGui::ProgressBar(progress, ImVec2(-1.f, 18.f), progressLabel);
                ImGui::Spacing();
                if (!currentName.empty() && phase == LoadingPhase::LoadingPlugins) {
                    ImGui::TextColored(ImVec4(0.831f, 0.659f, 0.325f, 1.f),
                                       "Loading: %s", currentName.c_str());
                } else if (!saveTarget.empty() &&
                           (phase == LoadingPhase::Ready || autoLoadPending || saveLoadInProgress)) {
                    ImGui::TextColored(ImVec4(0.831f, 0.659f, 0.325f, 1.f),
                                       "Preparing save: %s", wideToUtf8(saveTarget).c_str());
                }
            }
            ui::endPanelCard();

            // Split the remaining vertical space between the mod list and the
            // runtime log so both stay visible regardless of plugin count. The
            // content pane is fixed (NoScrollbar); reserve a 1px guard so the
            // sub-pixel height of the auto-sized Boot Sequence card can never
            // push the cards past the clip and hide the log's last row.
            const float itemSpacing = ImGui::GetStyle().ItemSpacing.y;
            const float remaining   = ImGui::GetContentRegionAvail().y - 1.f;
            float modsH = 0.f;
            float logH  = 0.f;
            if (showDetails) {
                const float usable = std::max(120.f, remaining - itemSpacing * 2.f);
                modsH = std::max(72.f, std::floor(usable * 0.45f));
                logH  = std::max(72.f, usable - modsH);
            } else {
                logH = std::max(80.f, remaining - itemSpacing);
            }

            if (showDetails) {
                ImGui::Spacing();
                // Fixed-height card with a pinned header: only the table below the
                // "Mods" title scrolls, the title itself stays put.
                if (ui::beginPanelCard("##card_loading_mods", nullptr, modsH)) {
                    if (ImFont* bold = ui::fontBold()) ImGui::PushFont(bold);
                    ImGui::TextColored(ImVec4(0.910f, 0.769f, 0.463f, 1.f), "Mods");
                    if (ui::fontBold()) ImGui::PopFont();
                    ImGui::Spacing();

                    const float modsListH = std::max(24.f, ImGui::GetContentRegionAvail().y - 1.f);
                    if (ImGui::BeginChild("##grml_loading_mods_list", ImVec2(0.f, modsListH),
                                          ImGuiChildFlags_AlwaysUseWindowPadding, 0)) {
                        if (modEntries.empty()) {
                            ImGui::TextDisabled("No external plugin DLLs are enabled.");
                        } else if (ImGui::BeginTable("##grml_loading_mods_tbl", 6,
                                                     ImGuiTableFlags_Borders |
                                                     ImGuiTableFlags_RowBg |
                                                     ImGuiTableFlags_SizingStretchProp)) {
                            ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 28.f);
                            ImGui::TableSetupColumn("Mod");
                            ImGui::TableSetupColumn("Version", ImGuiTableColumnFlags_WidthFixed, 72.f);
                            ImGui::TableSetupColumn("Author", ImGuiTableColumnFlags_WidthFixed, 95.f);
                            ImGui::TableSetupColumn("ABI", ImGuiTableColumnFlags_WidthFixed, 75.f);
                            ImGui::TableSetupColumn("Status");
                            ImGui::TableHeadersRow();
                            for (size_t i = 0; i < modEntries.size(); ++i) {
                                const auto& e = modEntries[i];
                                ImGui::TableNextRow();
                                ImGui::TableNextColumn();
                                ImGui::Text("%zu", i + 1);
                                ImGui::TableNextColumn();
                                ImGui::TextUnformatted(e.name.c_str());
                                ImGui::TableNextColumn();
                                ImGui::TextUnformatted(e.version.empty() ? "unversioned" : e.version.c_str());
                                ImGui::TableNextColumn();
                                ImGui::TextUnformatted(e.author.empty() ? "-" : e.author.c_str());
                                ImGui::TableNextColumn();
                                ImGui::TextUnformatted(e.loaderApi.empty() ? "Raw DLL" : e.loaderApi.c_str());
                                ImGui::TableNextColumn();
                                if (e.failed) {
                                    ImGui::TextColored(ImVec4(0.95f, 0.38f, 0.35f, 1.f),
                                                       "%s", e.status.c_str());
                                } else {
                                    ImGui::TextColored(ImVec4(0.65f, 0.85f, 0.45f, 1.f),
                                                       "%s", e.status.c_str());
                                }
                            }
                            ImGui::EndTable();
                        }
                    }
                    ImGui::EndChild();
                }
                ui::endPanelCard();
            }

            ImGui::Spacing();
            if (ui::beginPanelCard("##card_loading_log", "Runtime Log", logH)) {
                const float logListH = std::max(24.f, ImGui::GetContentRegionAvail().y - 1.f);
                if (ImGui::BeginChild("##grml_loading_log_lines", ImVec2(0.f, logListH),
                                      ImGuiChildFlags_Borders |
                                      ImGuiChildFlags_AlwaysUseWindowPadding, 0)) {
                    if (ImFont* mono = ui::fontMono()) ImGui::PushFont(mono);
                    for (size_t i = 0; i < g_loadingLogCache.size(); ++i) {
                        const auto& e = g_loadingLogCache[i];
                        ImVec4 col(0.604f, 0.627f, 0.667f, 1.f);
                        if (e.level == GRML_LOG_WARN) col = ImVec4(0.95f, 0.76f, 0.30f, 1.f);
                        else if (e.level == GRML_LOG_ERROR) col = ImVec4(0.95f, 0.38f, 0.35f, 1.f);
                        ImGui::TextColored(col, "%s [%s] %s",
                                           e.timestamp, e.component.c_str(), e.message.c_str());
                    }
                    if (ui::fontMono()) ImGui::PopFont();
                    // Follow new output while the game is still booting. SetScrollHereY
                    // records the last line as the target; ImGui clamps it to the fresh
                    // ScrollMax at the next Begin. (SetScrollY(FLT_MAX) is a no-op: FLT_MAX
                    // is ImGui's "no scroll target" sentinel.)
                    if (pinLogToBottom && !g_loadingLogCache.empty()) {
                        ImGui::SetScrollHereY(1.0f);
                    }
                }
                ImGui::EndChild();
            }
            ui::endPanelCard();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
    }
    ImGui::End();
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(3);
    ui::submitFrame();
}

} // namespace grml::overlay
