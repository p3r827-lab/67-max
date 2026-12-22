// Tiny test program: opens a window and runs a game through eden_embed.dll.  Usage: eden_embed_test.exe <game.nsp|xci>
// Only Win32 + eden_embed.h. Used to prove the DLL works before PokeJohn's host is touched.
#include <windows.h>
#include <shellapi.h>
#include <cstdio>
#include <cwchar>
#include "eden_embed.h"

// Windows virtual key -> SDL scancode (only what is needed for Eden's default bindings and common keys)
static int ToSdl(WPARAM vk, LPARAM l) {
    if (vk >= 'A' && vk <= 'Z') return 4 + int(vk - 'A');
    if (vk >= '1' && vk <= '9') return 30 + int(vk - '1');
    if (vk == '0') return 39;
    switch (vk) {
    case VK_RETURN: return 40; case VK_ESCAPE: return 41; case VK_BACK: return 42; case VK_TAB: return 43; case VK_SPACE: return 44;
    case VK_RIGHT: return 79; case VK_LEFT: return 80; case VK_DOWN: return 81; case VK_UP: return 82;
    case VK_SHIFT: return ((l >> 16) & 0xFF) == 0x36 ? 229 : 225;
    case VK_CONTROL: return (l & (1 << 24)) ? 228 : 224;
    case VK_MENU: return (l & (1 << 24)) ? 230 : 226;
    }
    return -1;
}

static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN: if (!(l & (1 << 30))) eden_key(ToSdl(w, l), 1); return 0;
    case WM_KEYUP: case WM_SYSKEYUP: eden_key(ToSdl(w, l), 0); return 0;
    case WM_SIZE: eden_resize(LOWORD(l), HIWORD(l)); return 0;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int) {
    // Game path: first argument, read as UTF-16 and converted to UTF-8 (Eden wants UTF-8; the ANSI command line mangles characters like the curly apostrophe or e-acute).
    char path[2048] = {};
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc >= 2) WideCharToMultiByte(CP_UTF8, 0, argv[1], -1, path, sizeof path - 1, nullptr, nullptr);
    // Optional second argument: --handheld, --pro, --dual, --left, --right (player 1 controller type). Default: automatic.
    if (argv && argc >= 3) {
        if (!wcscmp(argv[2], L"--pro")) eden_set_controller_type(1);
        else if (!wcscmp(argv[2], L"--dual")) eden_set_controller_type(2);
        else if (!wcscmp(argv[2], L"--handheld")) eden_set_controller_type(3);
        else if (!wcscmp(argv[2], L"--left")) eden_set_controller_type(4);
        else if (!wcscmp(argv[2], L"--right")) eden_set_controller_type(5);
    }
    if (!path[0]) { MessageBoxA(nullptr, "Usage: eden_embed_test.exe <game file>", "eden_embed_test", MB_OK); return 1; }

    WNDCLASSW wc{}; wc.lpfnWndProc = Proc; wc.hInstance = inst; wc.lpszClassName = L"EdenEmbedTest";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW); RegisterClassW(&wc);
    HWND hwnd = CreateWindowW(L"EdenEmbedTest", L"eden_embed test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 1280, 720, nullptr, nullptr, inst, nullptr);
    RECT r; GetClientRect(hwnd, &r);

    char err[512] = {};
    if (eden_start(path, hwnd, r.right - r.left, r.bottom - r.top, err, sizeof err) != 0) {
        MessageBoxA(hwnd, err, "Eden could not start", MB_OK | MB_ICONERROR);
        return 2;
    }
    MSG msg;
    while (true) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { eden_stop(); return 0; }
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        static ULONGLONG last = 0; if (GetTickCount64() - last > 2000) { last = GetTickCount64(); eden_debug_input(); }
        if (!eden_is_running()) { eden_stop(); return 0; }
        Sleep(10);
    }
}
