// vrglass_ui.cpp - dark, custom-drawn main window for the vrglass suite.
//
// Left sidebar : primary menu (Tracking / Settings / SteamVR)
// Top-right    : display-mode segmented switch (SteamVR / Desktop projection)
// Right        : the page for the selected menu item, or the desktop placeholder
// Bottom       : live status
//
// The panel edits ../driver/bin/win64/vrglass.ini, read by the driver at startup.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <dwmapi.h>
#include <windowsx.h>
#include <objbase.h>
#include <gdiplus.h>
#include <stdio.h>
#include <string>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "gdiplus.lib")

// ---------------------------------------------------------------- palette
static const COLORREF C_BG      = RGB(24, 24, 28);
static const COLORREF C_SIDE    = RGB(30, 30, 35);
static const COLORREF C_CARD    = RGB(37, 37, 43);
static const COLORREF C_TEXT    = RGB(235, 235, 238);
static const COLORREF C_DIM     = RGB(150, 150, 158);
static const COLORREF C_ACCENT  = RGB(77, 140, 255);
static const COLORREF C_ACC_HI  = RGB(99, 157, 255);
static const COLORREF C_BORDER  = RGB(52, 52, 60);
static const COLORREF C_HOVER   = RGB(46, 46, 54);
static const COLORREF C_BTN     = RGB(52, 52, 60);

enum {
    ID_NONE = 0,
    ID_MENU_TRACK = 1, ID_MENU_SETTINGS, ID_MENU_STEAMVR,
    ID_TOGGLE_STEAMVR = 10, ID_TOGGLE_DESKTOP,
    ID_TRACK_3 = 20, ID_TRACK_6,
    ID_HOVER, ID_APPLY, ID_START, ID_STOP, ID_RESTART
};

enum { PAGE_TRACK = 0, PAGE_SETTINGS = 1, PAGE_STEAMVR = 2 };

struct Hit { RECT r; int id; };
static std::vector<Hit> g_hits;
static int g_hot = 0, g_down = 0;
static int g_page = PAGE_TRACK;
static bool g_6dof = true, g_hover = false, g_desktop = false;
static float g_eye = 1.10f;
static std::wstring g_status;
static std::wstring g_toast;
static ULONGLONG g_toastUntil = 0;
static HWND g_hwnd = nullptr, g_edit = nullptr;
static HFONT g_fTitle = nullptr, g_fTitle2 = nullptr, g_fBody = nullptr, g_fSmall = nullptr;
static HBRUSH g_editBrush = nullptr;

// ---------------------------------------------------------------- config
static std::wstring ExeDir() {
    wchar_t p[MAX_PATH] = { 0 };
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s = p;
    size_t k = s.find_last_of(L"\\/");
    return k == std::wstring::npos ? L"." : s.substr(0, k);
}
static std::wstring DriverDir() { return ExeDir() + L"\\..\\driver\\bin\\win64"; }
static std::wstring IniPath()   { return DriverDir() + L"\\vrglass.ini"; }

static std::wstring SteamVrStartup() {
    wchar_t sp[MAX_PATH] = { 0 };
    DWORD sz = sizeof(sp);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath",
                     RRF_RT_REG_SZ, nullptr, sp, &sz) == ERROR_SUCCESS) {
        std::wstring p = sp;
        p += L"\\steamapps\\common\\SteamVR\\bin\\win64\\vrstartup.exe";
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
    }
    return L"D:\\GAME\\Steam\\steamapps\\common\\SteamVR\\bin\\win64\\vrstartup.exe";
}

static void LoadIni() {
    FILE *fp = _wfopen(IniPath().c_str(), L"r");
    if (!fp) return;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        float h = 0; char v[32];
        if (sscanf(line, "eye_height=%f", &h) == 1 && h >= 0.5f && h <= 2.5f) g_eye = h;
        if (sscanf(line, "haptic_hover=%31s", v) == 1)
            g_hover = (strcmp(v, "1") == 0 || strcmp(v, "true") == 0);
        if (sscanf(line, "pose_mode=%31s", v) == 1)
            g_6dof = !(strcmp(v, "3dof") == 0 || strcmp(v, "3") == 0);
    }
    fclose(fp);
}

static void SaveIni() {
    FILE *fp = _wfopen(IniPath().c_str(), L"w");
    if (!fp) return;
    fprintf(fp, "eye_height=%.2f\ncontroller_type=oculus_touch\nhid_test=0\nhaptic_hover=%d\npose_mode=%s\n",
            g_eye, g_hover ? 1 : 0, g_6dof ? "6dof" : "3dof");
    fclose(fp);
}

static bool SteamRunning() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe; pe.dwSize = sizeof(pe);
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, L"vrserver.exe") == 0) { found = true; break; }
    }
    CloseHandle(snap);
    return found;
}

static bool g_running = false, g_driver = false, g_slam_ok = false;

static void Refresh() {
    g_running = SteamRunning();
    g_driver = GetFileAttributesW((DriverDir() + L"\\driver_vrglass.dll").c_str()) != INVALID_FILE_ATTRIBUTES;
    // 6DoF SLAM resources: VR6DOF locates its handler XML / map via
    // HKCU\Software\HuaweiPCVRAssistant\RegisterPath. Also accept our own
    // driver\resources\steamVRDriver copy as a fallback.
    g_slam_ok = false;
    {
        wchar_t rp[1024] = { 0 };
        DWORD rsz = sizeof(rp), rty = 0;
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\HuaweiPCVRAssistant", L"RegisterPath",
                         RRF_RT_REG_SZ, &rty, rp, &rsz) == ERROR_SUCCESS) {
            std::wstring xml = std::wstring(rp) +
                L"\\steamVRDriver\\huaweiVR\\bin\\win64\\vrglass-handler-default.xml";
            g_slam_ok = GetFileAttributesW(xml.c_str()) != INVALID_FILE_ATTRIBUTES;
        }
        if (!g_slam_ok) {
            std::wstring xml = DriverDir() +
                L"\\..\\..\\resources\\steamVRDriver\\huaweiVR\\bin\\win64\\vrglass-handler-default.xml";
            g_slam_ok = GetFileAttributesW(xml.c_str()) != INVALID_FILE_ATTRIBUTES;
        }
    }
    wchar_t b[256];
    swprintf(b, 256, L"SteamVR: %s   驱动: %s   追踪: %s",
             g_running ? L"运行中" : L"未运行", g_driver ? L"已安装" : L"缺失",
             g_6dof ? L"6DoF" : L"3DoF");
    g_status = b;
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, TRUE);
}

static void ShowToast(const std::wstring &s) {
    g_toast = s;
    g_toastUntil = GetTickCount64() + 2500;
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
}

static void ApplySilent() {
    wchar_t b[64] = { 0 };
    if (g_edit) GetWindowTextW(g_edit, b, 64);
    float h = (float)_wtof(b);
    if (h >= 0.5f && h <= 2.5f) g_eye = h;
    SaveIni();
}

static void ApplyFromControls() {
    ApplySilent();
    Refresh();
    ShowToast(L"已写入 vrglass.ini，重启 SteamVR 后生效");
}

static void StartSteamVR() {
    std::wstring exe = SteamVrStartup();
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        ShowToast(L"找不到 SteamVR (vrstartup.exe)");
        return;
    }
    ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

static void StopSteamVR() {
    const wchar_t *names[] = { L"vrserver.exe", L"vrcompositor.exe", L"vrmonitor.exe", L"vrdashboard.exe" };
    for (const wchar_t *n : names) {
        for (int tries = 0; tries < 40; tries++) {
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            if (snap == INVALID_HANDLE_VALUE) break;
            PROCESSENTRY32W pe; pe.dwSize = sizeof(pe);
            bool hit = false;
            for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
                if (_wcsicmp(pe.szExeFile, n) == 0) {
                    HANDLE ph = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                    if (ph) { TerminateProcess(ph, 0); CloseHandle(ph); }
                    hit = true;
                }
            }
            CloseHandle(snap);
            if (!hit) break;
            Sleep(100);
        }
    }
    Refresh();
}

// ---------------------------------------------------------------- drawing
static void FillRound(HDC dc, RECT r, int rad, COLORREF c) {
    HBRUSH br = CreateSolidBrush(c);
    HPEN pen = CreatePen(PS_SOLID, 1, c);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pen);
}

static void Card(HDC dc, int x, int y, int w, int h) {
    RECT r = { x, y, x + w, y + h };
    FillRound(dc, r, 10, C_CARD);
    HPEN pen = CreatePen(PS_SOLID, 1, C_BORDER);
    HBRUSH br = (HBRUSH)GetStockObject(NULL_BRUSH);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, 10, 10);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(pen);
}

static void Text(HDC dc, const std::wstring &s, int x, int y, int w, int h,
                 COLORREF c, HFONT f, UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE) {
    RECT r = { x, y, x + w, y + h };
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c);
    SelectObject(dc, f);
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, flags);
}

static void Radio(HDC dc, int x, int y, bool on) {
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    const float cx = x + 9.0f, cy = y + 9.0f, r = 8.0f;
    Gdiplus::SolidBrush fill(Gdiplus::Color(255, 30, 30, 35));
    g.FillEllipse(&fill, cx - r, cy - r, r * 2, r * 2);
    Gdiplus::Pen pen(on ? Gdiplus::Color(255, 77, 140, 255) : Gdiplus::Color(255, 150, 150, 158), 2.0f);
    g.DrawEllipse(&pen, cx - r, cy - r, r * 2, r * 2);
    if (on) {
        const float dr = 4.0f;
        Gdiplus::SolidBrush dot(Gdiplus::Color(255, 77, 140, 255));
        g.FillEllipse(&dot, cx - dr, cy - dr, dr * 2, dr * 2);
    }
}

static void Check(HDC dc, int x, int y, bool on) {
    RECT r = { x, y, x + 18, y + 18 };
    FillRound(dc, r, 4, on ? C_ACCENT : C_SIDE);
    HPEN pen = CreatePen(PS_SOLID, 1, on ? C_ACCENT : C_DIM);
    HBRUSH br = (HBRUSH)GetStockObject(NULL_BRUSH);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, 4, 4);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(pen);
    if (on) {
        HPEN p = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
        HGDIOBJ o = SelectObject(dc, p);
        MoveToEx(dc, x + 4, y + 9, nullptr);
        LineTo(dc, x + 8, y + 13);
        LineTo(dc, x + 14, y + 5);
        SelectObject(dc, o);
        DeleteObject(p);
    }
}

static void Button(HDC dc, const RECT &r, const wchar_t *t, int id, bool primary) {
    bool hot = g_hot == id;
    COLORREF fill = primary ? (hot ? C_ACC_HI : C_ACCENT) : (hot ? C_HOVER : C_BTN);
    FillRound(dc, r, 7, fill);
    if (!primary) {
        HPEN pen = CreatePen(PS_SOLID, 1, C_BORDER);
        HBRUSH br = (HBRUSH)GetStockObject(NULL_BRUSH);
        HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
        RoundRect(dc, r.left, r.top, r.right, r.bottom, 7, 7);
        SelectObject(dc, ob); SelectObject(dc, op);
        DeleteObject(pen);
    }
    RECT tr = r;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, primary ? RGB(255, 255, 255) : C_TEXT);
    SelectObject(dc, g_fBody);
    DrawTextW(dc, t, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void AddHit(int x, int y, int w, int h, int id) {
    Hit t;
    t.r = { x, y, x + w, y + h };
    t.id = id;
    g_hits.push_back(t);
}

static void RadioRow(HDC dc, int x, int y, int w, int id, bool on, const wchar_t *label) {
    if (g_hot == id) {
        RECT r = { x - 8, y - 4, x + w, y + 30 };
        FillRound(dc, r, 7, C_HOVER);
    }
    Radio(dc, x, y + 2, on);
    Text(dc, label, x + 30, y, w - 30, 28, C_TEXT, g_fBody);
    AddHit(x - 8, y - 4, w + 8, 34, id);
}

static void DisplaySwitch(HDC dc, int x, int y, int w);

static void Sidebar(HDC dc, RECT cr) {
    RECT sb = { 0, 0, 260, cr.bottom };
    HBRUSH sbr = CreateSolidBrush(C_SIDE);
    FillRect(dc, &sb, sbr);
    DeleteObject(sbr);
    Text(dc, L"vrglass", 24, 16, 220, 36, C_TEXT, g_fTitle);
    Text(dc, L"HUAWEI VR Glass CV10", 24, 52, 220, 18, C_DIM, g_fSmall);

    DisplaySwitch(dc, 20, 84, 220);
    static const wchar_t *menu[] = { L"追踪模式", L"设置", L"SteamVR" };
    static const int ids[] = { ID_MENU_TRACK, ID_MENU_SETTINGS, ID_MENU_STEAMVR };
    for (int i = 0; i < 3; i++) {
        int y = 138 + i * 44;
        if (g_page == i && !g_desktop) {
            RECT r = { 12, y, 248, y + 40 };
            FillRound(dc, r, 8, C_HOVER);
            RECT bar = { 12, y + 8, 16, y + 32 };
            FillRound(dc, bar, 2, C_ACCENT);
        } else if (g_hot == ids[i]) {
            RECT r = { 12, y, 248, y + 40 };
            FillRound(dc, r, 8, RGB(40, 40, 48));
        }
        Text(dc, menu[i], 28, y, 200, 40, (g_page == i && !g_desktop) ? C_TEXT : C_DIM, g_fBody);
        AddHit(12, y, 236, 40, ids[i]);
    }
}

// segmented display-mode switch, top-right
static void DisplaySwitch(HDC dc, int x, int y, int w) {
    RECT box = { x, y, x + w, y + 34 };
    FillRound(dc, box, 17, C_CARD);
    // SteamVR segment
    {
        RECT r = { x + 3, y + 3, x + 3 + (w - 6) / 2, y + 31 };
        if (!g_desktop) FillRound(dc, r, 14, C_ACCENT);
        else if (g_hot == ID_TOGGLE_STEAMVR) FillRound(dc, r, 14, C_HOVER);
        RECT tr = r;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, !g_desktop ? RGB(255, 255, 255) : C_DIM);
        SelectObject(dc, g_fSmall);
        DrawTextW(dc, L"SteamVR", -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        AddHit(x + 3, y + 3, (w - 6) / 2, 28, ID_TOGGLE_STEAMVR);
    }
    // Desktop projection segment
    {
        RECT r = { x + 3 + (w - 6) / 2, y + 3, x + w - 3, y + 31 };
        if (g_desktop) FillRound(dc, r, 14, C_ACCENT);
        else if (g_hot == ID_TOGGLE_DESKTOP) FillRound(dc, r, 14, C_HOVER);
        RECT tr = r;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, g_desktop ? RGB(255, 255, 255) : C_DIM);
        SelectObject(dc, g_fSmall);
        DrawTextW(dc, L"桌面投影", -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        AddHit(x + 3 + (w - 6) / 2, y + 3, (w - 6) / 2, 28, ID_TOGGLE_DESKTOP);
    }
}

static void PaintPage(HDC dc) {
    RECT cr;
    GetClientRect(g_hwnd, &cr);
    g_hits.clear();
    Sidebar(dc, cr);

    const int px = 300;
    const int pw = cr.right - px - 30;
    const int y0 = 86;

    if (g_desktop) {
        Text(dc, L"桌面投影", px, 20, 400, 40, C_TEXT, g_fTitle2);
        Card(dc, px, y0, pw, cr.bottom - y0 - 60);
        Text(dc, L"直接投影桌面（尚未实现）", px, y0, pw, cr.bottom - y0 - 60, C_DIM, g_fBody,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else if (g_page == PAGE_TRACK) {
        Text(dc, L"追踪模式", px, 20, 400, 40, C_TEXT, g_fTitle2);
        Card(dc, px, y0, pw, 150);
        RadioRow(dc, px + 24, y0 + 28, pw - 60, ID_TRACK_3, !g_6dof, L"3DoF");
        RadioRow(dc, px + 24, y0 + 78, pw - 60, ID_TRACK_6, g_6dof, L"6DoF");
        Text(dc, L"3DoF 仅头部旋转；6DoF 含头部与手柄位置追踪。切换后需重启 SteamVR。",
             px, y0 + 168, pw, 24, C_DIM, g_fBody);
    } else if (g_page == PAGE_SETTINGS) {
        Text(dc, L"设置", px, 20, 400, 40, C_TEXT, g_fTitle2);
        Card(dc, px, y0, pw, 250);
        {
            int y = y0 + 34;
            if (g_hot == ID_HOVER) {
                RECT r = { px + 12, y - 6, px + pw - 12, y + 32 };
                FillRound(dc, r, 7, C_HOVER);
            }
            Check(dc, px + 24, y + 2, g_hover);
            Text(dc, L"SteamVR 主界面选取震动", px + 54, y, pw - 80, 28, C_TEXT, g_fBody);
            AddHit(px + 12, y - 6, pw - 24, 38, ID_HOVER);
        }
        Text(dc, L"眼高", px + 24, y0 + 108, 60, 28, C_TEXT, g_fBody);
        Text(dc, L"m", px + 180, y0 + 108, 20, 28, C_DIM, g_fBody);
        {
            RECT r = { px + 24, y0 + 184, px + 144, y0 + 216 };
            Button(dc, r, L"应用设置", ID_APPLY, true);
            AddHit(px + 24, y0 + 184, 120, 32, ID_APPLY);
        }
        Text(dc, L"修改后点击“应用设置”保存，重启 SteamVR 后生效。",
             px, y0 + 266, pw, 24, C_DIM, g_fBody);
    } else {
        Text(dc, L"SteamVR", px, 20, 400, 40, C_TEXT, g_fTitle2);
        Card(dc, px, y0, pw, 264);
        const wchar_t *k[] = { L"SteamVR", L"驱动", L"追踪模式", L"眼高", L"SteamVR 主界面选取震动", L"6DoF SLAM" };
        std::wstring v[6];
        v[0] = g_running ? L"运行中" : L"未运行";
        v[1] = g_driver ? L"已安装" : L"缺失";
        v[2] = g_6dof ? L"6DoF" : L"3DoF";
        {
            wchar_t eb[32];
            swprintf(eb, 32, L"%.2f m", g_eye);
            v[3] = eb;
        }
        v[4] = g_hover ? L"开启" : L"关闭";
        v[5] = g_slam_ok ? L"已配置" : L"缺少资源";
        for (int i = 0; i < 6; i++) {
            int y = y0 + 28 + i * 34;
            Text(dc, k[i], px + 24, y, 300, 28, C_DIM, g_fBody);
            Text(dc, v[i], px + 340, y, 260, 28,
                 (i == 0 && g_running) ? C_ACCENT : (i == 5 && !g_slam_ok ? RGB(230, 120, 110) : C_TEXT),
                 g_fBody);
        }
        {
            RECT r1 = { px + 24, y0 + 284, px + 124, y0 + 320 };
            RECT r2 = { px + 134, y0 + 284, px + 234, y0 + 320 };
            RECT r3 = { px + 244, y0 + 284, px + 344, y0 + 320 };
            Button(dc, r1, L"启动", ID_START, false);
            Button(dc, r2, L"停止", ID_STOP, false);
            Button(dc, r3, L"重启", ID_RESTART, false);
            AddHit(px + 24, y0 + 284, 100, 36, ID_START);
            AddHit(px + 134, y0 + 284, 100, 36, ID_STOP);
            AddHit(px + 244, y0 + 284, 100, 36, ID_RESTART);
        }
        Text(dc, L"切换追踪模式或修改设置后，需要重启 SteamVR 生效。", px, y0 + 334, pw, 24, C_DIM, g_fBody);
        if (!g_slam_ok)
            Text(dc, L"6DoF SLAM 缺少资源：把官方的 steamVRDriver 文件夹放到 driver\\resources\\，"
                     L"或安装官方助手后重启 SteamVR。",
                 px, y0 + 362, pw, 24, RGB(230, 120, 110), g_fBody);
    }

    Text(dc, g_status, 24, cr.bottom - 30, 900, 22, C_DIM, g_fSmall);
}

static void Paint(HDC dc) {
    RECT cr;
    GetClientRect(g_hwnd, &cr);
    HBRUSH bg = CreateSolidBrush(C_BG);
    FillRect(dc, &cr, bg);
    DeleteObject(bg);
    PaintPage(dc);

    if (!g_toast.empty() && GetTickCount64() < g_toastUntil) {
        SIZE sz = { 0, 0 };
        SelectObject(dc, g_fBody);
        GetTextExtentPoint32W(dc, g_toast.c_str(), (int)g_toast.size(), &sz);
        int tw = sz.cx + 36, th = 36;
        int x = (cr.right - tw) / 2, y = cr.bottom - 76;
        RECT r = { x, y, x + tw, y + th };
        FillRound(dc, r, 9, C_ACCENT);
        Text(dc, g_toast, x + 18, y, tw - 36, th, RGB(255, 255, 255), g_fBody);
    }
}

static int HitTest(int x, int y) {
    POINT p = { x, y };
    for (const auto &h : g_hits)
        if (PtInRect(&h.r, p)) return h.id;
    return ID_NONE;
}

static void SetPage(int p) {
    g_page = p;
    if (g_edit) ShowWindow(g_edit, (!g_desktop && p == PAGE_SETTINGS) ? SW_SHOW : SW_HIDE);
    Refresh();
}

static void Click(int id) {
    switch (id) {
    case ID_MENU_TRACK:    SetPage(PAGE_TRACK); break;
    case ID_MENU_SETTINGS: SetPage(PAGE_SETTINGS); break;
    case ID_MENU_STEAMVR:  SetPage(PAGE_STEAMVR); break;
    case ID_TOGGLE_STEAMVR:
        g_desktop = false;
        SetPage(PAGE_STEAMVR);
        break;
    case ID_TOGGLE_DESKTOP:
        g_desktop = true;
        SetPage(PAGE_TRACK); // page unused while the desktop placeholder is shown
        break;
    case ID_TRACK_3:       g_6dof = false; Refresh(); break;
    case ID_TRACK_6:       g_6dof = true; Refresh(); break;
    case ID_HOVER:         g_hover = !g_hover; Refresh(); break;
    case ID_APPLY:         ApplyFromControls(); return;
    case ID_START:         ApplySilent(); StartSteamVR(); Refresh(); return;
    case ID_STOP:          StopSteamVR(); return;
    case ID_RESTART:       ApplySilent(); StopSteamVR(); Sleep(400); StartSteamVR(); return;
    default: return;
    }
}

LRESULT CALLBACK WndProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_fTitle = CreateFontW(-30, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        g_fTitle2 = CreateFontW(-26, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        g_fBody = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        g_fSmall = CreateFontW(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        g_editBrush = CreateSolidBrush(C_CARD);

        g_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL,
                                 400, 190, 70, 28, hw, (HMENU)999, nullptr, nullptr);
        if (g_edit) {
            SendMessageW(g_edit, WM_SETFONT, (WPARAM)g_fBody, TRUE);
            wchar_t eb[32];
            swprintf(eb, 32, L"%.2f", g_eye);
            SetWindowTextW(g_edit, eb);
        }
        BOOL dark = TRUE;
        DwmSetWindowAttribute(hw, 20, &dark, sizeof(dark));
        SetPage(PAGE_TRACK);
        SetTimer(hw, 1, 1000, nullptr);
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, C_TEXT);
        SetBkColor(dc, C_CARD);
        return (LRESULT)g_editBrush;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hw, &ps);
        HDC mem = CreateCompatibleDC(dc);
        RECT cr;
        GetClientRect(hw, &cr);
        HBITMAP bmp = CreateCompatibleBitmap(dc, cr.right, cr.bottom);
        HGDIOBJ ob = SelectObject(mem, bmp);
        Paint(mem);
        BitBlt(dc, 0, 0, cr.right, cr.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, ob);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hw, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int id = HitTest(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (id != g_hot) {
            g_hot = id;
            TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, hw, 0 };
            TrackMouseEvent(&t);
            InvalidateRect(hw, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_hot) { g_hot = 0; InvalidateRect(hw, nullptr, FALSE); }
        return 0;
    case WM_LBUTTONDOWN: {
        int id = HitTest(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (id != ID_NONE) {
            g_down = id;
            InvalidateRect(hw, nullptr, FALSE);
            SetCapture(hw);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (g_down) {
            int id = HitTest(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            int d = g_down;
            g_down = 0;
            ReleaseCapture();
            InvalidateRect(hw, nullptr, FALSE);
            if (id == d) Click(d);
        }
        return 0;
    }
    case WM_TIMER:
        Refresh();
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case WM_CLOSE:
        DestroyWindow(hw);
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR, int show) {
    Gdiplus::GdiplusStartupInput gi;
    ULONG_PTR gdipToken = 0;
    Gdiplus::GdiplusStartup(&gdipToken, &gi, nullptr);
    LoadIni();
    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"VrGlassUiWnd";
    RegisterClassW(&wc);
    RECT rc = { 0, 0, 1000, 620 };
    AdjustWindowRect(&rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
    g_hwnd = CreateWindowExW(0, L"VrGlassUiWnd", L"vrglass",
                             WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                             CW_USEDEFAULT, CW_USEDEFAULT,
                             rc.right - rc.left, rc.bottom - rc.top,
                             nullptr, nullptr, hi, nullptr);
    if (!g_hwnd) return 1;
    ShowWindow(g_hwnd, show);
    UpdateWindow(g_hwnd);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}
