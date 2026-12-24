#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h> // maps main() onto WinMain for the GUI-subsystem Windows build
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <ctime>
#include <algorithm>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <filesystem>

#include "mem/bus.h"
#include "mem/savestate.h"
#include "ui/config.h"
#include "ui/console.h"
#include "ui/fps_test.h"
#include "ui/paths.h"

#ifndef FEMU_VERSION
#define FEMU_VERSION "dev" // normally injected by CMake from project(VERSION)
#endif

namespace fs = std::filesystem;

static constexpr int NES_WIDTH = 256;
static constexpr int NES_HEIGHT = 240;

static constexpr const char* CONFIG_FILENAME = "femu_config.txt"; // lives in FindDataDir()

static constexpr double OVERLAY_HINT_SECONDS = 5.0;
static constexpr double STATUS_MESSAGE_SECONDS = 2.5; // transient "State saved" / error toast

enum class AppState { MENU, RUNNING };

struct DPadState {
    bool left_newer = false; // if both Left and Right are held, was Left pressed more recently?
    bool up_newer = false;
    bool prev_left = false, prev_right = false, prev_up = false, prev_down = false;

    void Update(bool left, bool right, bool up, bool down) {
        if (left && !prev_left)   left_newer = true;   // Left just pressed -> it's the newer one
        if (right && !prev_right) left_newer = false;  // Right just pressed -> it wins instead
        if (up && !prev_up)       up_newer = true;
        if (down && !prev_down)   up_newer = false;
        prev_left = left; prev_right = right; prev_up = up; prev_down = down;
    }
};

static uint8_t ReadController(const bool* keys, const KeyBindings& kb, DPadState& dpad) {
    bool left  = keys[kb.left];
    bool right = keys[kb.right];
    bool up    = keys[kb.up];
    bool down  = keys[kb.down];

    dpad.Update(left, right, up, down);

    // Resolve opposing pairs so at most one of each axis reaches the game
    if (left && right) {
        if (dpad.left_newer) right = false;
        else                 left = false;
    }
    if (up && down) {
        if (dpad.up_newer) down = false;
        else               up = false;
    }

    uint8_t c = 0;
    if (keys[kb.a])      c |= 0x80;
    if (keys[kb.b])      c |= 0x40;
    if (keys[kb.select]) c |= 0x20;
    if (keys[kb.start])  c |= 0x10;
    if (up)              c |= 0x08;
    if (down)            c |= 0x04;
    if (left)            c |= 0x02;
    if (right)           c |= 0x01;
    return c;
}

// Centered, aspect-ratio-correct destination rect for the NES framebuffer
// within an arbitrary (possibly resized, possibly fullscreen) window -
// letterboxes instead of stretching if the window isn't exactly 256:240.
static SDL_FRect ComputeDestRect(int window_w, int window_h) {
    float aspect = (float)NES_WIDTH / (float)NES_HEIGHT;
    float win_aspect = (float)window_w / (float)window_h;
    SDL_FRect r;
    if (win_aspect > aspect) {
        r.h = (float)window_h;
        r.w = r.h * aspect;
    } else {
        r.w = (float)window_w;
        r.h = r.w / aspect;
    }
    r.x = ((float)window_w - r.w) / 2.0f;
    r.y = ((float)window_h - r.h) / 2.0f;
    return r;
}

// Resize (if needed) and reposition `window` so it fits inside the primary
// display's usable area with its title bar on-screen.
//
// This matters most on Windows: when a window is taller than the usable
// desktop, SDL falls back to centering it on the *full* monitor bounds, which
// puts `y` at a negative value and pushes the whole title bar (close /
// minimize / maximize buttons) above the top of the screen where it can't be
// reached. femu sizes its window as a fixed multiple of 240px, so a 3x or 4x
// window easily overflows a laptop display once the taskbar and window frame
// are accounted for. Clamping the size and recentering keeps the caption
// visible on every platform.
static void FitWindowToDisplay(SDL_Window* window, int desired_w, int desired_h) {
    SDL_DisplayID display = SDL_GetDisplayForWindow(window);
    if (!display) display = SDL_GetPrimaryDisplay();

    SDL_Rect usable{};
    if (!display || !SDL_GetDisplayUsableBounds(display, &usable)) {
        SDL_SetWindowSize(window, desired_w, desired_h);
        return;
    }

    // Window-frame thickness (title bar + borders). Zero until the window has
    // been shown on some backends, so fall back to a generous estimate.
    int top = 0, left = 0, bottom = 0, right = 0;
    SDL_GetWindowBordersSize(window, &top, &left, &bottom, &right);
    if (top == 0 && bottom == 0) { top = 40; }
    const int frame_w = left + right;
    const int frame_h = top + bottom;

    int w = desired_w, h = desired_h;
    if (w + frame_w > usable.w) w = usable.w - frame_w;
    if (h + frame_h > usable.h) h = usable.h - frame_h;
    if (w < NES_WIDTH)  w = NES_WIDTH;   // never shrink below 1x
    if (h < NES_HEIGHT) h = NES_HEIGHT;
    SDL_SetWindowSize(window, w, h);

    // Center within the usable area, but never let the top of the frame go
    // above the usable region - a title bar you can see beats a perfectly
    // centered one you can't.
    int x = usable.x + (usable.w - w - frame_w) / 2 + left;
    int y = usable.y + (usable.h - h - frame_h) / 2 + top;
    if (x < usable.x + left) x = usable.x + left;
    if (y < usable.y + top)  y = usable.y + top;
    SDL_SetWindowPosition(window, x, y);
}

// The windowed (non-fullscreen) size to use: an explicit width/height picked
// from the resolution dropdown if set, otherwise the 1x-4x scale multiple.
static void WindowedSize(const AppConfig& config, int& w, int& h) {
    if (config.window_width > 0 && config.window_height > 0) {
        w = config.window_width;
        h = config.window_height;
    } else {
        w = NES_WIDTH  * config.window_scale;
        h = NES_HEIGHT * config.window_scale;
    }
}

struct Resolution { int w, h; };

// Common 4:3 resolutions, deliberately fixed at 4:3 regardless of the user's
// monitor shape - that's the NES's own corrected display aspect (what it
// actually looked like on a contemporary CRT), not a match to the desktop's
// native aspect ratio.
static const Resolution COMMON_RESOLUTIONS[] = {
    { 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1152, 864 },
    { 1280, 960 }, { 1400, 1050 }, { 1600, 1200 }, { 1920, 1440 }, { 2048, 1536 },
};

// The 4:3 resolutions above that fit within the display's desktop resolution,
// smallest first - so the list never offers something bigger than the screen.
static std::vector<Resolution> CommonResolutionsForDisplay(SDL_DisplayID display) {
    const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(display);
    const int screen_w = mode ? mode->w : 1920;
    const int screen_h = mode ? mode->h : 1080;

    std::vector<Resolution> out;
    for (const Resolution& r : COMMON_RESOLUTIONS) {
        if (r.w <= screen_w && r.h <= screen_h) out.push_back(r);
    }
    std::sort(out.begin(), out.end(), [](const Resolution& a, const Resolution& b) {
        return (long long)a.w * a.h < (long long)b.w * b.h;
    });
    return out;
}

// Reports an error to the user. On Windows femu is a GUI-subsystem app with no
// console, so stderr goes nowhere: show a native message box, and also log it
// (visible in a debugger's output window, or the terminal on Linux/macOS).
// Safe to call before SDL_Init and with a null parent window.
static void ShowError(const std::string& title, const std::string& message,
                      SDL_Window* parent = nullptr) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "%s: %s", title.c_str(), message.c_str());
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title.c_str(), message.c_str(), parent);
}

// Reflects the currently loaded ROM in the window's title bar, e.g.
// "femu - Super Mario Bros" while Super Mario Bros.nes is loaded, falling
// back to plain "femu" when no game is loaded.
static void UpdateWindowTitle(SDL_Window* window, const fs::path& rom_path) {
    if (rom_path.empty()) {
        SDL_SetWindowTitle(window, "femu");
    } else {
        std::string title = "femu - " + Utf8FromPath(rom_path.stem());
        SDL_SetWindowTitle(window, title.c_str());
    }
}

// One enumerated SDL playback device. `id` is only valid for this run;
// `name` is what we persist in the config so a chosen device can be
// re-selected on the next launch.
struct AudioDevice {
    SDL_AudioDeviceID id;
    std::string name;
};

static std::vector<AudioDevice> EnumerateAudioDevices() {
    std::vector<AudioDevice> out;
    int count = 0;
    SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
    if (!ids) return out;
    for (int i = 0; i < count; i++) {
        const char* n = SDL_GetAudioDeviceName(ids[i]);
        out.push_back({ ids[i], n ? n : "(unknown device)" });
    }
    SDL_free(ids);
    return out;
}

// Resolve a persisted device name back to a live ID. Empty name, or a name
// that no longer matches any connected device, falls back to the default.
static SDL_AudioDeviceID DeviceIdForName(const std::vector<AudioDevice>& devices,
                                        const std::string& name) {
    if (name.empty()) return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    for (auto& d : devices) {
        if (d.name == name) return d.id;
    }
    return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
}

// Open a mono F32 44.1kHz playback stream on the given device and start it.
// Returns nullptr on failure (caller decides whether that's fatal).
static SDL_AudioStream* OpenAudioStream(SDL_AudioDeviceID device) {
    SDL_AudioSpec spec{};
    spec.freq = 44100;
    spec.format = SDL_AUDIO_F32;
    spec.channels = 1;
    SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(device, &spec, nullptr, nullptr);
    if (stream) SDL_ResumeAudioStreamDevice(stream);
    return stream;
}

// Case-insensitive ".nes" check, so "Game.NES" is listed too.
static bool HasNesExtension(const fs::path& p) {
    std::string ext = Utf8FromPath(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return ext == ".nes";
}

// Fills rom_files with the .nes files in dir_utf8 (empty = no folder chosen),
// sorted by name - directory iteration order is unspecified.
static void RefreshRomList(std::vector<fs::path>& rom_files, const std::string& dir_utf8) {
    rom_files.clear();
    if (dir_utf8.empty()) return;

    std::error_code ec;
    for (auto& entry : fs::directory_iterator(PathFromUtf8(dir_utf8), ec)) {
        if (entry.is_regular_file(ec) && HasNesExtension(entry.path())) {
            rom_files.push_back(entry.path());
        }
    }
    std::sort(rom_files.begin(), rom_files.end());
}

// Hand-off point between SDL's file dialogs and the main loop.
//
// SDL may invoke dialog callbacks on a background thread (on Windows it
// always does), so the callbacks must not touch the emulator, config, or UI
// directly - doing so would race with the main loop. Instead they just record
// the chosen path here, and the main loop collects it at the start of the next
// frame and does the real work on the main thread.
//
// File-scope rather than a main() local so it is guaranteed to outlive any
// dialog still open when the app quits.
struct PendingDialogResults {
    std::mutex mutex;
    std::string rom_file;   // UTF-8 path; empty = nothing pending
    std::string rom_folder; // UTF-8 path; empty = nothing pending
};
static PendingDialogResults g_pending_dialog;

static void SDLCALL OnRomFileChosen(void* /*userdata*/, const char* const* filelist, int /*filter*/) {
    if (!filelist || !filelist[0]) return; // cancelled, or an error SDL already logged
    std::lock_guard<std::mutex> lock(g_pending_dialog.mutex);
    g_pending_dialog.rom_file = filelist[0];
}

static void SDLCALL OnRomFolderChosen(void* /*userdata*/, const char* const* filelist, int /*filter*/) {
    if (!filelist || !filelist[0]) return;
    std::lock_guard<std::mutex> lock(g_pending_dialog.mutex);
    g_pending_dialog.rom_folder = filelist[0];
}

int main(int argc, char* argv[]) {
    // `femu [rom]` launches straight into a ROM. `femu --fps-test [seconds]
    // <rom>` does the same, but times every frame while you play and, after
    // `seconds` (default 60) or when the window is closed, prints a report
    // vs a real NES and exits - 0 if it passed, 1 if not. See ui/fps_test.h.
    const char* rom_arg = nullptr;
    std::unique_ptr<FpsTest> fps_test;
    for (int i = 1; i < argc; i++) {
        if (std::string(argv[i]) == "--fps-test") {
            double seconds = 60.0;
            if (i + 1 < argc) {
                char* end = nullptr;
                double v = std::strtod(argv[i + 1], &end);
                if (*end == '\0' && v > 0.0) { seconds = v; i++; }
            }
            fps_test = std::make_unique<FpsTest>(seconds);
        } else {
            rom_arg = argv[i];
        }
    }
    // The FPS test reports to the terminal; make sure there is one to write
    // to (see ui/console.h - femu has no console of its own on Windows).
    if (fps_test) AttachToParentConsole();
    if (fps_test && !rom_arg) {
        std::fprintf(stderr, "Usage: %s --fps-test [seconds] <rom.nes>\n", argv[0]);
        return 1;
    }

    // Shown on every startup failure below; femu can't run without a window.
    static constexpr const char* STARTUP_ERROR_TITLE = "femu failed to start";

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
        ShowError(STARTUP_ERROR_TITLE, std::string("SDL_Init failed: ") + SDL_GetError());
        return 1;
    }

    // femu's own files (config + ImGui window layout) - see ui/paths.h for how
    // this folder is chosen.
    const fs::path data_dir = FindDataDir();
    const fs::path config_path = data_dir / CONFIG_FILENAME;
    AppConfig config = AppConfig::Load(config_path);

    int init_w = 0, init_h = 0;
    WindowedSize(config, init_w, init_h);

    // Not resizable by dragging - window size is chosen from the Display tab
    // (scale buttons or resolution dropdown) instead, which still resize the
    // window programmatically via FitWindowToDisplay/SDL_SetWindowSize.
    SDL_Window* window = SDL_CreateWindow("femu", init_w, init_h, 0);
    if (!window) {
        ShowError(STARTUP_ERROR_TITLE, std::string("SDL_CreateWindow failed: ") + SDL_GetError());
        SDL_Quit();
        return 1;
    }

    SDL_Renderer* renderer = SDL_CreateRenderer(window, nullptr);
    if (!renderer) {
        ShowError(STARTUP_ERROR_TITLE, std::string("SDL_CreateRenderer failed: ") + SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }
    SDL_SetRenderVSync(renderer, 0); // we pace frames ourselves below

    // Keep the window (and its title bar) fully on-screen - see FitWindowToDisplay.
    SDL_SyncWindow(window); // let the frame size settle so borders report correctly
    FitWindowToDisplay(window, init_w, init_h);

    SDL_Texture* texture = SDL_CreateTexture(
        renderer, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, NES_WIDTH, NES_HEIGHT);
    if (!texture) {
        ShowError(STARTUP_ERROR_TITLE, std::string("SDL_CreateTexture failed: ") + SDL_GetError());
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }

    std::vector<AudioDevice> audio_devices = EnumerateAudioDevices();
    SDL_AudioStream* audio_stream =
        OpenAudioStream(DeviceIdForName(audio_devices, config.audio_device));
    if (!audio_stream && !config.audio_device.empty()) {
        // The saved device is gone or refused - don't fail startup over it,
        // just fall back to the system default.
        SDL_Log("Audio device \"%s\" unavailable, using default: %s",
                config.audio_device.c_str(), SDL_GetError());
        config.audio_device.clear();
        audio_stream = OpenAudioStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK);
    }
    if (!audio_stream) {
        // No usable audio output at all (e.g. no sound device, or a remote
        // desktop session without audio). Run silently rather than refusing
        // to start: every SDL audio-stream call below treats a null stream as
        // a harmless no-op, and picking a device in the Audio tab retries.
        SDL_Log("No audio output available, running without sound: %s", SDL_GetError());
    }
    SDL_SetAudioStreamGain(audio_stream, config.master_volume);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    // Default is the bare relative name "imgui.ini", which - like
    // femu_config.txt - would otherwise land wherever the CWD happens to be;
    // keep it with femu's other files instead. Must stay alive for the whole
    // program: ImGui only stores this pointer and reads it again on shutdown.
    const std::string imgui_ini_path = Utf8FromPath(data_dir / "imgui.ini");
    ImGui::GetIO().IniFilename = imgui_ini_path.c_str();
    ImGui::StyleColorsDark();
    ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer3_Init(renderer);

    Bus bus;
    std::shared_ptr<Cartridge> cart;
    fs::path current_rom_path; // path of the loaded ROM, drives the window title
    AppState state = AppState::MENU;
    bool is_fullscreen = false;
    double overlay_hint_timer = 0.0; // counts down from OVERLAY_HINT_SECONDS after a fresh boot
    double save_ram_timer = 0.0;     // counts up; periodic save protects against crashes/force-quits

    std::string status_message;      // transient toast (savestate feedback)
    double status_message_timer = 0.0;
    auto set_status = [&](const std::string& msg) {
        status_message = msg;
        status_message_timer = STATUS_MESSAGE_SECONDS;
    };

    // Quick-save / quick-load the current game's default savestate slot
    // (<rom>.state, next to the ROM). Both require a game to be loaded - a
    // savestate is meaningless without a live machine to capture, or a
    // matching game to restore into - but "loaded" includes a game that's
    // merely paused behind the menu.
    auto quick_save_state = [&]() {
        if (!cart) return;
        std::string err = savestate::Save(bus, savestate::DefaultPath(current_rom_path));
        set_status(err.empty() ? "State saved" : ("Save failed: " + err));
    };
    auto quick_load_state = [&]() {
        if (!cart) return;
        std::string err = savestate::Load(bus, savestate::DefaultPath(current_rom_path));
        set_status(err.empty() ? "State loaded" : ("Load failed: " + err));
    };

    // Per-controller D-pad state, tracking press order across frames so
    // opposing directions can be resolved last-pressed-wins.
    DPadState dpad1, dpad2;

    // Smoothed peak level of the audio being sent to the device, 0..1, for
    // the volume meter in the Audio settings tab. Bumped up by each frame's
    // samples and decayed every frame so it falls back to zero on silence.
    float audio_level = 0.0f;

    // Switch the audio output to `device`, keeping the current volume. Leaves
    // the existing stream untouched if the new device can't be opened.
    auto reopen_audio = [&](SDL_AudioDeviceID device) {
        SDL_AudioStream* fresh = OpenAudioStream(device);
        if (!fresh) {
            SDL_Log("Failed to open audio device: %s", SDL_GetError());
            set_status("Couldn't open that audio device");
            return;
        }
        SDL_DestroyAudioStream(audio_stream);
        audio_stream = fresh;
        SDL_SetAudioStreamGain(audio_stream, config.master_volume);
    };

    // The one place a ROM gets loaded, whatever the source: command line,
    // Games list, file dialog, or drag-and-drop. On success the game starts
    // immediately; on failure the user is told why and the current game (if
    // any) keeps running untouched. Replacing `cart` destroys the previous
    // Cartridge, whose destructor flushes its battery save to disk.
    auto load_rom = [&](const fs::path& path) {
        auto new_cart = std::make_shared<Cartridge>(path);
        if (!new_cart->imageValid()) {
            const std::string message =
                Utf8FromPath(path.filename()) + "\n\n" + new_cart->loadError();
            if (fps_test) {
                // Unattended run: report on the terminal, never block on a dialog.
                std::fprintf(stderr, "Couldn't load ROM: %s\n", message.c_str());
            } else {
                ShowError("Couldn't load ROM", message, window);
            }
            return;
        }
        cart = new_cart;
        bus.insertCartridge(cart);
        bus.reset();
        state = AppState::RUNNING;
        current_rom_path = path;
        UpdateWindowTitle(window, current_rom_path);
        overlay_hint_timer = OVERLAY_HINT_SECONDS;
    };

    std::vector<fs::path> rom_files;
    RefreshRomList(rom_files, config.last_rom_dir);

    // Point the Games tab at a new folder (from the folder dialog or a
    // dropped directory) and remember it for next launch.
    auto set_rom_folder = [&](const std::string& dir_utf8) {
        config.last_rom_dir = dir_utf8;
        config.Save(config_path);
        RefreshRomList(rom_files, config.last_rom_dir);
    };

    // Launching with a path - `femu game.nes`, "Open with", or dropping a ROM
    // onto femu.exe in Explorer - goes straight into that game. SDL_main
    // provides argv as UTF-8 on every platform.
    if (rom_arg) {
        load_rom(PathFromUtf8(rom_arg));
    }

    SDL_Scancode* currently_rebinding = nullptr; // points at whichever field is being captured, or null
    const char* button_names[8] = { "A", "B", "Select", "Start", "Up", "Down", "Left", "Right" };

    constexpr double NES_FPS = 60.0988;
    constexpr double TARGET_FRAME_SECONDS = 1.0 / NES_FPS;
    const Uint64 perf_freq = SDL_GetPerformanceFrequency();
    Uint64 frame_start = SDL_GetPerformanceCounter();

    bool running = true;
    int exit_code = 0;
    SDL_Event event;

    if (fps_test) {
        if (state == AppState::RUNNING) {
            std::printf("FPS test: timing %s for %.0f s (plus 1 s warm-up)...\n",
                        Utf8FromPath(current_rom_path).c_str(), fps_test->Duration());
            std::fflush(stdout);
        } else {
            std::fprintf(stderr, "FPS test: the ROM didn't load, so there's nothing to measure.\n");
            running = false;
            exit_code = 1;
        }
    }

    while (running) {
        // Filled in when this iteration emulates a frame, for --fps-test.
        bool emulated_frame = false;
        double emu_seconds = 0.0;
        uint32_t frame_dots = 0;

        // Collect anything the file dialogs picked since last frame (see
        // PendingDialogResults). Swap under the lock, act after releasing it.
        std::string dialog_rom_file, dialog_rom_folder;
        {
            std::lock_guard<std::mutex> lock(g_pending_dialog.mutex);
            dialog_rom_file.swap(g_pending_dialog.rom_file);
            dialog_rom_folder.swap(g_pending_dialog.rom_folder);
        }
        if (!dialog_rom_folder.empty()) set_rom_folder(dialog_rom_folder);
        if (!dialog_rom_file.empty())   load_rom(PathFromUtf8(dialog_rom_file));

        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL3_ProcessEvent(&event);

            if (event.type == SDL_EVENT_QUIT) {
                running = false;
            } else if (event.type == SDL_EVENT_DROP_FILE && event.drop.data) {
                // Drag-and-drop onto the window: a ROM starts playing, a
                // folder becomes the Games tab's ROM folder.
                const fs::path dropped = PathFromUtf8(event.drop.data);
                std::error_code ec;
                if (fs::is_directory(dropped, ec)) {
                    set_rom_folder(event.drop.data);
                } else {
                    load_rom(dropped);
                }
            } else if (event.type == SDL_EVENT_KEY_DOWN) {
                if (currently_rebinding) {
                    *currently_rebinding = event.key.scancode;
                    currently_rebinding = nullptr;
                    config.Save(config_path);
                } else if (!event.key.repeat && event.key.scancode == config.hotkeys.fullscreen) {
                    is_fullscreen = !is_fullscreen;
                    SDL_SetWindowFullscreen(window, is_fullscreen);
                } else if (!event.key.repeat && config.hotkeys.save_state != SDL_SCANCODE_UNKNOWN
                           && event.key.scancode == config.hotkeys.save_state) {
                    quick_save_state();
                } else if (!event.key.repeat && config.hotkeys.load_state != SDL_SCANCODE_UNKNOWN
                           && event.key.scancode == config.hotkeys.load_state) {
                    quick_load_state();
                } else if (event.key.key == SDLK_ESCAPE) {
                    // Toggle, not "always go to menu": ESC opens the menu
                    // from gameplay, and - since that's the intuitive
                    // expectation - takes you right back to the game from
                    // the menu instead of needing a separate Resume button.
                    if (state == AppState::RUNNING) {
                        state = AppState::MENU;
                    } else if (cart) {
                        state = AppState::RUNNING;
                    }
                    // If no ROM is loaded yet, ESC in the menu does nothing -
                    // there's no game to return to, and quitting on ESC would
                    // be an easy accidental keystroke to regret.
                }
            }
        }

        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();

        // Decay the volume meter every frame; the running emulator bumps it
        // back up below. ~0.82/frame gives a springy-but-readable falloff.
        audio_level *= 0.82f;

        // Transient savestate toast, shown over both the game and the menu.
        if (status_message_timer > 0.0) {
            status_message_timer -= TARGET_FRAME_SECONDS;
            ImGui::SetNextWindowBgAlpha(0.45f);
            ImGui::SetNextWindowPos(ImVec2(8, 30));
            ImGui::Begin("##statustoast", nullptr,
                ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing);
            ImGui::TextUnformatted(status_message.c_str());
            ImGui::End();
        }

        if (state == AppState::MENU) {
            ImGui::SetNextWindowSize(ImVec2(560, 460), ImGuiCond_FirstUseEver);
            // "###femu" pins the ImGui window ID, so the saved position in
            // imgui.ini survives version bumps changing the visible title.
            ImGui::Begin("femu " FEMU_VERSION "###femu");

            if (ImGui::BeginTabBar("MainTabs")) {
                if (ImGui::BeginTabItem("Games")) {
                    // SDL's dialog default_location wants NULL for "no
                    // preference", not an empty string, so only pass the
                    // stored directory through once one's actually been chosen.
                    const char* start_dir = config.last_rom_dir.empty()
                        ? nullptr : config.last_rom_dir.c_str();

                    if (ImGui::Button("Browse for ROM...")) {
                        static const SDL_DialogFileFilter filters[] = { { "NES ROMs", "nes" } };
                        SDL_ShowOpenFileDialog(OnRomFileChosen, nullptr, window,
                                               filters, 1, start_dir, false);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Choose ROMs Folder...")) {
                        SDL_ShowOpenFolderDialog(OnRomFolderChosen, nullptr, window,
                                                 start_dir, false);
                    }

                    if (config.last_rom_dir.empty()) {
                        ImGui::TextDisabled(
                            "No ROM folder selected yet - use \"Choose ROMs Folder...\" above,\n"
                            "or drag a .nes file onto this window to play it.");
                    } else {
                        ImGui::Text("ROM folder: %s", config.last_rom_dir.c_str());
                        ImGui::SameLine();
                        if (ImGui::Button("Refresh")) {
                            RefreshRomList(rom_files, config.last_rom_dir);
                        }
                    }
                    ImGui::Separator();

                    if (!config.last_rom_dir.empty() && rom_files.empty()) {
                        ImGui::TextDisabled("No .nes files found in this folder.");
                    }
                    for (auto& path : rom_files) {
                        std::string label = Utf8FromPath(path.filename());
                        if (ImGui::Selectable(label.c_str())) {
                            load_rom(path);
                        }
                    }
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Display")) {
                    const bool using_scale =
                        !(config.window_width > 0 && config.window_height > 0);

                    ImGui::Text("Window size:");
                    static const int scales[] = { 1, 2, 3, 4 };
                    for (int s : scales) {
                        char label[8];
                        std::snprintf(label, sizeof(label), "%dx", s);
                        bool active = using_scale && config.window_scale == s;
                        if (active) ImGui::PushStyleColor(ImGuiCol_Button,
                            ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
                        if (ImGui::Button(label)) {
                            config.window_scale = s;
                            config.window_width = 0;
                            config.window_height = 0;
                            if (!is_fullscreen)
                                FitWindowToDisplay(window, NES_WIDTH * s, NES_HEIGHT * s);
                            config.Save(config_path);
                        }
                        if (active) ImGui::PopStyleColor();
                        ImGui::SameLine();
                    }
                    ImGui::NewLine();

                    ImGui::Spacing();
                    ImGui::Text("Resolution:");

                    SDL_DisplayID disp = SDL_GetDisplayForWindow(window);
                    if (!disp) disp = SDL_GetPrimaryDisplay();
                    std::vector<Resolution> resolutions = CommonResolutionsForDisplay(disp);

                    char preview[32];
                    if (using_scale)
                        std::snprintf(preview, sizeof(preview), "Match window size (%dx)",
                                      config.window_scale);
                    else
                        std::snprintf(preview, sizeof(preview), "%d x %d",
                                      config.window_width, config.window_height);

                    ImGui::SetNextItemWidth(220);
                    if (ImGui::BeginCombo("##resolution", preview)) {
                        for (const Resolution& r : resolutions) {
                            char item[32];
                            std::snprintf(item, sizeof(item), "%d x %d", r.w, r.h);
                            bool selected = !using_scale &&
                                config.window_width == r.w && config.window_height == r.h;
                            if (ImGui::Selectable(item, selected)) {
                                config.window_width = r.w;
                                config.window_height = r.h;
                                if (!is_fullscreen)
                                    FitWindowToDisplay(window, r.w, r.h);
                                config.Save(config_path);
                            }
                        }
                        ImGui::EndCombo();
                    }
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Audio")) {
                    float volume_pct = config.master_volume * 100.0f;
                    if (ImGui::SliderFloat("Volume", &volume_pct, 0.0f, 100.0f, "%.0f%%",
                                           ImGuiSliderFlags_AlwaysClamp)) {
                        config.master_volume = volume_pct / 100.0f;
                        SDL_SetAudioStreamGain(audio_stream, config.master_volume);
                    }
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        config.Save(config_path);
                    }

                    ImGui::Text("Output level");
                    ImGui::ProgressBar(audio_level, ImVec2(-FLT_MIN, 0), "");

                    ImGui::Text("\n");
                    ImGui::Separator();

                    // Re-enumerate while this tab is visible so devices that
                    // get plugged in / removed show up without a restart.
                    audio_devices = EnumerateAudioDevices();
                    const char* preview = config.audio_device.empty()
                        ? "System Default" : config.audio_device.c_str();
                    ImGui::Text("Output device");
                    ImGui::SameLine(120);
                    ImGui::SetNextItemWidth(320);
                    if (ImGui::BeginCombo("##audiodevice", preview)) {
                        if (ImGui::Selectable("System Default", config.audio_device.empty())) {
                            if (!config.audio_device.empty()) {
                                config.audio_device.clear();
                                reopen_audio(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK);
                                config.Save(config_path);
                            }
                        }
                        for (auto& d : audio_devices) {
                            bool selected = (config.audio_device == d.name);
                            if (ImGui::Selectable(d.name.c_str(), selected) && !selected) {
                                config.audio_device = d.name;
                                reopen_audio(d.id);
                                config.Save(config_path);
                            }
                        }
                        ImGui::EndCombo();
                    }
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Controls")) {
                    ImGui::TextDisabled("Middle-click to unbind");
                    ImGui::Spacing();
                    ImGui::Text("Controller 1");
                    for (int i = 0; i < 8; i++) {
                        SDL_Scancode* targets1[8] = {
                            &config.keys.a, &config.keys.b, &config.keys.select, &config.keys.start,
                            &config.keys.up, &config.keys.down, &config.keys.left, &config.keys.right
                        };
                        ImGui::PushID(targets1[i]); // field's own address = a free unique ID
                        ImGui::Text("%s", button_names[i]);
                        ImGui::SameLine(120);
                        std::string btn_label = (currently_rebinding == targets1[i]) ? "press a key..."
                            : (*targets1[i] == SDL_SCANCODE_UNKNOWN) ? "(unbound)"
                            : SDL_GetScancodeName(*targets1[i]);
                        if (ImGui::Button(btn_label.c_str(), ImVec2(160, 0))) {
                            currently_rebinding = targets1[i];
                        }
                        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
                            *targets1[i] = SDL_SCANCODE_UNKNOWN;
                            if (currently_rebinding == targets1[i]) currently_rebinding = nullptr;
                            config.Save(config_path);
                        }
                        ImGui::PopID();
                    }

                    ImGui::Separator();
                    ImGui::Checkbox("Enable Controller 2", &config.controller2_enabled);
                    if (config.controller2_enabled) {
                        ImGui::Text("Controller 2");
                        for (int i = 0; i < 8; i++) {
                            SDL_Scancode* targets2[8] = {
                                &config.keys2.a, &config.keys2.b, &config.keys2.select, &config.keys2.start,
                                &config.keys2.up, &config.keys2.down, &config.keys2.left, &config.keys2.right
                            };
                            ImGui::PushID(targets2[i]);
                            ImGui::Text("%s", button_names[i]);
                            ImGui::SameLine(120);
                            std::string btn_label = (currently_rebinding == targets2[i]) ? "press a key..."
                                : (*targets2[i] == SDL_SCANCODE_UNKNOWN) ? "(unbound)"
                                : SDL_GetScancodeName(*targets2[i]);
                            if (ImGui::Button(btn_label.c_str(), ImVec2(160, 0))) {
                                currently_rebinding = targets2[i];
                            }
                            if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
                                *targets2[i] = SDL_SCANCODE_UNKNOWN;
                                if (currently_rebinding == targets2[i]) currently_rebinding = nullptr;
                                config.Save(config_path);
                            }
                            ImGui::PopID();
                        }
                    }
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Hotkeys")) {
                    ImGui::TextDisabled("Middle-click to unbind");
                    ImGui::Spacing();

                    auto hotkey_row = [&](const char* label, SDL_Scancode* target) {
                        ImGui::PushID(target);
                        ImGui::Text("%s", label);
                        ImGui::SameLine(120);
                        std::string lbl = (currently_rebinding == target) ? "press a key..."
                            : (*target == SDL_SCANCODE_UNKNOWN) ? "(unbound)"
                            : SDL_GetScancodeName(*target);
                        if (ImGui::Button(lbl.c_str(), ImVec2(160, 0))) {
                            currently_rebinding = target;
                        }
                        if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
                            *target = SDL_SCANCODE_UNKNOWN;
                            if (currently_rebinding == target) currently_rebinding = nullptr;
                            config.Save(config_path);
                        }
                        ImGui::PopID();
                    };

                    hotkey_row("Fullscreen", &config.hotkeys.fullscreen);
                    hotkey_row("Save State", &config.hotkeys.save_state);
                    hotkey_row("Load State", &config.hotkeys.load_state);
                    ImGui::EndTabItem();
                }

                if (ImGui::BeginTabItem("Savestates")) {
                    if (!cart) {
                        ImGui::TextWrapped(
                            "Load a game to save or load its states");
                    } else {
                        ImGui::Text("Game: %s", Utf8FromPath(current_rom_path.stem()).c_str());
                        if (ImGui::Button("Save State")) quick_save_state();
                        ImGui::SameLine();
                        ImGui::TextDisabled("(%s saves, %s loads)",
                            SDL_GetScancodeName(config.hotkeys.save_state),
                            SDL_GetScancodeName(config.hotkeys.load_state));

                        ImGui::Separator();
                        ImGui::TextUnformatted("Savestates for this game's folder:");
                        ImGui::Spacing();

                        fs::path dir = current_rom_path.parent_path();
                        if (dir.empty()) dir = ".";
                        uint64_t current_hash = bus.RomHash();
                        std::error_code ec;
                        bool any = false;
                        for (auto& entry : fs::directory_iterator(dir, ec)) {
                            if (!entry.is_regular_file(ec) ||
                                entry.path().extension() != ".state") continue;
                            any = true;

                            const fs::path& path = entry.path();
                            savestate::Info info = savestate::Peek(path);
                            bool loadable = info.valid && info.rom_hash == current_hash;

                            ImGui::PushID(Utf8FromPath(path).c_str());
                            ImGui::BeginDisabled(!loadable);
                            if (ImGui::Button("Load")) {
                                std::string err = savestate::Load(bus, path);
                                set_status(err.empty() ? "State loaded"
                                                       : ("Load failed: " + err));
                                if (err.empty()) state = AppState::RUNNING;
                            }
                            ImGui::EndDisabled();
                            ImGui::SameLine();

                            std::string name = Utf8FromPath(path.filename());
                            if (!info.valid) {
                                ImGui::Text("%s  -  not a femu savestate", name.c_str());
                            } else if (!loadable) {
                                ImGui::Text("%s  -  different game", name.c_str());
                            } else {
                                char when[32] = "unknown time";
                                std::time_t t = (std::time_t)info.saved_unix;
                                if (std::tm* lt = std::localtime(&t))
                                    std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M", lt);
                                ImGui::Text("%s  -  %s", name.c_str(), when);
                            }
                            ImGui::PopID();
                        }
                        if (!any)
                            ImGui::TextDisabled("No .state files in %s", Utf8FromPath(dir).c_str());
                    }
                    ImGui::EndTabItem();
                }

                ImGui::EndTabBar();
            }

            ImGui::End();
        } else {
            const bool* keys = SDL_GetKeyboardState(nullptr);
            bus.controller[0] = ReadController(keys, config.keys, dpad1);
            bus.controller[1] = config.controller2_enabled
                ? ReadController(keys, config.keys2, dpad2) : 0x00;

            const Uint64 emu_start = SDL_GetPerformanceCounter();
            do {
                bus.clock();
                frame_dots++;
            } while (!bus.ppu.frame_complete);
            bus.ppu.frame_complete = false;
            emu_seconds = (double)(SDL_GetPerformanceCounter() - emu_start) / (double)perf_freq;
            emulated_frame = true;

            if (!bus.audio_samples.empty()) {
                // APU output is unipolar ~0..0.75; scale the peak up so a
                // normal-loudness game lights most of the meter, then let the
                // stream gain fold in the user's volume setting.
                float peak = 0.0f;
                for (float s : bus.audio_samples) peak = std::max(peak, std::fabs(s));
                float level = std::min(1.0f, peak * 1.8f * config.master_volume);
                audio_level = std::max(audio_level, level);

                SDL_PutAudioStreamData(audio_stream, bus.audio_samples.data(),
                                       (int)(bus.audio_samples.size() * sizeof(float)));
                bus.audio_samples.clear();
            }

            if (overlay_hint_timer > 0.0) {
                overlay_hint_timer -= TARGET_FRAME_SECONDS;
                ImGui::SetNextWindowBgAlpha(0.35f);
                ImGui::SetNextWindowPos(ImVec2(8, 8));
                ImGui::Begin("##overlay", nullptr,
                    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize);
                ImGui::Text("ESC: Menu");
                ImGui::End();
            }

            // Periodic save-RAM flush - the destructor already saves on clean
            // exit or ROM switch, but this covers crashes/force-quits too.
            // The cartridge destructor no-ops for non-battery games, so this
            // is cheap to call even when it has nothing to actually persist.
            save_ram_timer += TARGET_FRAME_SECONDS;
            if (save_ram_timer >= 5.0) {
                save_ram_timer = 0.0;
                if (cart) cart->SaveRAM();
            }
        }

        ImGui::Render();

        int win_w = 0, win_h = 0;
        SDL_GetWindowSize(window, &win_w, &win_h);

        SDL_RenderClear(renderer);
        if (state == AppState::RUNNING) {
            SDL_UpdateTexture(texture, nullptr, bus.ppu.framebuffer.data(), NES_WIDTH * 3);
            SDL_FRect dst = ComputeDestRect(win_w, win_h);
            SDL_RenderTexture(renderer, texture, nullptr, &dst);
        }
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);

        // Pace every iteration (menu included) so an idle menu doesn't peg a
        // CPU core at 100% redrawing as fast as possible.
        Uint64 now = SDL_GetPerformanceCounter();
        double elapsed = (double)(now - frame_start) / (double)perf_freq;
        const double work_seconds = elapsed;
        double remaining = TARGET_FRAME_SECONDS - elapsed;
        if (remaining > 0.0) {
            if (remaining > 0.002) {
                SDL_Delay((Uint32)((remaining - 0.001) * 1000.0));
            }
            do {
                now = SDL_GetPerformanceCounter();
                elapsed = (double)(now - frame_start) / (double)perf_freq;
            } while (elapsed < TARGET_FRAME_SECONDS);
        }
        const Uint64 next_frame_start = SDL_GetPerformanceCounter();
        if (fps_test && emulated_frame) {
            fps_test->AddFrame((double)(next_frame_start - frame_start) / (double)perf_freq,
                               work_seconds, emu_seconds, frame_dots);
            if (fps_test->Done()) running = false;
        }
        frame_start = next_frame_start;
    }

    if (fps_test && exit_code == 0)
        exit_code = fps_test->Report(Utf8FromPath(current_rom_path)) ? 0 : 1;

    config.Save(config_path);

    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();

    SDL_DestroyAudioStream(audio_stream);
    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return exit_code;
}
