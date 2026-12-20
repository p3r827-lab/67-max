// Tiny test program: opens a window and runs a game through eden_embed.dll.  Usage: eden_embed_test.exe <game.nsp|xci>
// Only Win32 + eden_embed.h. Used to prove the DLL works before PokeJohn's host is touched.
#include <windows.h>
#include <shellapi.h>
#include <cstdio>
#include "eden_embed.h"

static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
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
        if (!eden_is_running()) { eden_stop(); return 0; }
        Sleep(10);
    }
}
