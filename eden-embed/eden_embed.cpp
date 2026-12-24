// SPDX-License-Identifier: GPL-3.0-or-later
// eden_embed: runs Eden inside the calling process and draws into a window the caller owns.
// Modelled on src/yuzu_cmd/yuzu.cpp (the SDL frontend) at Eden commit 3726c5790d.
// This file is copied into the Eden source tree (src/eden_embed/) by the build; it is not part of PokeJohn's own sources.

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <cwchar>
#include <csignal>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <stop_token>
#include <thread>
#include <vector>

#include "common/logging.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/cpu_manager.h"
#include "core/crypto/key_manager.h"
#include "core/file_sys/registered_cache.h"
#include "core/file_sys/vfs/vfs_real.h"
#include "core/hle/service/am/applet_manager.h"
#include "core/hle/service/filesystem/filesystem.h"
#include "core/launch_params.h"
#include "core/loader/loader.h"
#include "frontend_common/config.h"
#include "hid_core/frontend/emulated_controller.h"
#include "hid_core/hid_core.h"
#include "input_common/drivers/keyboard.h"
#include "input_common/main.h"
#include "video_core/gpu.h"
#ifdef HAS_RESHADE
#include "video_core/post_processing/fx_preset.h"
#endif
#include "video_core/rasterizer_interface.h"
#include "video_core/renderer_base.h"
#include "yuzu_cmd/sdl_config.h"

#ifdef _WIN32
#include <windows.h>
import common.windows;
#endif

import common;
import common.settings;
import common.fs;
import common.frontend;
import network;

#include "eden_embed.h"

namespace {

class DummyContext final : public Core::Frontend::GraphicsContext {};

// A window that is not ours: the host gives us its HWND and tells us its size.
class EmbedWindow final : public Core::Frontend::EmuWindow {
public:
    EmbedWindow(void* hwnd, int w, int h) {
        window_info.type = Core::Frontend::WindowSystemType::Windows;
        window_info.render_surface = hwnd;
        window_info.render_surface_scale = 1.0f;
        Resize(w, h);
    }
    void Resize(int w, int h) {
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        NotifyClientAreaSizeChanged({static_cast<u32>(w), static_cast<u32>(h)});
        UpdateCurrentFramebufferLayout(static_cast<u32>(w), static_cast<u32>(h));
    }
    std::unique_ptr<Core::Frontend::GraphicsContext> CreateSharedContext() const override {
        return std::make_unique<DummyContext>();
    }
    bool IsShown() const override {
        return true;
    }
};


// ---- our own log, written next to eden_embed.dll (eden_embed.log) and used by the crash catcher ----
std::filesystem::path ModuleDir() {
#ifdef _WIN32
    HMODULE mod = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&ModuleDir), &mod);
    wchar_t buf[MAX_PATH * 2] = {};
    GetModuleFileNameW(mod, buf, static_cast<DWORD>(std::size(buf)));
    return std::filesystem::path(buf).parent_path();
#else
    return std::filesystem::current_path();
#endif
}

void Trace(const char* fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    static std::mutex m;
    std::scoped_lock lk{m};
    FILE* f = nullptr;
#ifdef _WIN32
    _wfopen_s(&f, (ModuleDir() / L"eden_embed.log").c_str(), L"ab");
#endif
    if (!f) return;
    const std::time_t t = std::time(nullptr);
    char ts[32] = {};
    std::strftime(ts, sizeof ts, "%H:%M:%S", std::localtime(&t));
    std::fprintf(f, "[%s] %s\r\n", ts, msg);
    std::fflush(f);
    std::fclose(f);
}

#ifdef _WIN32
LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep) {
    Trace("CRASH: exception code 0x%08lX at %p (thread %lu)", ep->ExceptionRecord->ExceptionCode,
          ep->ExceptionRecord->ExceptionAddress, GetCurrentThreadId());
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        ep->ExceptionRecord->NumberParameters >= 2) {
        Trace("  access violation: %s address %p",
              ep->ExceptionRecord->ExceptionInformation[0] == 0 ? "reading" : "writing",
              reinterpret_cast<void*>(ep->ExceptionRecord->ExceptionInformation[1]));
    }
    void* frames[32] = {};
    const USHORT n = RtlCaptureStackBackTrace(0, 32, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
        HMODULE mod = nullptr;
        wchar_t name[MAX_PATH] = {};
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(frames[i]), &mod) && mod) {
            GetModuleFileNameW(mod, name, MAX_PATH);
            const wchar_t* base = wcsrchr(name, L'\\');
            Trace("  frame %u: %ls + 0x%llX", i, base ? base + 1 : name,
                  static_cast<unsigned long long>(reinterpret_cast<char*>(frames[i]) - reinterpret_cast<char*>(mod)));
        } else {
            Trace("  frame %u: %p", i, frames[i]);
        }
    }
    Common::Log::Stop(); // flush Eden's own log file too
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

void TerminateHandler() {
    Trace("CRASH: std::terminate called (an uncaught C++ exception or abort)");
    Common::Log::Stop();
    std::abort();
}

void InstallCrashCatchers() {
#ifdef _WIN32
    SetUnhandledExceptionFilter(CrashFilter);
#endif
    std::set_terminate(TerminateHandler);
    std::signal(SIGABRT, [](int) { Trace("CRASH: abort() called"); Common::Log::Stop(); });
}

struct State {
    FileSys::ManualContentProvider running_game; // declared first: must outlive the system, which points at it
    Core::System system{};
    InputCommon::InputSubsystem input_subsystem{};
    std::unique_ptr<EmbedWindow> window;
    std::jthread input_pump; // declared last: stopped and joined before the rest is destroyed
};

std::unique_ptr<State> g_state;
std::atomic<bool> g_exit_requested{false};
std::atomic<int> g_key_calls{0};
std::filesystem::path g_settings_dir; // set by the host (eden_set_settings_dir); empty = folder "eden_settings" next to the DLL
std::unique_ptr<SdlConfig> g_config;
std::atomic<unsigned long long> g_seen_buttons{0};
std::filesystem::path g_custom_dir; // normal Eden's per-game settings (read only); empty = not used

// Controller type override set by the host before eden_start: 0 = automatic, 1 = Pro, 2 = dual Joy-Con,
// 3 = Handheld, 4 = left Joy-Con, 5 = right Joy-Con.
std::atomic<int> g_controller_override{0};
std::atomic<bool> g_want_handheld{false}; // the bar's DOCKED / HANDHELD button

// Pokemon: Let's Go Pikachu / Eevee (title ids 010003F003A34000 / 0100187003A36000; updates end in ...800) refuse a
// Pro Controller and dual Joy-Cons ("Controller type N is not supported. Disconnecting controller"): they take the
// Handheld controller or single Joy-Cons only (Eden PR #4808 says the same). Matches the 13-digit id prefix in the
// game's file name (the usual "[010003F003A34000]" tag).
bool IsLetsGoPath(const std::string& path) {
    std::string up = path;
    for (char& c : up) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return up.find("010003F003A34") != std::string::npos || up.find("0100187003A36") != std::string::npos;
}

// Applies the console mode / slot arrangement that goes with the player 1 controller type (called at start
// and again when a pad is plugged in later).
void ArrangeForType(Settings::ControllerType type) {
    if (type != Settings::ControllerType::Handheld) {
        // Docked is the default; this also undoes a "handheld" value saved in the settings file by an earlier run.
        Settings::values.use_docked_mode.SetValue(g_want_handheld ? Settings::ConsoleMode::Handheld
                                                                   : Settings::ConsoleMode::Docked);
        Settings::values.players.GetValue()[8].connected = false;
        Trace("console mode: %s", g_want_handheld ? "handheld" : "docked");
    }
    if (type == Settings::ControllerType::Handheld) {
        // Same as choosing "Handheld" for player 1 in Eden's controls: the Handheld slot (settings index 8)
        // gets the bindings and is connected; the console is in handheld (not docked) mode.
        auto& players = Settings::values.players.GetValue();
        players[8].buttons = players[0].buttons;
        players[8].analogs = players[0].analogs;
        players[8].controller_type = Settings::ControllerType::Handheld;
        players[8].connected = true;
        Settings::values.use_docked_mode.SetValue(Settings::ConsoleMode::Handheld);
        Trace("Handheld slot configured with the same bindings; handheld mode on");
        Trace("  handheld A binding = %s", players[8].buttons[Settings::NativeButton::A].c_str());
        Trace("  handheld LStick binding = %s", players[8].analogs[Settings::NativeAnalog::LStick].c_str());
    }
    if (type == Settings::ControllerType::RightJoycon || type == Settings::ControllerType::LeftJoycon) {
        // DOCKED mode with ONE upright Joy-Con (the way Eden PR #4808 plays Let's Go docked): no Handheld controller.
        auto& players = Settings::values.players.GetValue();
        auto& p1 = players[0];
        players[8].connected = false;
        p1.connected = true;
        Settings::values.use_docked_mode.SetValue(Settings::ConsoleMode::Docked);
        if (type == Settings::ControllerType::RightJoycon) {
            // A right Joy-Con has one stick (its right stick slot): feed it from the pad's left stick / arrow keys.
            p1.analogs[Settings::NativeAnalog::RStick] = p1.analogs[Settings::NativeAnalog::LStick];
            Trace("docked, right Joy-Con: its stick follows the left stick / arrow keys");
        } else {
            // A left Joy-Con has a D-pad of four buttons: they become the pad face buttons BY POSITION (right = A).
            p1.buttons[Settings::NativeButton::DUp] = p1.buttons[Settings::NativeButton::X];
            p1.buttons[Settings::NativeButton::DRight] = p1.buttons[Settings::NativeButton::A];
            p1.buttons[Settings::NativeButton::DDown] = p1.buttons[Settings::NativeButton::B];
            p1.buttons[Settings::NativeButton::DLeft] = p1.buttons[Settings::NativeButton::Y];
            Trace("docked, left Joy-Con: its four buttons are the face buttons by position");
        }
    }
}

std::atomic<bool> g_pad_mapped{false};
std::atomic<bool> g_hotplug_ready{false};
std::atomic<int> g_pad_type{1}; // Settings::ControllerType of player 1, as int

// Finds the first SDL gamepad; returns false when none is connected (yet).
bool FindPad(State& s, Common::ParamPackage& pad) {
    for (const auto& dev : s.input_subsystem.GetInputDevices()) {
        if (dev.Get("engine", "") == "sdl") {
            pad = dev;
            return true;
        }
    }
    return false;
}

// Writes Eden's default mapping for this pad into player 1.
void AssignPadMapping(State& s, const Common::ParamPackage& pad) {
    auto& player = Settings::values.players.GetValue()[0];
    int nb = 0, na = 0;
    for (const auto& [id, param] : s.input_subsystem.GetButtonMappingForDevice(pad)) {
        player.buttons[static_cast<size_t>(id)] = param.Serialize();
        ++nb;
    }
    for (const auto& [id, param] : s.input_subsystem.GetAnalogMappingForDevice(pad)) {
        player.analogs[static_cast<size_t>(id)] = param.Serialize();
        ++na;
    }
    Trace("controller mapped: %d buttons, %d sticks", nb, na);
}

// Eden's SDL config only binds KEYBOARD keys by default, so a plugged-in controller would do nothing.
// If a gamepad is present, map player 1 to it using Eden's own default mapping for that device.
// Otherwise the keyboard bindings from the config stay (default: A S Z X, arrow keys, Q W, M N, 1 2).
void ApplyControllerMapping(State& s, const std::string& game_path) {
    Settings::ControllerType type = Settings::ControllerType::ProController;
    const char* why = "default (Pro Controller)";
    switch (g_controller_override.load()) {
    case 1: type = Settings::ControllerType::ProController; why = "set by host: Pro"; break;
    case 2: type = Settings::ControllerType::DualJoyconDetached; why = "set by host: dual Joy-Con"; break;
    case 3: type = Settings::ControllerType::Handheld; why = "set by host: Handheld"; break;
    case 4: type = Settings::ControllerType::LeftJoycon; why = "set by host: left Joy-Con"; break;
    case 5: type = Settings::ControllerType::RightJoycon; why = "set by host: right Joy-Con"; break;
    default:
        if (IsLetsGoPath(game_path) && g_want_handheld) {
            type = Settings::ControllerType::Handheld;
            why = "Let's Go, handheld: Handheld controller";
        } else if (IsLetsGoPath(game_path)) {
            // Docked with one upright right Joy-Con (tested: keyboard and pad work). Handheld stays available (type 3).
            type = Settings::ControllerType::RightJoycon;
            why = "Let's Go detected: docked, single right Joy-Con";
        }
        break;
    }
    {
        auto& p1 = Settings::values.players.GetValue()[0];
        if (type == Settings::ControllerType::Handheld) {
            p1.controller_type = Settings::ControllerType::ProController;
            p1.connected = false; // the Handheld slot plays instead of player 1
        } else {
            p1.controller_type = type;
            p1.connected = true;
        }
        Trace("player 1 controller type: %s", why);
    }
    // Always start from the KEYBOARD defaults: whatever the config file holds (e.g. an old controller mapping) is replaced.
    {
        auto& p1 = Settings::values.players.GetValue()[0];
        for (int i = 0; i < Settings::NativeButton::NumButtons; ++i) {
            p1.buttons[i] = InputCommon::GenerateKeyboardParam(SdlConfig::default_buttons[i]);
        }
        for (int i = 0; i < Settings::NativeAnalog::NumAnalogs; ++i) {
            p1.analogs[i] = InputCommon::GenerateAnalogParamFromKeys(
                SdlConfig::default_analogs[i][0], SdlConfig::default_analogs[i][1],
                SdlConfig::default_analogs[i][2], SdlConfig::default_analogs[i][3],
                SdlConfig::default_stick_mod[i], 0.5f);
        }
        Trace("keyboard defaults applied to player 1");
    }
    const auto finish = [type] { ArrangeForType(type); };
    g_pad_type = static_cast<int>(type);
    Common::ParamPackage pad;
    bool found = false;
    // SDL reports gamepads from its own thread shortly after start: wait up to about 1.5 s.
    for (int i = 0; i < 30 && !found; ++i) {
        found = FindPad(s, pad);
        if (!found) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (!found) {
        Trace("no controller found at start: keyboard mapping is used (a pad plugged in later is picked up)");
        finish();
        return;
    }
    Trace("controller found: %s", pad.Serialize().c_str());
    AssignPadMapping(s, pad);
    g_pad_mapped = true;
    finish();
}


// EDEN-FOLDERS-BEGIN
// The folders normal Eden takes updates and DLC from, read (never written) out of a copy of its qt-config.ini: its
// "external content" folders and, unless that option is off, its game folders. Only Eden's desktop UI reads these keys.
std::vector<std::string> ReadContentDirs(const std::filesystem::path& ini) {
    std::vector<std::string> external, games;
    bool from_game_dirs = true;
    std::ifstream in(ini, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        std::string value = line.substr(eq + 1);
        std::erase(value, '"');
        if (key == "ext_content_from_game_dirs") from_game_dirs = value != "false";
        if (value.empty() || !key.ends_with("\\path")) continue;
        if (key.find("external_content_dirs\\") != std::string::npos) external.push_back(value);
        // SDMC, UserNAND and SysNAND are Eden's own entries in the game list, not folders.
        else if (key.find("gamedirs\\") != std::string::npos && value != "SDMC" && value != "UserNAND" &&
                 value != "SysNAND") games.push_back(value);
    }
    if (from_game_dirs) external.insert(external.end(), games.begin(), games.end());
    return external;
}

// Copies normal Eden's settings file to our own file. The original is only ever read.
bool CopyEdenSettings(const std::filesystem::path& from, const std::filesystem::path& to) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(from, ec)) return false;
    if (std::filesystem::equivalent(from, to, ec)) return false; // never hand Eden its own file to rewrite
    ec.clear();
    std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing, ec);
    return !ec;
}
// A game's own settings (config/custom/<title id>.ini, read only): the keys it takes over from the global settings,
// marked "<key>\use_global=false". An empty value means Eden's default.
std::map<std::string, std::string> ReadGameSettings(const std::filesystem::path& ini) {
    std::map<std::string, std::string> keys, own;
    std::ifstream in(ini, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string value = line.substr(eq + 1);
        std::erase(value, '"');
        keys[line.substr(0, eq)] = value;
    }
    const std::string marker = "\\use_global";
    for (const auto& [key, value] : keys) {
        if (!key.ends_with(marker) || value != "false") continue;
        const std::string name = key.substr(0, key.size() - marker.size());
        const auto is_default = keys.find(name + "\\default");
        const auto set = keys.find(name);
        const bool use_default = (is_default != keys.end() && is_default->second == "true") || set == keys.end();
        own[name] = use_default ? std::string{} : set->second;
    }
    return own;
}
// EDEN-FOLDERS-END

// Puts the game's own settings from normal Eden over the global ones. Call after the filesystem is set up and before
// system.Load. The docked mode and the renderer stay ours.
#ifdef LoadString // windows.h renames it to LoadStringA; this is Eden's own BasicSetting::LoadString
#undef LoadString
#endif
void ApplyGameSettings(State& s, const std::filesystem::path& custom_dir, const std::string& game_path) {
    const auto file = s.system.GetFilesystem()->OpenFile(game_path, FileSys::OpenMode::Read);
    if (!file) return;
    const auto loader = Loader::GetLoader(s.system, file);
    u64 title_id = 0;
    if (!loader || loader->ReadProgramId(title_id) != Loader::ResultStatus::Success) {
        Trace("game settings: could not read the title id");
        return;
    }
    char name[32];
    std::snprintf(name, sizeof name, "%016llX.ini", static_cast<unsigned long long>(title_id));
    const auto own = ReadGameSettings(custom_dir / name);
    if (own.empty()) {
        Trace("game settings: none in normal Eden for %s", name);
        return;
    }
    for (const auto& [category, settings] : Settings::values.linkage.by_category) {
        for (auto* setting : settings) {
            if (!setting->Switchable()) continue;
            const std::string label = setting->GetLabel();
            const auto found = own.find(label);
            if (found == own.end() || label == "use_docked_mode" || label == "backend") continue;
            setting->LoadString(found->second);
            Trace("game setting from %s: %s = %s", name, label.c_str(), setting->ToString().c_str());
        }
    }
}

// ---- the bar's buttons (GPU accuracy, console mode, filter, anti-aliasing, FX, volume) ----
// Choices are kept in bar.ini in our settings folder and put back on top of the imported Eden settings at each start.
struct BarValues {
    int accuracy, handheld, filter, aa, fx, volume, muted;
    std::string fx_preset;
};
BarValues g_bar_base{}; // what the imported settings said, for the refresh button
std::filesystem::path g_bar_file;
std::string g_game_path;

BarValues ReadBarValues() {
    BarValues v{};
    v.accuracy = static_cast<int>(Settings::values.gpu_accuracy.GetValue());
    v.handheld = g_want_handheld ? 1 : 0;
    v.filter = static_cast<int>(Settings::values.scaling_filter.GetValue());
    v.aa = static_cast<int>(Settings::values.anti_aliasing.GetValue());
    v.fx = Settings::values.post_shader_enabled.GetValue() ? 1 : 0;
    v.volume = Settings::values.volume.GetValue();
    v.muted = Settings::values.audio_muted.GetValue() ? 1 : 0;
#ifdef HAS_RESHADE
    v.fx_preset = VideoCore::GetActiveFxPreset();
#endif
    return v;
}

void WriteBarValues(const BarValues& v) {
    Settings::values.gpu_accuracy.SetValue(static_cast<Settings::GpuAccuracy>(v.accuracy));
    Settings::values.scaling_filter.SetValue(static_cast<Settings::ScalingFilter>(v.filter));
    Settings::values.anti_aliasing.SetValue(static_cast<Settings::AntiAliasing>(v.aa));
#ifdef HAS_RESHADE
    if (!v.fx_preset.empty()) VideoCore::ApplyFxPreset(v.fx_preset);
#endif
    Settings::values.post_shader_enabled.SetValue(v.fx != 0);
    Settings::values.volume.SetValue(static_cast<u8>(v.volume));
    Settings::values.audio_muted.SetValue(v.muted != 0);
}

void SaveBar() {
    const BarValues v = ReadBarValues();
    std::ofstream out(g_bar_file, std::ios::trunc);
    out << v.accuracy << ' ' << v.handheld << ' ' << v.filter << ' ' << v.aa << ' ' << v.fx << ' ' << v.volume << ' '
        << v.muted << '\n' << v.fx_preset << '\n';
}

// Fills v from bar.ini; false when there is none or it is damaged (then v is unchanged).
bool LoadBar(BarValues& v) {
    std::ifstream in(g_bar_file);
    BarValues r{};
    if (!(in >> r.accuracy >> r.handheld >> r.filter >> r.aa >> r.fx >> r.volume >> r.muted)) return false;
    if (r.accuracy < 0 || r.accuracy > 1 || r.filter < 0 || r.filter > 14 || r.aa < 0 || r.aa > 2 || r.volume < 0 ||
        r.volume > 200) return false;
    std::string rest;
    std::getline(in, rest);
    std::getline(in, r.fx_preset);
    v = r;
    return true;
}

// DOCKED <-> HANDHELD while the game runs: controllers are arranged again and the game is told.
void SetHandheld(State& s, bool handheld) {
    if (handheld == g_want_handheld.load()) return;
    g_want_handheld = handheld;
    g_hotplug_ready = false;
    g_pad_mapped = false;
    ApplyControllerMapping(s, g_game_path);
    s.system.ApplySettings();
    Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);
    s.system.HIDCore().ReloadInputDevices();
    s.system.GetAppletManager().OperationModeChanged();
    g_hotplug_ready = true;
}

void SetErr(char* err, int err_len, const std::string& text) {
    Trace("ERROR returned to host: %s", text.c_str());
    if (err == nullptr || err_len <= 0) return;
    std::snprintf(err, static_cast<size_t>(err_len), "%s", text.c_str());
}

int StartImpl(const char* game_path, void* hwnd, int width, int height, char* err, int err_len) {
    if (g_state) {
        SetErr(err, err_len, "Eden is already running");
        return 1;
    }
    if (game_path == nullptr || game_path[0] == '\0' || hwnd == nullptr) {
        SetErr(err, err_len, "No game or no window given to Eden");
        return 2;
    }
    g_exit_requested = false;
    g_pad_mapped = false;
    g_hotplug_ready = false;
    g_state = std::make_unique<State>();
    State& s = *g_state;

    InstallCrashCatchers();
    Trace("eden_embed start: game=%s hwnd=%p size=%dx%d", game_path, hwnd, width, height);

    // Eden's own log goes next to this DLL (folder eden_logs), so it is easy to find.
    // Eden only takes a log folder that already exists.
    {
        std::error_code log_ec;
        std::filesystem::create_directories(ModuleDir() / "eden_logs", log_ec);
    }
    Common::FS::SetEdenPath(Common::FS::EdenPath::LogDir, ModuleDir() / "eden_logs");
    Common::Log::Initialize();
    Common::Log::Start();
    Trace("log started; Eden log folder = %s", (ModuleDir() / "eden_logs").string().c_str());

    // Desktop Eden sets this up at start; eden-cli does not, and both eden-cli and we crash in Pokemon Sword with
    // "Network isn't initialized" earlier in the log. Undone in eden_stop.
    Trace("network init: %s", Network::Init() ? "ok" : "failed");

    Core::LaunchParams lp{};
    lp.filepath = game_path;
    Trace("reading config");
    // Settings: normal Eden's qt-config.ini is COPIED into our own folder on every start and only the copy is opened
    // (Eden rewrites whatever file it loads). Without a normal Eden config, our own sdl2-config.ini is used.
    // Keys, firmware, NAND, saves and the shader cache are the normal Eden ones.
    {
        // Taken once, before the first redirect below.
        static const std::filesystem::path normal_config = Common::FS::GetEdenPath(Common::FS::EdenPath::ConfigDir);
        std::filesystem::path sd = g_settings_dir.empty() ? (ModuleDir() / "eden_settings") : g_settings_dir;
        std::error_code ec;
        std::filesystem::create_directories(sd, ec);
        Common::FS::SetEdenPath(Common::FS::EdenPath::ConfigDir, sd);
        Trace("settings folder = %s", sd.string().c_str());
        g_bar_file = sd / "bar.ini";
        const std::filesystem::path source = normal_config / "qt-config.ini";
        const std::filesystem::path copy = sd / "eden_copy.ini";
        Settings::values.external_content_dirs.clear();
        Settings::values.disabled_addons.clear();
        g_custom_dir.clear();
        if (CopyEdenSettings(source, copy)) {
            Trace("copied normal Eden settings: %s", source.string().c_str());
            Settings::values.external_content_dirs = ReadContentDirs(copy);
            g_custom_dir = normal_config / "custom";
            g_config = std::make_unique<SdlConfig>(Common::FS::PathToUTF8String(copy));
        } else {
            Trace("normal Eden settings not copied (looked for %s): using our own", source.string().c_str());
            g_config = std::make_unique<SdlConfig>(lp.config_path);
        }
        // Only player 1 is ours to play; a second player set up in normal Eden would have no working input here.
        for (std::size_t p = 1; p < 8; ++p) Settings::values.players.GetValue()[p].connected = false;
        Trace("mod folder = %s", Common::FS::GetEdenPathString(Common::FS::EdenPath::LoadDir).c_str());
        Trace("NAND folder (installed updates) = %s", Common::FS::GetEdenPathString(Common::FS::EdenPath::NANDDir).c_str());
        for (const auto& dir : Settings::values.external_content_dirs) Trace("update/DLC folder = %s", dir.c_str());
    }
    Core::ApplyLaunchParams(lp);

    Trace("system.Initialize");
    s.system.Initialize();
    s.system.ApplySettings();

    // The embedded window only supports Vulkan (the tested renderer).
    Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);

    Trace("input.Initialize");
    s.input_subsystem.Initialize();
    // Eden SDL controller driver has NO thread of its own: its button events only arrive while somebody keeps
    // calling PumpEvents() (eden-cli does it in its main loop, the Qt app on a timer). Without this the pad was
    // found at start but never delivered a single press. Also remembers which Handheld buttons were seen pressed.
    s.input_pump = std::jthread([&s](std::stop_token st) {
        auto* hh = s.system.HIDCore().GetEmulatedController(Core::HID::NpadIdType::Handheld);
        int hotplug_tick = 0;
        while (!st.stop_requested()) {
            s.input_subsystem.PumpEvents();
            if (hh != nullptr) g_seen_buttons |= static_cast<unsigned long long>(hh->GetNpadButtons().raw);
            // A pad that appears after the game started (plugged in / woken up late): map it and reload the controllers.
            if (g_hotplug_ready && !g_pad_mapped && ++hotplug_tick >= 125) { // about every 0.5 s
                hotplug_tick = 0;
                Common::ParamPackage pad;
                if (FindPad(s, pad)) {
                    Trace("controller found later: %s", pad.Serialize().c_str());
                    AssignPadMapping(s, pad);
                    ArrangeForType(static_cast<Settings::ControllerType>(g_pad_type.load()));
                    s.system.HIDCore().ReloadInputDevices();
                    g_pad_mapped = true;
                    Trace("controllers reloaded with the new pad");
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
    });
    Trace("input event pump started");
    g_game_path = game_path;
    {
        BarValues saved{};
        g_want_handheld = LoadBar(saved) && saved.handheld != 0;
    }
    ApplyControllerMapping(s, game_path);
    Trace("create embed window");
    s.window = std::make_unique<EmbedWindow>(hwnd, width, height);

#ifdef _WIN32
    Common::Windows::SetCurrentTimerResolutionToMaximum();
    s.system.CoreTiming().SetTimerResolutionNs(Common::Windows::GetCurrentTimerResolution());
#endif

    Trace("set up filesystem");
    s.system.SetContentProvider(std::make_unique<FileSys::ContentProviderUnion>());
    s.system.SetFilesystem(std::make_shared<FileSys::RealVfsFilesystem>());
    // Desktop Eden registers the games in its list here, so a running game finds its own base data (title, version,
    // languages...). eden-cli does not: Pokemon Sword then crashes right after loading its DLC (null pointer).
    s.system.RegisterContentProvider(FileSys::ContentProviderUnionSlot::FrontendManual, &s.running_game);
    s.system.GetFileSystemController().CreateFactories(*s.system.GetFilesystem());
    s.system.GetUserChannel().clear();

    {
        const auto file = s.system.GetFilesystem()->OpenFile(lp.filepath, FileSys::OpenMode::Read);
        const bool added = file && s.running_game.AddEntriesFromContainer(file);
        Trace("game registered as content: %s", added ? "yes" : "no");
    }

    if (!g_custom_dir.empty()) {
        ApplyGameSettings(s, g_custom_dir, lp.filepath);
        s.system.ApplySettings();
        Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);
    }

    {
        // The bar's saved choices go on top of the imported (and per-game) settings.
        g_bar_base = ReadBarValues();
        g_bar_base.handheld = 0;
        BarValues saved{};
        if (LoadBar(saved)) {
            WriteBarValues(saved);
            s.system.ApplySettings();
            Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);
            Trace("bar settings restored from %s", g_bar_file.string().c_str());
        }
    }

    Service::AM::FrontendAppletParameters load_parameters{
        .applet_id = Service::AM::AppletId::Application,
    };
    Settings::LogSettings(); // every setting in effect goes into Eden's log, as desktop Eden does
    Trace("system.Load (starts the renderer and the game)");
    const Core::SystemResultStatus result = s.system.Load(*s.window, lp.filepath, load_parameters);
    switch (result) {
    case Core::SystemResultStatus::Success:
        break;
    case Core::SystemResultStatus::ErrorGetLoader:
        SetErr(err, err_len, "Eden could not recognise this game file");
        return 10;
    case Core::SystemResultStatus::ErrorLoader:
        SetErr(err, err_len, "Eden could not load the game (check keys and firmware)");
        return 11;
    case Core::SystemResultStatus::ErrorNotInitialized:
        SetErr(err, err_len, "Eden CPU core is not initialised");
        return 12;
    case Core::SystemResultStatus::ErrorVideoCore:
        SetErr(err, err_len, "Eden could not start the Vulkan renderer");
        return 13;
    default: {
        const u16 loader_id = u16(Core::SystemResultStatus::ErrorLoader);
        const u16 error_id = u16(result) - loader_id;
        char buf[200];
        std::snprintf(buf, sizeof buf, "Eden error %04X-%04X: %s", loader_id, error_id,
                      std::string(Loader::GetResultStatusString(Loader::ResultStatus(error_id))).c_str());
        SetErr(err, err_len, buf);
        return 14;
    }
    }

    Trace("Load result = %d; GPU start", static_cast<int>(result));
    s.system.GPU().Start();
    s.system.GetCpuManager().OnGpuReady();

    if (Settings::values.use_disk_shader_cache.GetValue()) {
        s.system.Renderer().ReadRasterizer()->LoadDiskResources(
            s.system.GetApplicationProcessProgramID(), std::stop_token{},
            [](VideoCore::LoadCallbackStage, size_t, size_t) {});
    }

    s.system.RegisterExitCallback([] { Trace("game requested exit"); g_exit_requested = true; });

    // QLaunch-launched applications reload the shader cache, as eden-cli does.
    static std::mutex shader_cache_reload_mutex;
    s.system.RegisterApplicationChangedCallback([&s](u64 changed_program_id) {
        if (!Settings::values.use_disk_shader_cache.GetValue()) return;
        std::scoped_lock lk{shader_cache_reload_mutex};
        s.system.Pause();
        s.system.GPU().WaitForIdle();
        s.system.GPU().ObtainContext();
        s.system.Renderer().ReadRasterizer()->LoadDiskResources(
            changed_program_id, std::stop_token{}, [](VideoCore::LoadCallbackStage, size_t, size_t) {});
        s.system.GPU().ReleaseContext();
        s.system.Run();
    });

    Trace("system.Run");
    void(s.system.Run());
    g_hotplug_ready = true;
    Trace("started OK");
    return 0;
}

} // namespace

extern "C" {

EDEN_API int eden_start(const char* game_path_utf8, void* hwnd, int width, int height, char* err, int err_len) {
    int rc;
    try {
        rc = StartImpl(game_path_utf8, hwnd, width, height, err, err_len);
    } catch (const std::exception& e) {
        SetErr(err, err_len, std::string("Eden threw an exception: ") + e.what());
        rc = 90;
    } catch (...) {
        SetErr(err, err_len, "Eden threw an unknown exception");
        rc = 91;
    }
    if (rc != 0) {
        eden_stop();
    }
    return rc;
}

EDEN_API void eden_key(int sdl_scancode, int down) {
    if (!g_state || sdl_scancode < 0) return;
    auto* kb = g_state->input_subsystem.GetKeyboard();
    if (kb == nullptr) return;
    const int n = g_key_calls.fetch_add(1);
    if (down) kb->PressKey(static_cast<std::size_t>(sdl_scancode));
    else kb->ReleaseKey(static_cast<std::size_t>(sdl_scancode));
    // Read back right away what Eden registered (the keyboard callback is synchronous).
    auto& hid = g_state->system.HIDCore();
    auto* p1 = hid.GetEmulatedController(Core::HID::NpadIdType::Player1);
    auto* hh = hid.GetEmulatedController(Core::HID::NpadIdType::Handheld);
    const unsigned long long b1 = p1 ? static_cast<unsigned long long>(p1->GetNpadButtons().raw) : 0ULL;
    const unsigned long long bh = hh ? static_cast<unsigned long long>(hh->GetNpadButtons().raw) : 0ULL;
    g_seen_buttons |= (b1 | bh);
    if (n < 60) Trace("key %d %s -> p1 buttons=0x%llX handheld buttons=0x%llX", sdl_scancode, down ? "down" : "up", b1, bh);
}

// Writes what Eden currently sees for player 1 into eden_embed.log (for finding input problems).
EDEN_API void eden_debug_input(void) {
    if (!g_state) return;
    auto* c = g_state->system.HIDCore().GetEmulatedController(Core::HID::NpadIdType::Player1);
    if (c == nullptr) { Trace("input debug: no player 1 controller object"); return; }
    auto* h = g_state->system.HIDCore().GetEmulatedController(Core::HID::NpadIdType::Handheld);
    Trace("input debug: p1 connected=%d style=%d buttons=0x%llX | handheld connected=%d style=%d buttons=0x%llX | keycalls=%d",
          c->IsConnected() ? 1 : 0, static_cast<int>(c->GetNpadStyleIndex()),
          static_cast<unsigned long long>(c->GetNpadButtons().raw),
          h && h->IsConnected() ? 1 : 0, h ? static_cast<int>(h->GetNpadStyleIndex()) : -1,
          h ? static_cast<unsigned long long>(h->GetNpadButtons().raw) : 0ULL, g_key_calls.load());
    Trace("  buttons seen pressed since last line: 0x%llX", g_seen_buttons.exchange(0));
}

EDEN_API void eden_set_settings_dir(const char* dir_utf8) {
    if (dir_utf8 == nullptr || dir_utf8[0] == 0) {
        g_settings_dir.clear();
    } else {
        g_settings_dir = std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(dir_utf8)));
    }
}

EDEN_API void eden_set_controller_type(int type) {
    g_controller_override = type;
}

EDEN_API void eden_resize(int width, int height) {
    if (g_state && g_state->window) g_state->window->Resize(width, height);
}

EDEN_API int eden_is_running(void) {
    return (g_state && g_state->system.IsPoweredOn() && !g_exit_requested) ? 1 : 0;
}

EDEN_API void eden_option_text(int id, char* out, int out_len) {
    if (out == nullptr || out_len <= 0) return;
    static const char* const FILTERS[] = {"NEAREST", "BILINEAR", "BICUBIC", "GAUSSIAN", "LANCZOS", "SCALEFORCE",
                                          "FSR", "AREA", "ZERO-TANGENT", "B-SPLINE", "MITCHELL", "SPLINE-1", "MMPX",
                                          "SGSR", "SGSR EDGE"};
    static const char* const AA[] = {"NO AA", "FXAA", "SMAA"};
    std::string text;
    if (g_state) {
        const BarValues v = ReadBarValues();
        switch (id) {
        case 1: text = "VULKAN"; break;
        case 2: text = v.accuracy == static_cast<int>(Settings::GpuAccuracy::High) ? "ACCURATE" : "FAST"; break;
        case 3: text = v.handheld ? "HANDHELD" : "DOCKED"; break;
        case 4: text = v.filter >= 0 && v.filter < 15 ? FILTERS[v.filter] : "FILTER"; break;
        case 5: text = v.aa >= 0 && v.aa < 3 ? AA[v.aa] : "AA"; break;
        case 6:
            text = !v.fx ? "NO FX" : v.fx_preset.empty() ? "FX" : v.fx_preset;
            for (char& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            break;
        case 7: text = v.muted ? "VOLUME: MUTE" : "VOLUME: " + std::to_string(v.volume) + "%"; break;
        }
    }
    std::snprintf(out, static_cast<size_t>(out_len), "%s", text.c_str());
}

EDEN_API void eden_option_click(int id, int step) {
    if (!g_state || !g_state->system.IsPoweredOn()) return;
    State& s = *g_state;
    const int dir = step < 0 ? -1 : 1;
    try {
        BarValues v = ReadBarValues();
        switch (id) {
        case 0: // refresh: back to what normal Eden says
            SetHandheld(s, false);
            WriteBarValues(g_bar_base);
            break;
        case 2:
            v.accuracy = v.accuracy == static_cast<int>(Settings::GpuAccuracy::High)
                             ? static_cast<int>(Settings::GpuAccuracy::Low)
                             : static_cast<int>(Settings::GpuAccuracy::High);
            WriteBarValues(v);
            break;
        case 3: SetHandheld(s, !g_want_handheld.load()); break;
        case 4: v.filter = (v.filter + dir + 15) % 15; WriteBarValues(v); break;
        case 5: v.aa = (v.aa + dir + 3) % 3; WriteBarValues(v); break;
        case 6: {
#ifdef HAS_RESHADE
            // off -> each built-in preset -> off
            const auto& list = VideoCore::GetFxPresetCatalog();
            const int count = static_cast<int>(list.size());
            int at = -1; // off
            if (v.fx) {
                for (int i = 0; i < count; ++i) {
                    if (list[static_cast<size_t>(i)].name == v.fx_preset) at = i;
                }
                if (at < 0) at = count - 1; // a custom chain: next is off
            }
            at = (at + 1 + dir + count + 1) % (count + 1) - 1;
            if (at >= 0) VideoCore::ApplyFxPreset(list[static_cast<size_t>(at)].name);
            Settings::values.post_shader_enabled.SetValue(at >= 0);
#endif
            break;
        }
        case 7: // 0 = mute on/off, otherwise 5% up or down
            if (step == 0) {
                v.muted = !v.muted;
            } else {
                v.volume = std::clamp(v.volume + 5 * dir, 0, 200);
                v.muted = 0;
            }
            WriteBarValues(v);
            break;
        default: return;
        }
        if (id == 0 || id == 2) {
            s.system.ApplySettings();
            Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);
        }
        if (id == 0) {
            std::error_code ec;
            std::filesystem::remove(g_bar_file, ec);
        } else {
            SaveBar();
        }
        Trace("bar button %d pressed", id);
    } catch (const std::exception& e) {
        Trace("bar button %d failed: %s", id, e.what());
    }
}

EDEN_API void eden_stop(void) {
    if (!g_state) return;
    Trace("eden_stop");
    try {
        State& s = *g_state;
        s.system.DetachDebugger();
        if (s.system.IsPoweredOn()) {
            s.system.Pause();
            s.system.ShutdownMainProcess();
        }
        if (s.input_pump.joinable()) {
            s.input_pump.request_stop();
            s.input_pump.join();
        }
        s.system.HIDCore().UnloadInputDevices();
        s.input_subsystem.Shutdown();
    } catch (...) {
    }
    g_state.reset();
    Network::Shutdown();
    g_config.reset(); // writes the settings into the embed settings folder
}

} // extern "C"

#define VMA_IMPLEMENTATION
#include "video_core/vulkan_common/vma.h"
