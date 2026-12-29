// Window for testing Window mode: an animation placed beyond the edge of every display, never activated.
// Usage: sample_window [--changes] <FrameDegen.exe> [arguments]. Appends --mode window --window <handle> and returns its exit code.
// --changes: the window changes size, disappears for a while and closes, and the hotkey messages are sent.
#include <windows.h>
#include <cstdio>
#include <functional>
#include <string>

namespace {
int width = 1280, height = 800;
// The object matches kObjectY and kObjectSize in src/main.cpp, which measures it.
constexpr int kObjectY = 390, kObjectSize = 300, kStep = 24;

void fill(HDC dc, int x, int y, int w, int h, COLORREF color) {
    const RECT r{x, y, x + w, y + h};
    SetDCBrushColor(dc, color);
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void draw(HDC dc, int x, int scene) {
    // Red stays low in both backgrounds, so the bright object can be found.
    const COLORREF tones[2][2] = {{RGB(13, 26, 77), RGB(26, 51, 102)}, {RGB(20, 200, 40), RGB(60, 150, 220)}};
    for (int ty = 0; ty < height; ty += 80)
        for (int tx = 0; tx < width; tx += 80) fill(dc, tx, ty, 80, 80, tones[scene & 1][(tx + ty) / 80 & 1]);
    fill(dc, x, kObjectY, kObjectSize, kObjectSize, RGB(255, 255, 255));
    const int stripes[][2] = {{15, 25}, {75, 15}, {130, 50}, {205, 20}, {260, 25}};
    for (const auto& s : stripes) fill(dc, x + s[0], kObjectY, s[1], kObjectSize, RGB(255, 128, 0));
}
}

int wmain(int argc, wchar_t** argv) {
    const bool changes = argc > 1 && !wcscmp(argv[1], L"--changes");
    if (argc < 2 + changes) return 64;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"FrameDegenSample";
    if (!RegisterClassW(&wc)) return 1;
    const int beyond = GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN) + 200;
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED, wc.lpszClassName, L"Frame Degen sample", WS_POPUP,
                                  beyond, 0, width, height, nullptr, nullptr, wc.hInstance, nullptr);
    if (!window || MonitorFromWindow(window, MONITOR_DEFAULTTONULL)) return 1; // must not be on any display
    ShowWindow(window, SW_SHOWNOACTIVATE);

    std::wstring command;
    for (int i = 1 + changes; i < argc; ++i) command += L"\"" + std::wstring(argv[i]) + L"\" ";
    wchar_t handle[64];
    swprintf_s(handle, L"--mode window --window 0x%llX", reinterpret_cast<unsigned long long>(window));
    command += handle;
    STARTUPINFOW startup{sizeof startup};
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child)) return 1;

    HDC target = GetDC(window), memory = CreateCompatibleDC(target);
    SelectObject(memory, CreateCompatibleBitmap(target, width, height));
    // The hotkey numbers are kToggleKey and kMeterKey in src/main.cpp.
    const auto hotkey = [&](int id) { PostThreadMessageW(child.dwThreadId, WM_HOTKEY, id, 0); };
    const std::function<void()> events[] = {
        [&] { width = 1000; height = 720; },
        [&] { ShowWindow(window, SW_HIDE); }, [&] { ShowWindow(window, SW_SHOWNOACTIVATE); },
        [&] { width = 1280; height = 800; },
        [&] { hotkey(1); }, [&] { hotkey(1); }, [&] { hotkey(3); }, [&] { hotkey(3); },
        [&] { DestroyWindow(window); }};
    size_t event = 0;
    const ULONGLONG start = GetTickCount64() + 8000; // FrameDegen needs some seconds to start
    int x = 100, scene = 0;
    for (int tick = 0; WaitForSingleObject(child.hProcess, 16) == WAIT_TIMEOUT; ++tick) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        if (changes && event < std::size(events) && GetTickCount64() > start + 2000 * event) events[event++]();
        if (!IsWindow(window)) continue;
        if (tick % 10 != 9) x += kStep; // every tenth picture is a repeat
        if (x + kObjectSize > width - 40) { x = 100; ++scene; }
        draw(memory, x, scene);
        // Ordinary drawing is clipped to the desktop, which this window is outside of.
        SIZE size{width, height};
        POINT from{};
        if (!UpdateLayeredWindow(window, nullptr, nullptr, &size, memory, &from, 0, nullptr, ULW_OPAQUE)) return 1;
    }
    DWORD code = 1;
    GetExitCodeProcess(child.hProcess, &code);
    return int(code);
}
