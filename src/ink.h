#pragma once
enum Tool { Pointer, Pen, Arrow, Box, Oval, Blur, Cover };
struct Mark {
    POINT a, b;
    int tool;
    COLORREF color;
    int group;
};
struct Drawing {
    int count;
    Mark lines[4096];
};
struct LiveData {
    volatile LONG serial;
    Drawing marks;
    bool shortcuts, system;
    int zoomPercent;
};
static void drawMark(HDC dc, Mark m, bool guide) {
    if (m.tool >= Blur && !guide)
        return;
    int x = m.a.x, y = m.a.y, u = m.b.x, v = m.b.y;
    HPEN pen = CreatePen(PS_SOLID, 3, m.tool >= Blur ? RGB(0, 225, 190) : m.color);
    auto old = SelectObject(dc, pen), brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    if (m.tool == Box || m.tool >= Blur)
        Rectangle(dc, std::min(x, u), std::min(y, v), std::max(x, u), std::max(y, v));
    else if (m.tool == Oval)
        Ellipse(dc, std::min(x, u), std::min(y, v), std::max(x, u), std::max(y, v));
    else {
        MoveToEx(dc, x, y, nullptr);
        LineTo(dc, u, v);
        if (m.tool == Arrow) {
            double a = atan2(double(v - y), double(u - x));
            for (double angle : {a - .52, a + .52}) {
                MoveToEx(dc, u, v, nullptr);
                LineTo(dc, u - (int)(16 * cos(angle)), v - (int)(16 * sin(angle)));
            }
        }
    }
    SelectObject(dc, brush);
    SelectObject(dc, old);
    DeleteObject(pen);
}
static void obscure(Surface &frame, Mark m) {
    int x0 = std::max<int>(0, std::min(m.a.x, m.b.x) - 4),
        x1 = std::min<int>(frame.w, std::max(m.a.x, m.b.x) + 4);
    int y0 = std::max<int>(0, std::min(m.a.y, m.b.y) - 4),
        y1 = std::min<int>(frame.h, std::max(m.a.y, m.b.y) + 4);
    if (x1 <= x0 || y1 <= y0)
        return;
    GdiFlush();
    auto pixels = (DWORD *)frame.bits;
    if (m.tool == Cover) {
        for (int y = y0; y < y1; y++)
            std::fill(pixels + y * frame.w + x0, pixels + y * frame.w + x1, 0xff152337);
        return;
    }
    // Two sliding box passes. Bound temporary storage to one row/column.
    std::vector<DWORD> line(std::max(x1 - x0, y1 - y0));
    auto pass = [&](DWORD *start, int stride, int size) {
        int sums[3] = {};
        int radius = std::clamp(size / 4, 4, 16);
        auto add = [&](int i, int sign) {
            DWORD p = start[std::clamp(i, 0, size - 1) * stride];
            for (int c = 0; c < 3; c++)
                sums[c] += sign * ((p >> (8 * c)) & 255);
        };
        for (int i = -radius; i <= radius; i++)
            add(i, 1);
        for (int i = 0; i < size; i++) {
            DWORD p = 0xff000000;
            for (int c = 0; c < 3; c++)
                p |= (sums[c] / (2 * radius + 1)) << (8 * c);
            line[i] = p;
            add(i - radius, -1);
            add(i + radius + 1, 1);
        }
        for (int i = 0; i < size; i++)
            start[i * stride] = line[i];
    };
    for (int y = y0; y < y1; y++)
        pass(pixels + y * frame.w + x0, 1, x1 - x0);
    for (int x = x0; x < x1; x++)
        pass(pixels + y0 * frame.w + x, frame.w, y1 - y0);
}
struct LiveRenderer {
    std::unique_ptr<Drawing> current = std::make_unique<Drawing>(), pending = std::make_unique<Drawing>();
    LONG serial = -1;
    ULONGLONG until = 0;
    std::wstring shortcut;
    void update(LiveData &data) {
        LONG n = readValue(data.serial);
        if (n == serial || (n & 1))
            return;
        pending->count = std::clamp(data.marks.count, 0, 4096);
        memcpy(pending->lines, data.marks.lines, pending->count * sizeof(Mark));
        MemoryBarrier();
        if (n == readValue(data.serial)) {
            current.swap(pending);
            serial = n;
        }
    }
    void keys() {
        if (!(GetAsyncKeyState(VK_CONTROL) & 0x8000))
            return;
        // Fixed editing chords only. No typed text, key history, hooks or log.
        for (wchar_t c : std::wstring(L"CVXZYSAPF")) {
            if (GetAsyncKeyState(c) & 0x8000) {
                shortcut = (GetAsyncKeyState(VK_SHIFT) & 0x8000) ? L"Ctrl + Shift + " : L"Ctrl + ";
                shortcut += c;
                until = GetTickCount64() + 950;
                break;
            }
        }
    }
    void paint(Surface &frame, int x, int y, int w, int h) {
        auto project = [&](POINT p) -> POINT {
            return {MulDiv(p.x - x, frame.w, w), MulDiv(p.y - y, frame.h, h)};
        };
        for (int i = 0; i < current->count; i++) {
            Mark m = current->lines[i];
            m.a = project(m.a);
            m.b = project(m.b);
            if (m.tool >= Blur)
                obscure(frame, m);
            else
                drawMark(frame.dc, m, false);
        }
        if (GetTickCount64() < until) {
            int old = SaveDC(frame.dc);
            RECT r{16, frame.h - 61, 208, frame.h - 15};
            SetDCBrushColor(frame.dc, RGB(20, 32, 56));
            FillRect(frame.dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
            SetTextColor(frame.dc, RGB(255, 255, 255));
            SetBkMode(frame.dc, TRANSPARENT);
            auto font = CreateFontW(-20, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                    ANTIALIASED_QUALITY, 0, L"Segoe UI");
            SelectObject(frame.dc, font);
            DrawTextW(frame.dc, shortcut.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            RestoreDC(frame.dc, old);
            DeleteObject(font);
        }
    }
};
