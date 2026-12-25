// eden_embed: a small C interface around Eden's emulation core, for PokeJohn.
// Built from the Eden source (GPL-3.0-or-later) as eden_embed.dll; this header is the only thing the host needs.
#pragma once
#ifdef __cplusplus
extern "C" {
#endif

#ifdef EDEN_EMBED_BUILD
#define EDEN_API __declspec(dllexport)
#else
#define EDEN_API __declspec(dllimport)
#endif

// Starts a Switch game and draws it (Vulkan) into the window `hwnd` (a Win32 HWND, client area width x height).
// Returns 0 on success. On failure returns non-zero and writes a short reason into err (may be NULL).
// Call from the thread that will also call eden_stop.
EDEN_API int eden_start(const char* game_path_utf8, void* hwnd, int width, int height, char* err, int err_len);

// Tell Eden the window's client area changed size.
EDEN_API void eden_resize(int width, int height);

// The bar over the game. ids: 0 refresh (back to normal Eden's values), 1 graphics API (display only), 2 GPU accuracy,
// 3 docked / handheld, 4 scaling filter, 5 anti-aliasing, 6 FX, 7 volume. step: +1 next, -1 previous; volume 0 = mute.
EDEN_API void eden_option_click(int id, int step);
EDEN_API void eden_option_text(int id, char* out, int out_len);

// Host input: call eden_set_host_input(1) before eden_start, then send every control. button uses Eden's order
// (0 A, 1 B, 2 X, 3 Y, 4 L3, 5 R3, 6 L, 7 R, 8 ZL, 9 ZR, 10 +, 11 -, 12 left, 13 up, 14 right, 15 down).
// stick 0 left, 1 right; x and y from -1 to 1, up is positive.
EDEN_API void eden_set_host_input(int on);
EDEN_API void eden_pad_button(int button, int down);
EDEN_API void eden_pad_stick(int stick, float x, float y);
EDEN_API void eden_pause(int paused);

// Optional, call BEFORE eden_start: folder (UTF-8) for the embed own settings. Default: folder "eden_settings" next to
// eden_embed.dll. Each start copies normal Eden's qt-config.ini to eden_copy.ini there and loads the copy; the real Eden
// config is only read. Keys, firmware, NAND, saves, mods and the shader cache come from the normal Eden data folders.
EDEN_API void eden_set_settings_dir(const char* dir_utf8);

// Optional, call BEFORE eden_start: force player 1's controller type. 0 = automatic (default: Pro Controller, but a
// docked with a single right Joy-Con for Pokemon Let's Go Pikachu/Eevee, which refuse Pro and dual Joy-Cons), 1 = Pro,
// 2 = dual Joy-Con, 3 = Handheld, 4 = left Joy-Con, 5 = right Joy-Con.
EDEN_API void eden_set_controller_type(int type);

// Keyboard: pass SDL scancodes (USB HID usage numbers, e.g. A=4 .. Z=29, 1=30 .. 0=39, Enter=40, Esc=41, Space=44,
// Right=79, Left=80, Down=81, Up=82, LShift=225). SDL2 and SDL3 use the same numbers. down = 1 pressed, 0 released.
// Default bindings: A=A, B=S, X=Z, Y=X, L=Q, R=W, ZL=1, ZR=2, Plus=M, Minus=N, left stick=arrow keys, right stick=I J K L.
// If a gamepad is connected when the game starts, player 1 uses the gamepad and the keyboard is not mapped.
EDEN_API void eden_key(int sdl_scancode, int down);

// Diagnostic: writes player 1's connection state and pressed buttons into eden_embed.log.
EDEN_API void eden_debug_input(void);

// 1 while the game is running; 0 once it has quit, crashed back, or was never started.
EDEN_API int eden_is_running(void);

// Stops the game and frees everything. Safe to call when nothing runs.
EDEN_API void eden_stop(void);

#ifdef __cplusplus
}
#endif
