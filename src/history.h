#pragma once
namespace library {
struct Clip {
    fs::path file;
    std::wstring kind;
    uintmax_t bytes;
    FILETIME time;
};
static std::vector<Clip> files;
static HWND view = nullptr, list = nullptr;
static bool ends(const std::wstring &s, const std::wstring &suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}
static void scan(const fs::path &dir, bool drafts) {
    std::error_code ec;
    for (auto &e : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
        auto path = e.path();
        auto name = path.filename().wstring();
        if (_wcsicmp(path.extension().c_str(), L".mp4") || ends(name, L".partial.mp4") ||
            ends(name, L".edit.mp4"))
            continue;
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) ||
            info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        auto kind = drafts ? L"Draft" : L"Video";
        if (drafts && name.find(L".mp4.part-") != std::wstring::npos)
            kind = L"Recovery";
        files.push_back({path, kind, ((uintmax_t)info.nFileSizeHigh << 32) + info.nFileSizeLow,
                         info.ftLastWriteTime});
    }
}
static void load(const fs::path &dir) {
    files.clear();
    scan(dir, false);
    scan(dir / L"NovaScreen Drafts", true);
    std::sort(files.begin(), files.end(),
              [](auto &a, auto &b) { return CompareFileTime(&a.time, &b.time) > 0; });
}
static void open() {
    int i = ListView_GetNextItem(list, -1, LVNI_SELECTED);
    if (i < 0 || i >= (int)files.size())
        return;
    auto f = files[i];
    lastFile = f.file.wstring();
    review::draft = f.kind == L"Draft";
    review::suggested =
        review::draft ? (f.file.parent_path().parent_path() / f.file.filename()).wstring() : lastFile;
    DestroyWindow(view);
    EnableWindow(control(ID_OPEN), TRUE);
    review::show();
}
static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_CREATE) {
        view = h;
        list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                               WS_VISIBLE | WS_CHILD | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL |
                                   LVS_SHOWSELALWAYS,
                               0, 0, 0, 0, h, (HMENU)10, GetModuleHandleW(nullptr), nullptr);
        ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        SendMessageW(list, WM_SETFONT, (WPARAM)regular, TRUE);
        int i = 0;
        for (auto name : {L"Type", L"Modified", L"Size", L"Recording"}) {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT | LVCF_WIDTH;
            c.cx = i == 3 ? 415 : i == 1 ? 150 : 96;
            c.pszText = (LPWSTR)name;
            ListView_InsertColumn(list, i, &c);
            i++;
        }
        i = 0;
        for (auto &file : files) {
            LVITEMW row{};
            row.mask = LVIF_TEXT;
            row.iItem = i;
            row.pszText = file.kind.data();
            ListView_InsertItem(list, &row);
            FILETIME local{};
            SYSTEMTIME date{};
            FileTimeToLocalFileTime(&file.time, &local);
            FileTimeToSystemTime(&local, &date);
            wchar_t when[60], size[60];
            swprintf_s(when, L"%02d/%02d/%04d  %02d:%02d", date.wDay, date.wMonth, date.wYear, date.wHour,
                       date.wMinute);
            swprintf_s(size, L"%.1f MB", file.bytes / 1048576.);
            auto name = file.file.filename().wstring();
            ListView_SetItemText(list, i, 1, when);
            ListView_SetItemText(list, i, 2, size);
            ListView_SetItemText(list, i, 3, name.data());
            i++;
        }
        if (i)
            ListView_SetItemState(list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        for (int id : {11, 12, 13}) {
            HWND b = CreateWindowW(
                id == 11 ? L"STATIC" : L"BUTTON",
                id == 11   ? (i ? L"Open a Recovery part and choose Recover all to join completed parts."
                                : L"No MP4 files in this folder yet.")
                : id == 12 ? L"Preview"
                           : L"Close",
                WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, h, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr),
                nullptr);
            SendMessageW(b, WM_SETFONT, (WPARAM)(id == 11 ? smallFont : regular), TRUE);
        }
        return 0;
    }
    if (msg == WM_SIZE) {
        int width = LOWORD(l), height = HIWORD(l);
        MoveWindow(list, 12, 12, width - 24, height - 78, TRUE);
        MoveWindow(GetDlgItem(h, 11), 15, height - 49, width - 236, 42, TRUE);
        MoveWindow(GetDlgItem(h, 12), width - 210, height - 55, 94, 36, TRUE);
        MoveWindow(GetDlgItem(h, 13), width - 106, height - 55, 94, 36, TRUE);
        ListView_SetColumnWidth(list, 3, std::max(260, width - 400));
        return 0;
    }
    if (msg == WM_NOTIFY && (((NMHDR *)l)->code == NM_DBLCLK || ((NMHDR *)l)->code == NM_RETURN)) {
        open();
        return 0;
    }
    if (msg == WM_COMMAND) {
        if (LOWORD(w) == 12)
            open();
        else
            DestroyWindow(h);
        return 0;
    }
    if (msg == WM_GETMINMAXINFO) {
        ((MINMAXINFO *)l)->ptMinTrackSize = {580, 280};
        return 0;
    }
    if (msg == WM_DESTROY) {
        view = nullptr;
        files.clear();
        EnableWindow(win, TRUE);
        SetForegroundWindow(win);
        return 0;
    }
    return DefWindowProcW(h, msg, w, l);
}
static void show() {
    if (working || view || review::window)
        return;
    try {
        load(getText(control(ID_DEST)));
    } catch (...) {
        MessageBoxW(win, L"Choose a readable folder.", L"History", MB_OK);
        return;
    }
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = proc;
    wc.lpszClassName = L"NovaHistory";
    wc.hbrBackground = bg;
    RegisterClassW(&wc);
    HWND h =
        CreateWindowW(wc.lpszClassName, L"History   /   Selected folder and drafts", WS_OVERLAPPEDWINDOW,
                      CW_USEDEFAULT, CW_USEDEFAULT, std::min(880, GetSystemMetrics(SM_CXSCREEN)), 460,
                      win, nullptr, wc.hInstance, nullptr);
    if (h) {
        EnableWindow(win, FALSE);
        ShowWindow(h, SW_SHOW);
        SetFocus(list);
    }
}
} // namespace library
