#pragma once
namespace about {
constexpr wchar_t link[] = L"https://wa.me/916376612567";
static bool verified = false;
static INT_PTR CALLBACK dialog(HWND h, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
    case WM_INITDIALOG:
        if (uiTest) {
            verified = getText(GetDlgItem(h,102)) == L"WhatsApp   +916376612567" &&
                       getText(h) == L"About Us";
            PostMessageW(h, WM_COMMAND, IDOK, 0);
        }
        return TRUE;
    case WM_DRAWITEM: {
        if (w != 102) return FALSE;
        auto &it = *reinterpret_cast<DRAWITEMSTRUCT*>(l);
        auto dc = it.hDC;
        int saved = SaveDC(dc);
        RECT r = it.rcItem;
        FillRect(dc,&r,GetSysColorBrush(COLOR_BTNFACE));
        SelectObject(dc,GetStockObject(DC_BRUSH));
        SelectObject(dc,GetStockObject(NULL_PEN));
        COLORREF green = it.itemState & ODS_SELECTED ? RGB(3,80,58) : RGB(0,114,80);
        SetDCBrushColor(dc,green);
        RoundRect(dc,0,0,r.right,r.bottom,14,14);
        // Draw the chat bubble and handset using a 32-unit grid.
        int side = r.bottom*2/3;
        int icon = SaveDC(dc);
        SetMapMode(dc,MM_ANISOTROPIC);
        SetWindowExtEx(dc,32,32,nullptr);
        SetViewportExtEx(dc,side,side,nullptr);
        SetViewportOrgEx(dc,side/2,(r.bottom-side)/2,nullptr);
        SetDCBrushColor(dc,RGB(255,255,255));
        Ellipse(dc,2,1,31,30);
        POINT tail[]={{6,21},{2,31},{14,28}};
        Polygon(dc,tail,3);
        SetDCBrushColor(dc,green);
        Ellipse(dc,5,4,28,27);
        POINT inner[]={{8,21},{6,27},{14,25}};
        Polygon(dc,inner,3);
        SetDCBrushColor(dc,RGB(255,255,255));
        POINT handset[]={{10,9},{13,9},{15,13},{13,15},{15,18},{18,20},{20,17},
                         {24,19},{24,21},{22,23},{18,23},{13,20},{9,15},{9,11}};
        Polygon(dc,handset,14);
        RestoreDC(dc,icon);
        r.left=side*2;
        SetTextColor(dc,RGB(255,255,255));
        SetBkMode(dc,TRANSPARENT);
        SelectObject(dc,(HFONT)SendMessageW(h,WM_GETFONT,0,0));
        DrawTextW(dc,getText(it.hwndItem).c_str(),-1,&r,DT_VCENTER|DT_SINGLELINE|DT_LEFT);
        if(it.itemState&ODS_FOCUS){r=it.rcItem;InflateRect(&r,-4,-4);DrawFocusRect(dc,&r);}
        RestoreDC(dc,saved);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(w)==102 && HIWORD(w)==BN_CLICKED) {
            if(!uiTest && (INT_PTR)ShellExecuteW(h,L"open",link,nullptr,nullptr,SW_SHOWNORMAL)<=32)
                MessageBoxW(h,L"Open https://wa.me/916376612567 in your browser.",L"Contact Us",MB_OK);
            return TRUE;
        }
        if(LOWORD(w)==IDOK||LOWORD(w)==IDCANCEL){EndDialog(h,IDOK);return TRUE;}
        break;
    case WM_CLOSE: EndDialog(h,IDOK);return TRUE;
    }
    return FALSE;
}
}
