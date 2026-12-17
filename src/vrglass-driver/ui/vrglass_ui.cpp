// vrglass_ui.cpp - launcher / control panel for the vrglass SteamVR driver.
//
// Modes:   direct desktop projection (placeholder, not implemented yet) / SteamVR
// Tracking: 3DoF / 6DoF (written to vrglass.ini as pose_mode=3dof|6dof)
//
// The panel edits the driver's vrglass.ini next to driver_vrglass.dll and can
// start / stop / restart SteamVR. All controls are plain Win32.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <string>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")

#define ID_RAD_STEAM    101
#define ID_RAD_DESKTOP  102
#define ID_RAD_3DOF     103
#define ID_RAD_6DOF     104
#define ID_CHK_HOVER    105
#define ID_EDIT_EYE     106
#define ID_BTN_APPLY    107
#define ID_BTN_START    108
#define ID_BTN_STOP     109
#define ID_BTN_RESTART  110
#define ID_STATUS       111

static HWND g_hwnd = nullptr;
static HWND g_radDesktop = nullptr, g_radSteam = nullptr;
static HWND g_rad3 = nullptr, g_rad6 = nullptr;
static HWND g_chkHover = nullptr, g_editEye = nullptr;
static HWND g_status = nullptr;
static HFONT g_font = nullptr;
static bool  g_6dof = true;
static bool  g_hover = false;
static float g_eye = 1.10f;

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
    // Prefer the Steam install path from the registry, else the known local path.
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

static void RefreshStatus() {
    if (!g_status) return;
    wchar_t buf[256];
    bool run = SteamRunning();
    bool dll = GetFileAttributesW((DriverDir() + L"\\driver_vrglass.dll").c_str()) != INVALID_FILE_ATTRIBUTES;
    swprintf(buf, 256, L"SteamVR: %s   驱动: %s   %s", run ? L"运行中" : L"未运行",
             dll ? L"已安装" : L"缺失", g_6dof ? L"6DoF" : L"3DoF");
    SetWindowTextW(g_status, buf);
}

static void ApplyFromControls() {
    wchar_t buf[64] = { 0 };
    GetWindowTextW(g_editEye, buf, 64);
    float h = (float)_wtof(buf);
    if (h >= 0.5f && h <= 2.5f) g_eye = h;
    g_hover = SendMessageW(g_chkHover, BM_GETCHECK, 0, 0) == BST_CHECKED;
    g_6dof = SendMessageW(g_rad6, BM_GETCHECK, 0, 0) == BST_CHECKED;
    SaveIni();
    RefreshStatus();
    MessageBoxW(g_hwnd, L"已写入 vrglass.ini。\n\n3DoF/6DoF 切换和触觉设置需要重启 SteamVR 后生效。",
                L"vrglass", MB_OK | MB_ICONINFORMATION);
}

static void StartSteamVR() {
    std::wstring exe = SteamVrStartup();
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(g_hwnd, L"找不到 SteamVR (vrstartup.exe)。", L"vrglass", MB_OK | MB_ICONERROR);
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
    RefreshStatus();
}

static HWND Make(HWND parent, const wchar_t *cls, const wchar_t *text, DWORD style,
                 int x, int y, int w, int h, int id) {
    HWND hw = CreateWindowExW(0, cls, text, style | WS_CHILD | WS_VISIBLE,
                              x, y, w, h, parent, (HMENU)(intptr_t)id, nullptr, nullptr);
    if (hw && g_font) SendMessageW(hw, WM_SETFONT, (WPARAM)g_font, TRUE);
    return hw;
}

LRESULT CALLBACK WndProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        // Display mode
        Make(hw, L"STATIC", L"显示模式", 0, 16, 14, 200, 18, 0);
        g_radDesktop = Make(hw, L"BUTTON", L"直接投影桌面（未实现）", BS_AUTORADIOBUTTON | WS_GROUP,
                            16, 40, 260, 22, ID_RAD_DESKTOP);
        g_radSteam = Make(hw, L"BUTTON", L"SteamVR", BS_AUTORADIOBUTTON, 16, 66, 260, 22, ID_RAD_STEAM);
        EnableWindow(g_radDesktop, FALSE);
        SendMessageW(g_radSteam, BM_SETCHECK, BST_CHECKED, 0);

        // Tracking mode
        Make(hw, L"STATIC", L"追踪模式", 0, 300, 14, 160, 18, 0);
        g_rad3 = Make(hw, L"BUTTON", L"3DoF", BS_AUTORADIOBUTTON | WS_GROUP, 300, 40, 160, 22, ID_RAD_3DOF);
        g_rad6 = Make(hw, L"BUTTON", L"6DoF", BS_AUTORADIOBUTTON, 300, 66, 160, 22, ID_RAD_6DOF);
        SendMessageW(g_6dof ? g_rad6 : g_rad3, BM_SETCHECK, BST_CHECKED, 0);

        // Haptics + eye height
        Make(hw, L"STATIC", L"设置", 0, 16, 104, 200, 18, 0);
        g_chkHover = Make(hw, L"BUTTON", L"过滤 SteamVR 界面悬停触觉", BS_AUTOCHECKBOX,
                          16, 128, 260, 22, ID_CHK_HOVER);
        SendMessageW(g_chkHover, BM_SETCHECK, g_hover ? BST_CHECKED : BST_UNCHECKED, 0);
        Make(hw, L"STATIC", L"眼高 (m):", 0, 16, 164, 90, 18, 0);
        g_editEye = Make(hw, L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER, 110, 160, 80, 22, ID_EDIT_EYE);
        wchar_t eb[32];
        swprintf(eb, 32, L"%.2f", g_eye);
        SetWindowTextW(g_editEye, eb);

        Make(hw, L"BUTTON", L"应用设置", BS_PUSHBUTTON, 16, 200, 120, 30, ID_BTN_APPLY);
        Make(hw, L"BUTTON", L"启动 SteamVR", BS_PUSHBUTTON, 16, 240, 120, 30, ID_BTN_START);
        Make(hw, L"BUTTON", L"停止 SteamVR", BS_PUSHBUTTON, 146, 240, 120, 30, ID_BTN_STOP);
        Make(hw, L"BUTTON", L"重启 SteamVR", BS_PUSHBUTTON, 276, 240, 120, 30, ID_BTN_RESTART);

        g_status = Make(hw, L"STATIC", L"", 0, 16, 290, 440, 18, ID_STATUS);
        RefreshStatus();
        SetTimer(hw, 1, 1000, nullptr);
        return 0;
    }
    case WM_COMMAND: {
        switch (LOWORD(wp)) {
        case ID_BTN_APPLY:   ApplyFromControls(); break;
        case ID_BTN_START:   StartSteamVR(); RefreshStatus(); break;
        case ID_BTN_STOP:    StopSteamVR(); break;
        case ID_BTN_RESTART: StopSteamVR(); Sleep(500); StartSteamVR(); break;
        case ID_RAD_3DOF:
        case ID_RAD_6DOF:
        case ID_RAD_STEAM:
        case ID_CHK_HOVER:
            break;
        }
        return 0;
    }
    case WM_TIMER:
        RefreshStatus();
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
    LoadIni();
    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"VrGlassUiWnd";
    RegisterClassW(&wc);
    g_hwnd = CreateWindowExW(0, L"VrGlassUiWnd", L"vrglass", WS_OVERLAPPED | WS_CAPTION |
                             WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, CW_USEDEFAULT,
                             480, 360, nullptr, nullptr, hi, nullptr);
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
