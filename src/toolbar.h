#pragma once
namespace live {
static HWND bar = nullptr, canvas = nullptr;
static int tool = Pointer, group = 0, redo = 0;
static Drawing drawing{};
static bool drag = false;
static POINT origin{}, prev{};
static COLORREF color = RGB(247, 52, 80);
enum { Color = 20, Undo, Redo, Clear, Pause, Stop, Clock };
static const wchar_t *names[] = {L"Mouse", L"Pen", L"Arrow", L"Box", L"Circle", L"Blur", L"Cover"};
static void publish() {
    if (!session.data)
        return;
    auto &d = session.data->live;
    InterlockedIncrement(&d.serial);
    d.marks.count = drawing.count;
    memcpy(d.marks.lines, drawing.lines, drawing.count * sizeof(Mark));
    InterlockedIncrement(&d.serial);
    InvalidateRect(canvas, nullptr, TRUE);
}
static void mode(int value) {
    if (!bar)
        return;
    if (GetCapture() == canvas)
        ReleaseCapture();
    drag = false;
    tool = value;
    SetLayeredWindowAttributes(canvas, RGB(1, 1, 1), tool == Pointer ? 255 : 48,
                               LWA_ALPHA | LWA_COLORKEY);
    SetWindowLongPtrW(canvas, GWL_EXSTYLE,
                      WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST |
                          (tool == Pointer ? WS_EX_TRANSPARENT | WS_EX_NOACTIVATE : 0));
    if (!drawing.count && tool == Pointer)
        ShowWindow(canvas, SW_HIDE);
    else
        SetWindowPos(canvas, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOMOVE | SWP_FRAMECHANGED);
    SetWindowPos(bar, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE);
    for (int i = Pointer; i <= Cover; i++)
        SendDlgItemMessageW(bar, 100 + i, BM_SETCHECK, i == tool ? BST_CHECKED : BST_UNCHECKED, 0);
    InvalidateRect(canvas, nullptr, TRUE);
}
static void change(int cmd) {
    if (cmd >= 100 && cmd <= 106) {
        mode(cmd - 100);
        return;
    }
    if (cmd == Color) {
        color = color == RGB(247, 52, 80)   ? RGB(0, 169, 255)
                : color == RGB(0, 169, 255) ? RGB(255, 207, 35)
                                            : RGB(247, 52, 80);
        SetDlgItemTextW(bar, Color,
                        color == RGB(247, 52, 80)   ? L"Red"
                        : color == RGB(0, 169, 255) ? L"Blue"
                                                    : L"Gold");
    }
    if (cmd == Pause || cmd == Stop) {
        PostMessageW(win, WM_COMMAND, cmd == Pause ? ID_PAUSE : ID_STOP, 0);
        return;
    }
    if (cmd == Undo && drawing.count) {
        int g = drawing.lines[drawing.count - 1].group;
        while (drawing.count && drawing.lines[drawing.count - 1].group == g)
            drawing.count--;
    }
    if (cmd == Redo && drawing.count < redo) {
        int g = drawing.lines[drawing.count].group;
        while (drawing.count < redo && drawing.lines[drawing.count].group == g)
            drawing.count++;
    }
    if (cmd == Clear) {
        drawing.count = redo = 0;
    }
    publish();
    mode(tool);
}
static LRESULT CALLBACK overlay(HWND h, UINT m, WPARAM w, LPARAM l) {
    POINT p{(short)LOWORD(l), (short)HIWORD(l)};
    ClientToScreen(h, &p);
    switch (m) {
    case WM_RBUTTONDOWN:
        mode(Pointer);
        return 0;
    case WM_LBUTTONDOWN:
        if (tool != Pointer) {
            SetCapture(h);
            origin = prev = p;
            drag = true;
            group++;
        }
        return 0;
    case WM_CAPTURECHANGED:
        drag = false;
        return 0;
    case WM_MOUSEMOVE:
    case WM_LBUTTONUP:
        if (drag) {
            if (drawing.count >= 4096) {
                drag = false;
                ReleaseCapture();
                mode(Pointer);
                MessageBoxW(bar,
                            L"Drawing limit reached. Clear or undo some marks before adding another. No "
                            L"new cover was applied.",
                            L"NovaScreen tools", MB_ICONWARNING);
                return 0;
            }
            bool done = m == WM_LBUTTONUP;
            if ((tool == Pen || done) && drawing.count < 4096) {
                POINT a = tool == Pen ? prev : origin;
                if (p.x != a.x || p.y != a.y) {
                    drawing.lines[drawing.count++] = {a, p, tool, color, group};
                    redo = drawing.count;
                    publish();
                }
            }
            prev = p;
            InvalidateRect(h, nullptr, TRUE);
            if (done) {
                drag = false;
                ReleaseCapture();
                if (tool != Pen)
                    mode(Pointer);
            }
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(h, &ps);
        RECT r{};
        GetClientRect(h, &r);
        SetDCBrushColor(dc, tool == Pointer ? RGB(1, 1, 1) : RGB(2, 2, 2));
        FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
        POINT start{};
        ClientToScreen(h, &start);
        SetViewportOrgEx(dc, -start.x, -start.y, nullptr);
        for (int i = 0; i < drawing.count; i++)
            drawMark(dc, drawing.lines[i], true);
        if (drag && tool != Pen)
            drawMark(dc, {origin, prev, tool, color, group}, true);
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcW(h, m, w, l);
}
static LRESULT CALLBACK barProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_COMMAND) {
        change(LOWORD(w));
        return 0;
    }
    if (m == WM_LBUTTONDOWN) {
        SendMessageW(h, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        return 0;
    }
    if (m == WM_CLOSE) {
        mode(Pointer);
        ShowWindow(h, SW_HIDE);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static void stop() {
    if (canvas)
        DestroyWindow(canvas);
    if (bar)
        DestroyWindow(bar);
    bar = canvas = nullptr;
    drawing.count = redo = group = 0;
    drag = false;
    tool = Pointer;
}
static void start(RECT area) {
    stop();
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = overlay;
    wc.lpszClassName = L"NovaInk";
    wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    RegisterClassW(&wc);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"NovaTools";
    wc.lpfnWndProc = barProc;
    wc.hbrBackground = brand;
    RegisterClassW(&wc);
    DWORD ex = WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED;
    canvas =
        CreateWindowExW(ex, L"NovaInk", nullptr, WS_POPUP, area.left, area.top, area.right - area.left,
                        area.bottom - area.top, nullptr, nullptr, wc.hInstance, nullptr);
    bar = CreateWindowExW(ex | WS_EX_NOACTIVATE, L"NovaTools", L"NovaScreen Tools", WS_POPUP,
                          std::max(0, (GetSystemMetrics(SM_CXSCREEN) - 702) / 2), 8, 702, 78, nullptr,
                          nullptr, wc.hInstance, nullptr);
    if (!bar || !canvas) {
        stop();
        return;
    }
    SetLayeredWindowAttributes(bar, 0, 250, LWA_ALPHA);
    SetWindowDisplayAffinity(bar, 0x11);
    SetWindowDisplayAffinity(canvas, 0x11);
    auto buttonAt = [](int id, const wchar_t *text, int x, int y, int width, bool toggle = false) {
        HWND b = CreateWindowW(
            L"BUTTON", text, WS_CHILD | WS_VISIBLE | (toggle ? BS_CHECKBOX | BS_PUSHLIKE : BS_PUSHBUTTON),
            x, y, width, 30, bar, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
        SendMessageW(b, WM_SETFONT, (WPARAM)regular, TRUE);
    };
    for (int i = 0; i <= 6; i++)
        buttonAt(100 + i, names[i], 24 + i * 84, 6, 80, true);
    buttonAt(Color, L"Red", 612, 6, 80);
    color = RGB(247, 52, 80);
    buttonAt(Undo, L"Undo", 24, 42, 72);
    buttonAt(Redo, L"Redo", 100, 42, 72);
    buttonAt(Clear, L"Clear", 176, 42, 72);
    buttonAt(Clock, L"00:00   •   F7 tools", 253, 42, 171);
    buttonAt(Pause, L"Pause  F8", 429, 42, 129);
    buttonAt(Stop, L"Stop  F9", 563, 42, 129);
    mode(Pointer);
    ShowWindow(bar, SW_SHOWNOACTIVATE);
}
static void toggle() {
    if (!bar)
        return;
    if (IsWindowVisible(bar)) {
        mode(Pointer);
        ShowWindow(bar, SW_HIDE);
    } else
        ShowWindow(bar, SW_SHOWNOACTIVATE);
}
static void tick(int sec) {
    if (!bar)
        return;
    wchar_t buf[72];
    swprintf_s(buf, L"%02d:%02d   •   F7 tools", sec / 60, sec % 60);
    SetDlgItemTextW(bar, Clock, buf);
    SetDlgItemTextW(bar, Pause, pauseFlag ? L"Resume  F8" : L"Pause  F8");
}
} // namespace live
