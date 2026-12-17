// vrglass_driver.cpp
// Minimal SteamVR driver for HUAWEI VR Glass CV10.
// - HMD pose: 6-axis Mahony fusion over raw IMU from Huawei's Hmd.dll (getRawPose)
// - Display: 3200x1600 panel, per-eye 1600x1600, 90Hz, identity distortion (first bring-up)
// - No dependency on NOLO HOME / NoloClientLib.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <Xinput.h>
#include <guiddef.h>
#include <setupapi.h>
#pragma comment(lib, "xinput.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "advapi32.lib")
#include "openvr_driver.h"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdarg>
#include <memory>
#include <string>
#include <thread>
#include <atomic>
#include <chrono>

static HMODULE g_self_module = nullptr;

extern "C" __declspec(dllexport) void *HmdDriverFactory(const char *pInterfaceName, int *pReturnCode);

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self_module = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

static void DLog(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vr::VRDriverLog()->Log(buf);
}

// ---------------------------------------------------------------- Hmd.dll

typedef void *(*PFN_Create)();
typedef void  (*PFN_Raw)(void *out);
typedef void  (*PFN_Void)();

static HMODULE g_hmd_dll = nullptr;
static void   *g_hmd_drv = nullptr;
static PFN_Raw g_hmd_get_raw = nullptr;

// Huawei 6DoF visual module ("6DoF Gaming Kit Par-CG012") through VR6DOF.dll:
// GetHwSlamClient() returns a singleton whose vtable[2](client, out) fills
// { ...; float q[4] at +24 (x,y,z,w); float pos[3] at +40 } at ~15 Hz.
static HMODULE g_vr6dof_dll = nullptr;
static void   *g_slam_client = nullptr;
typedef void *(*PFN_SlamGetPose)(void *client, void *out, void *a3, void *a4);
static PFN_SlamGetPose g_slam_get_pose = nullptr;
static bool   g_sixdof_ok = false;
static bool   g_slam_origin_valid = false;
static float  g_slam_origin[3] = { 0.0f, 0.0f, 0.0f };
static float  g_world_origin_x = 0.0f, g_world_origin_z = 0.0f;

// Driver-side recenter (yaw only). SteamVR's own ResetZeroPose has no effect with this
// 3DoF extended-mode driver, so we do it here, triggered by the gamepad Y long-press
// (same as SteamVR's default quickrecenter binding) or F9.
static std::atomic<bool> g_recenter_req{ false };
static std::atomic<float> g_yaw_offset{ 0.0f };
static std::atomic<float> g_pitch_offset{ 0.0f };
// Virtual standing eye height (3DoF: no position tracking). Adjustable with F10/F11.
static std::atomic<float> g_eye_height{ 1.60f };
static std::atomic<bool> g_hid_test{ false };   // ini: hid_test=1 -> keyboard synthesises HID buttons for testing
static std::atomic<bool> g_haptic_hover{ false }; // ini: haptic_hover=0 -> drop SteamVR UI hover haptics
static std::atomic<bool> g_use_6dof{ true }; // ini: pose_mode=3dof disables SLAM position tracking
static std::atomic<int> g_ctrl_type{ 1 }; // 0 = vive_controller, 1 = oculus_touch
// Latest HMD orientation/height, shared with the virtual mouse controller.
static std::atomic<float> g_hmd_qw{ 1.0f }, g_hmd_qx{ 0.0f }, g_hmd_qy{ 0.0f }, g_hmd_qz{ 0.0f };
static std::atomic<bool> g_slam_ctrl_valid[2]{ {false}, {false} };
static std::atomic<float> g_slam_ctrl_q[2][4]{};
static std::atomic<float> g_slam_ctrl_p[2][3]{};

static std::wstring DriverDir() {
    wchar_t p[MAX_PATH];
    if (g_self_module && GetModuleFileNameW(g_self_module, p, MAX_PATH) > 0) {
        wchar_t *s = wcsrchr(p, L'\\');
        if (s) { *s = 0; return p; }
    }
    return L"";
}

static void LoadEyeHeight() {
    std::wstring f = DriverDir() + L"\\vrglass.ini";
    FILE *fp = _wfopen(f.c_str(), L"r");
    if (!fp) return;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        float h = 0.0f;
        if (sscanf(line, "eye_height=%f", &h) == 1 && h >= 0.5f && h <= 2.5f) {
            g_eye_height.store(h);
            DLog("vrglass: eye height from ini: %.2f m", h);
        }
        char ct[64];
        if (sscanf(line, "controller_type=%63s", ct) == 1) {
            g_ctrl_type.store(strcmp(ct, "vive") == 0 ? 0 : 1);
            DLog("vrglass: controller type from ini: %s", ct);
        }
        char ht[16];
        if (sscanf(line, "hid_test=%15s", ht) == 1) {
            g_hid_test.store(strcmp(ht, "1") == 0 || strcmp(ht, "true") == 0);
            DLog("vrglass: hid_test=%d", g_hid_test.load() ? 1 : 0);
        }
        char hh[16];
        if (sscanf(line, "haptic_hover=%15s", hh) == 1) {
            g_haptic_hover.store(!(strcmp(hh, "0") == 0 || strcmp(hh, "false") == 0));
            DLog("vrglass: haptic_hover=%d", g_haptic_hover.load() ? 1 : 0);
        }
        char pm[16];
        if (sscanf(line, "pose_mode=%15s", pm) == 1) {
            g_use_6dof.store(!(strcmp(pm, "3dof") == 0 || strcmp(pm, "3") == 0));
            DLog("vrglass: pose_mode=%s", g_use_6dof.load() ? "6dof" : "3dof");
        }
    }
    fclose(fp);
}

static void SaveEyeHeight(float h) {
    std::wstring f = DriverDir() + L"\\vrglass.ini";
    FILE *fp = _wfopen(f.c_str(), L"w");
    if (fp) {
        fprintf(fp, "eye_height=%.2f\ncontroller_type=%s\nhid_test=%d\nhaptic_hover=%d\npose_mode=%s\n", h, g_ctrl_type.load() == 0 ? "vive_controller" : "oculus_touch", g_hid_test.load() ? 1 : 0, g_haptic_hover.load() ? 1 : 0, g_use_6dof.load() ? "6dof" : "3dof");
        fclose(fp);
    }
}

static bool FindHmdDll(wchar_t *out, size_t out_count) {
    // 1. next to our own DLL
    wchar_t self[MAX_PATH];
    if (GetModuleFileNameW(g_self_module, self, MAX_PATH) > 0) {
        std::wstring dir(self);
        size_t pos = dir.find_last_of(L"\\/");
        if (pos != std::wstring::npos) dir = dir.substr(0, pos + 1);
        std::wstring p = dir + L"Hmd.dll";
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) {
            wcsncpy(out, p.c_str(), out_count - 1);
            out[out_count - 1] = 0;
            return true;
        }
    }
    // 2. known locations
    const wchar_t *cands[] = {
        nullptr
    };
    for (int i = 0; cands[i]; ++i) {
        if (GetFileAttributesW(cands[i]) != INVALID_FILE_ATTRIBUTES) {
            wcsncpy(out, cands[i], out_count - 1);
            out[out_count - 1] = 0;
            return true;
        }
    }
    return false;
}

// VR6DOF reads HKCU\Software\HuaweiPCVRAssistant\RegisterPath to locate its
// steamVRDriver\huaweiVR\bin\win64 resources (vrglass-handler-default.xml,
// data\map). Without that value Vr6DofPose::Init() returns -1 and the 6DoF
// SLAM never starts. The official assistant writes it on install; make sure
// it points at a directory that actually contains the resources.
static bool SlamAssetsAt(const std::wstring &root) {
    std::wstring xml = root + L"\\steamVRDriver\\huaweiVR\\bin\\win64\\vrglass-handler-default.xml";
    return GetFileAttributesW(xml.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static std::wstring RegGetString(HKEY hk, const wchar_t *name) {
    wchar_t buf[1024] = { 0 };
    DWORD sz = sizeof(buf), ty = 0;
    if (RegGetValueW(hk, nullptr, name, RRF_RT_REG_SZ, &ty, buf, &sz) == ERROR_SUCCESS)
        return buf;
    return L"";
}

static void EnsureSlamRegisterPath() {
    HKEY hk = nullptr;
    bool haveKey = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\HuaweiPCVRAssistant",
                                   0, nullptr, 0, KEY_READ | KEY_SET_VALUE, nullptr, &hk, nullptr) == ERROR_SUCCESS;
    std::wstring cur = haveKey ? RegGetString(hk, L"RegisterPath") : L"";
    if (!cur.empty() && SlamAssetsAt(cur)) {
        DLog("vrglass: SLAM RegisterPath=%ls", cur.c_str());
        if (haveKey) RegCloseKey(hk);
        return;
    }
    wchar_t self[MAX_PATH] = { 0 };
    std::wstring exeDir;
    if (GetModuleFileNameW(g_self_module, self, MAX_PATH) > 0) {
        std::wstring s(self);
        size_t k = s.find_last_of(L"\\/");
        if (k != std::wstring::npos) exeDir = s.substr(0, k + 1);
    }
    std::wstring cands[4];
    if (!exeDir.empty()) cands[0] = exeDir + L"..\\..\\resources";
    cands[1] = L"C:\\Program Files (x86)\\HwPCVR Assistant";
    cands[2] = L"C:\\Program Files\\HwPCVR Assistant";
    cands[3] = L"D:\\Program Files (x86)\\HwPCVR Assistant";
    for (int i = 0; i < 4; ++i) {
        if (cands[i].empty() || !SlamAssetsAt(cands[i])) continue;
        wchar_t full[MAX_PATH * 2] = { 0 };
        DWORD fl = GetFullPathNameW(cands[i].c_str(), MAX_PATH * 2, full, nullptr);
        std::wstring root = (fl > 0 && fl < MAX_PATH * 2) ? std::wstring(full) : cands[i];
        if (haveKey) {
            DWORD n = (DWORD)((root.size() + 1) * sizeof(wchar_t));
            RegSetValueExW(hk, L"RegisterPath", 0, REG_SZ, (const BYTE *)root.c_str(), n);
            RegSetValueExW(hk, L"Path", 0, REG_SZ, (const BYTE *)root.c_str(), n);
            DLog("vrglass: SLAM RegisterPath set to %ls", root.c_str());
            RegCloseKey(hk);
        }
        return;
    }
    DLog("vrglass: SLAM resources not found (RegisterPath=%ls) - put the official "
         "steamVRDriver folder under driver\\resources, or install the official assistant",
         cur.c_str());
    if (haveKey) RegCloseKey(hk);
}

static bool InitHmdLib() {
    if (g_hmd_dll) return true;
    wchar_t path[MAX_PATH * 2] = {0};
    if (!FindHmdDll(path, MAX_PATH * 2)) {
        DLog("vrglass: Hmd.dll not found");
        return false;
    }
    // VR6DOF.dll loads arvr_slam / HandlerDLL / HiORBLib / opencv / Ceres by bare name,
    // so the Hmd.dll directory must be on the DLL search path (the official driver does
    // SetDllDirectory(<install>/steamVRDriver/huaweiVR/bin/win64) for the same reason).
    {
        std::wstring hp(path);
        size_t cut = hp.find_last_of(L"\\/");
        if (cut != std::wstring::npos) {
            std::wstring hdir = hp.substr(0, cut + 1);
            SetDllDirectoryW(hdir.c_str());
            g_vr6dof_dll = LoadLibraryExW((hdir + L"VR6DOF.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        }
    }
    g_hmd_dll = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_hmd_dll) {
        DLog("vrglass: LoadLibrary Hmd.dll failed (%lu) %ls", GetLastError(), path);
        return false;
    }
    PFN_Create crt = (PFN_Create)(void *)GetProcAddress(g_hmd_dll, "createHmdDriver");
    g_hmd_get_raw = (PFN_Raw)(void *)GetProcAddress(g_hmd_dll, "getRawPose");
    PFN_Void imu = (PFN_Void)(void *)GetProcAddress(g_hmd_dll, "enableHmdImu");
    if (!g_hmd_get_raw) {
        DLog("vrglass: Hmd.dll has no getRawPose");
        return false;
    }
    EnsureSlamRegisterPath();
    if (crt) g_hmd_drv = crt();
    if (imu) imu();
    DLog("vrglass: Hmd.dll loaded (%ls) drv=%p", path, g_hmd_drv);

    // The slam client is a singleton created by VR6DOF and initialized inside
    // createHmdDriver(). Only touch it if Hmd.dll reports that init succeeded.
    if (g_hmd_drv && g_vr6dof_dll) {
        bool hmd_slam_ok = (((unsigned char *)g_hmd_dll)[0xF9E8] != 0);
        DLog("vrglass: 6DoF slam init flag=%d", hmd_slam_ok ? 1 : 0);
        if (hmd_slam_ok) {
            typedef void *(*PFN_GetSlamClient)();
            PFN_GetSlamClient gc = (PFN_GetSlamClient)(void *)GetProcAddress(g_vr6dof_dll, "GetHwSlamClient");
            if (gc) g_slam_client = gc();
            if (g_slam_client) {
                void **vt = *(void ***)g_slam_client;
                g_slam_get_pose = (PFN_SlamGetPose)vt[2];
            }
            if (g_slam_get_pose) {
                unsigned char sb[0x400];
                memset(sb, 0, sizeof(sb));
                void *sret = g_slam_get_pose(g_slam_client, sb, (void *)0xE4, (void *)0);
                DLog("vrglass: slam pose ret=%p", sret);
                float *sf = (float *)sb;
                float n = sqrtf(sf[6] * sf[6] + sf[7] * sf[7] + sf[8] * sf[8] + sf[9] * sf[9]);
                g_sixdof_ok = (n > 0.9f && n < 1.1f && fabsf(sf[10]) < 100.0f && fabsf(sf[11]) < 100.0f && fabsf(sf[12]) < 100.0f);
                DLog("vrglass: 6DoF slam client=%p posefn=%p ok=%d q=(%.3f %.3f %.3f %.3f) p=(%.3f %.3f %.3f)",
                     g_slam_client, (void *)g_slam_get_pose, g_sixdof_ok ? 1 : 0, sf[6], sf[7], sf[8], sf[9], sf[10], sf[11], sf[12]);
            }
        } else {
            // Diagnostic: Hmd.dll reports the SLAM init failed (flag 0). Ask the
            // singleton directly so the exact HRESULT of its Init() lands in the log.
            typedef void *(*PFN_GetSlamClient)();
            PFN_GetSlamClient gc = (PFN_GetSlamClient)(void *)GetProcAddress(g_vr6dof_dll, "GetHwSlamClient");
            void *cl = gc ? gc() : nullptr;
            DLog("vrglass: slam diag client=%p", cl);
            if (cl) {
                void **vt = *(void ***)cl;
                DLog("vrglass: slam diag vt=%p fn0=%p fn1=%p fn2=%p fn3=%p",
                     vt, vt[0], vt[1], vt[2], vt[3]);
                typedef int (*PFN_SlamInit)(void *);
                int ir = ((PFN_SlamInit)vt[0])(cl);
                DLog("vrglass: slam diag Init()=0x%08X", (unsigned)ir);
            }
        }
    }
    return true;
}

static void ShutdownHmdLib() {
    if (g_hmd_dll) {
        FreeLibrary(g_hmd_dll);
        g_hmd_dll = nullptr;
    }
    g_hmd_get_raw = nullptr;
    g_hmd_drv = nullptr;
}

// ---------------------------------------------------------------- HID controller input
// The Huawei 6DoF visual module (VID_12D1&PID_3A09&MI_02) streams 128-byte HID
// reports. Offsets, decoded from button-capture sessions:
//   byte 49 = left buttons, byte 85 = right buttons
//     0x20 A/X, 0x10 B/Y, 0x02 circle (system/menu), 0x08 stick click; trigger & grip are analog (TBD)
//   sticks (int16 LE, ~+/-1500 full scale): left x@78 y@80, right x@114 y@116
struct HidCtrlState {
    std::atomic<bool> valid{ false };
    std::atomic<bool> trig{ false }, grip{ false }, menu{ false }, stick_click{ false };
    std::atomic<bool> face1{ false }, face2{ false };
    std::atomic<float> trig_v{ 0.0f }, grip_v{ 0.0f };
    std::atomic<float> sx{ 0.0f }, sy{ 0.0f };
};
static HidCtrlState g_hid[2];   // 0 = right, 1 = left
static std::atomic<bool> g_hid_started{ false };

static float  g_stick_off[2][2] = { { 0.0f, 0.0f }, { 0.0f, 0.0f } };
static double g_stick_acc[2][2] = { { 0.0, 0.0 }, { 0.0, 0.0 } };
static int    g_stick_n[2] = { 0, 0 };

static float StickAxis(float raw, float off) {
    float v = (raw - off) / 1500.0f;
    const float dz = 0.12f;
    if (fabsf(v) < dz) return 0.0f;
    v = (v - copysignf(dz, v)) / (1.0f - dz);
    return fmaxf(-1.0f, fminf(1.0f, v));
}

static void ParseHidReport(const unsigned char *b) {
    for (int hand = 0; hand < 2; hand++) {
        int btn = (hand == 0) ? 85 : 49;
        int sx = (hand == 0) ? 114 : 78;
        int sy = (hand == 0) ? 116 : 80;
        unsigned char v = b[btn];
        g_hid[hand].face1.store((v & 0x20) != 0);       // A (right) / X (left)
        g_hid[hand].face2.store((v & 0x10) != 0);       // B (right) / Y (left)
        g_hid[hand].menu.store((v & 0x02) != 0);        // circle button: right system / left menu
        g_hid[hand].stick_click.store((v & 0x08) != 0); // joystick click
        short xs = (short)(b[sx] | (b[sx + 1] << 8));
        short ys = (short)(b[sy] | (b[sy + 1] << 8));
        // Sticks rest at a slightly non-zero raw value: average the first 400
        // reports per hand as the centre, then subtract it.
        // Sticks rest at a slightly non-zero raw value: average early samples
        // as the centre. Samples outside +/-3000 are ignored (a sleeping
        // controller reports garbage); likewise reject an implausible centre.
        if (g_stick_n[hand] < 400) {
            if (fabsf((float)xs) < 3000.0f && fabsf((float)ys) < 3000.0f) {
                g_stick_acc[hand][0] += xs;
                g_stick_acc[hand][1] += ys;
                if (++g_stick_n[hand] == 400) {
                    float cx = (float)(g_stick_acc[hand][0] / 400.0);
                    float cy = (float)(g_stick_acc[hand][1] / 400.0);
                    if (fabsf(cx) > 300.0f) cx = 0.0f;
                    if (fabsf(cy) > 300.0f) cy = 0.0f;
                    g_stick_off[hand][0] = cx;
                    g_stick_off[hand][1] = cy;
                    DLog("vrglass: HID stick centre %s x=%.1f y=%.1f", hand == 0 ? "right" : "left", cx, cy);
                }
            }
        }
        g_hid[hand].sx.store(StickAxis((float)xs, g_stick_off[hand][0]));
        g_hid[hand].sy.store(StickAxis((float)ys, g_stick_off[hand][1]));
        g_hid[hand].valid.store(true);
    }
}

// ------------------------------------------------------------------ haptics
// Standard OpenVR haptic output (/output/haptic). The runtime delivers
// VREvent_Input_HapticVibration; we build the controller's HID output report
// (report ID 2, 64 bytes) and WriteFile it to the same HID interface.
static HANDLE g_hid_haptic = INVALID_HANDLE_VALUE;
static std::atomic<uint64_t> g_haptic_container[2]; // [0]=right, [1]=left property container
static std::atomic<uint64_t> g_haptic_last[2];
static std::atomic<float> g_haptic_acc[2];
static std::atomic<float> g_haptic_amp[2];

static void HapticPacket(uint8_t cmd, uint16_t dur_us, uint8_t amp) {
    HANDLE h = g_hid_haptic;
    if (h == INVALID_HANDLE_VALUE) return;
    unsigned char p[64] = { 0 };
    p[0] = 0x02;                       // HID output report ID 2
    p[1] = cmd;                        // 0x82 right, 0x83 left, 0x86 both
    p[2] = 0x80; p[3] = 0x00; p[4] = 0x0E; p[5] = 0x26;
    p[6] = 0x01; p[7] = 0x01; p[8] = 0x01;
    p[9] = 0x02; p[10] = 0x02;
    p[11] = (uint8_t)(dur_us >> 8); p[12] = (uint8_t)(dur_us & 0xFF);
    p[13] = 0x03; p[14] = 0x01; p[15] = amp;
    p[16] = 0x04; p[17] = 0x01; p[18] = 0x01;
    DWORD n = 0;
    if (!WriteFile(h, p, 64, &n, nullptr)) { static ULONGLONG s_t = 0; if (GetTickCount64() - s_t > 5000) { s_t = GetTickCount64(); DLog("vrglass: haptic write failed %lu", GetLastError()); } }
}
static void HidThreadProc() {
    static const GUID kHidIface = { 0x4d1e55b2, 0xf16f, 0x11cf, { 0x88, 0xcb, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30 } };
    for (;;) {
        HDEVINFO hdev = SetupDiGetClassDevsW(&kHidIface, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (hdev == INVALID_HANDLE_VALUE) { Sleep(1000); continue; }
        wchar_t found[MAX_PATH * 2] = { 0 };
        for (DWORD i = 0; ; i++) {
            SP_DEVICE_INTERFACE_DATA ifd; memset(&ifd, 0, sizeof(ifd)); ifd.cbSize = sizeof(ifd);
            if (!SetupDiEnumDeviceInterfaces(hdev, nullptr, &kHidIface, i, &ifd)) break;
            const DWORD detSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) + MAX_PATH * 4;
            SP_DEVICE_INTERFACE_DETAIL_DATA_W *det = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)malloc(detSize);
            if (!det) break;
            det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            DWORD need = 0;
            if (SetupDiGetDeviceInterfaceDetailW(hdev, &ifd, det, detSize, &need, nullptr)) {
                std::wstring path = det->DevicePath, low = path;
                for (auto &c : low) c = (wchar_t)towlower(c);
                if (low.find(L"vid_12d1&pid_3a09&mi_02") != std::wstring::npos && found[0] == 0)
                    wcsncpy(found, path.c_str(), MAX_PATH * 2 - 1);
            }
            free(det);
        }
        SetupDiDestroyDeviceInfoList(hdev);
        if (found[0] == 0) { Sleep(1000); continue; }
        HANDLE h = CreateFileW(found, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (g_hid_haptic == INVALID_HANDLE_VALUE)
            g_hid_haptic = CreateFileW(found, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) { Sleep(1000); continue; }
        DLog("vrglass: 6DoF HID controller stream opened");
        unsigned char buf[256];
        DWORD n = 0;
        while (ReadFile(h, buf, 128, &n, nullptr) && n >= 118) ParseHidReport(buf);
        CloseHandle(h);
        Sleep(500);
    }
}

static void StartHidThread() {
    bool expected = false;
    if (g_hid_started.compare_exchange_strong(expected, true))
        std::thread(HidThreadProc).detach();
}
// ---------------------------------------------------------------- fusion
// Complementary gyro + accelerometer orientation filter used for the 3DoF
// fallback. Written for this driver from the standard Mahony equations
// (magnetometer feedback intentionally omitted: the glasses have no usable
// magnetometer and the heading comes from the SLAM / recenter path instead).
struct HeadFusion {
    float qw, qx, qy, qz;   // orientation quaternion (body -> world)
    float bx, by, bz;       // estimated gyro bias
    float Kp, Ki;
    float gyroGate;         // rates below this are treated as rest noise
    bool  inited;

    void Init() {
        qw = 1; qx = qy = qz = 0;
        bx = by = bz = 0;
        gyroGate = 1.5f * 3.14159265358979323846f / 180.0f;
        Kp = 2.0f; Ki = 0.05f;
        inited = true;
    }

    // v' = R(q)^T * v  (rotate a world vector into the body frame)
    static void RotQ(float w, float x, float y, float z, const float v[3], float o[3]) {
        float tx = 2.0f * (y * v[2] - z * v[1]);
        float ty = 2.0f * (z * v[0] - x * v[2]);
        float tz = 2.0f * (x * v[1] - y * v[0]);
        o[0] = v[0] + w * tx + (y * tz - z * ty);
        o[1] = v[1] + w * ty + (z * tx - x * tz);
        o[2] = v[2] + w * tz + (x * ty - y * tx);
    }

    void Update(const float acc[3], const float g[3], float dt) {
        if (!inited) Init();
        if (dt <= 0.0f || dt > 0.5f) return;

        float gx = g[0], gy = g[1], gz = g[2];
        if (gyroGate > 1e-5f) {
            float rate = sqrtf(gx * gx + gy * gy + gz * gz);
            if (rate < gyroGate) { gx = gy = gz = 0.0f; }
        }

        // Measured "up" in the body frame (specific force points up).
        float aUp[3] = { -acc[0], -acc[1], -acc[2] };
        float na = sqrtf(aUp[0] * aUp[0] + aUp[1] * aUp[1] + aUp[2] * aUp[2]);
        if (na < 1e-3f) return;
        aUp[0] /= na; aUp[1] /= na; aUp[2] /= na;

        // Predicted "up" from the current orientation.
        float upB[3];
        const float one[3] = { 0, 1, 0 };
        RotQ(qw, -qx, -qy, -qz, one, upB);

        // Cross-product correction pulls the accel estimate onto the gyro one.
        float ex = aUp[1] * upB[2] - aUp[2] * upB[1];
        float ey = aUp[2] * upB[0] - aUp[0] * upB[2];
        float ez = aUp[0] * upB[1] - aUp[1] * upB[0];

        bx -= Ki * ex * dt;
        by -= Ki * ey * dt;
        bz -= Ki * ez * dt;

        gx = gx - bx + Kp * ex;
        gy = gy - by + Kp * ey;
        gz = gz - bz + Kp * ez;

        // Midpoint quaternion integration.
        float hd = 0.5f * dt;
        float q0 = qw, q1 = qx, q2 = qy, q3 = qz;
        float n0 = q0 + hd * (-q1 * gx - q2 * gy - q3 * gz);
        float n1 = q1 + hd * ( q0 * gx + q2 * gz - q3 * gy);
        float n2 = q2 + hd * ( q0 * gy - q1 * gz + q3 * gx);
        float n3 = q3 + hd * ( q0 * gz + q1 * gy - q2 * gx);
        float nn = sqrtf(n0 * n0 + n1 * n1 + n2 * n2 + n3 * n3);
        if (nn < 1e-6f) return;
        qw = n0 / nn; qx = n1 / nn; qy = n2 / nn; qz = n3 / nn;
    }
};
// ---------------------------------------------------------------- display

static const uint32_t kPanelWidth = 3200;
static const uint32_t kPanelHeight = 1600;
static const uint32_t kEyeWidth = 1600;
static const uint32_t kEyeHeight = 1600;

struct MonitorRect {
    int32_t x = 0, y = 0;
    uint32_t w = kPanelWidth, h = kPanelHeight;
};

static MonitorRect g_glass_rect;
static volatile bool g_glass_rect_ready = false;

static BOOL CALLBACK FindMonProc(HMONITOR mon, HDC, LPRECT, LPARAM lp) {
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return TRUE;
    int w = mi.rcMonitor.right - mi.rcMonitor.left;
    int h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    // The glasses panel is 3200x1600 in Windows (CV10 reports HUAWEIAV03).
    if (w == (int)kPanelWidth && h == (int)kPanelHeight) {
        MonitorRect *r = (MonitorRect *)lp;
        r->x = mi.rcMonitor.left;
        r->y = mi.rcMonitor.top;
        r->w = w;
        r->h = h;
        g_glass_rect_ready = true;
        return FALSE;
    }
    return TRUE;
}

static BOOL CALLBACK LogMonProc(HMONITOR mon, HDC, LPRECT, LPARAM) {
    MONITORINFO mi; mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        DLog("vrglass: monitor at (%ld,%ld) size %ldx%ld primary=%d",
             mi.rcMonitor.left, mi.rcMonitor.top,
             mi.rcMonitor.right - mi.rcMonitor.left,
             mi.rcMonitor.bottom - mi.rcMonitor.top,
             (mi.dwFlags & MONITORINFOF_PRIMARY) ? 1 : 0);
    }
    return TRUE;
}

static MonitorRect DetectMonitor() {
    MonitorRect r;
    EnumDisplayMonitors(nullptr, nullptr, LogMonProc, 0);
    EnumDisplayMonitors(nullptr, nullptr, FindMonProc, (LPARAM)&r);
    return r;
}

class CVrGlassDisplay : public vr::IVRDisplayComponent {
public:
    explicit CVrGlassDisplay(const MonitorRect &r) : rect_(r) {}

    void GetWindowBounds(int32_t *pnX, int32_t *pnY, uint32_t *pnWidth, uint32_t *pnHeight) override {
        *pnX = rect_.x; *pnY = rect_.y; *pnWidth = rect_.w; *pnHeight = rect_.h;
    }
bool IsDisplayOnDesktop() override { return true; }
    bool IsDisplayRealDisplay() override { return true; }
    void GetRecommendedRenderTargetSize(uint32_t *pnWidth, uint32_t *pnHeight) override {
        *pnWidth = kEyeWidth; *pnHeight = kEyeHeight;
    }
    void GetEyeOutputViewport(vr::EVREye eEye, uint32_t *pnX, uint32_t *pnY, uint32_t *pnWidth, uint32_t *pnHeight) override {
        *pnX = (eEye == vr::Eye_Left) ? 0 : kEyeWidth;
        *pnY = 0;
        *pnWidth = kEyeWidth;
        *pnHeight = kEyeHeight;
    }
    void GetProjectionRaw(vr::EVREye eEye, float *pfLeft, float *pfRight, float *pfTop, float *pfBottom) override {
        (void)eEye;
        // Official Hmd.dll display object (slot 5) reports +-1.0; the NOLO wrapper only logs it.
        *pfLeft = -1.0f; *pfRight = 1.0f;
        *pfTop = -1.0f;  *pfBottom = 1.0f;
    }
    vr::DistortionCoordinates_t ComputeDistortion(vr::EVREye eEye, float fU, float fV) override {
        // Port of official Hmd.dll ComputeDistortion (HWVR::HallidayDistortMesh defaults):
        //   left eye:  samples G(1-v), G(u)     right eye: G(v), G(1-u)
        //   q = (0.0384*t - 0.0192) / d,  r2 = qx^2+qy^2
        //   f = k0 + k1 r2 + k2 r2^2 + ... + k5 r2^5,  out = 0.5 + 0.5 * f*q/scale
        static const float k0 = 0.9989f, k1 = 0.3699f, k2 = -0.4853f, k3 = 2.306f, k4 = -3.277f, k5 = 1.604f;
        static const float kScale = 1.5165f;
        static const float kPanelW = 0.0384f, kPanelHalf = 0.0192f;
        static const float kD[3] = { 0.01807f, 0.01800f, 0.01787f }; // R, G, B
        fU = fU < -1.0f ? -1.0f : (fU > 1.0f ? 1.0f : fU);
        fV = fV < -1.0f ? -1.0f : (fV > 1.0f ? 1.0f : fV);
        float ox = (eEye == vr::Eye_Left) ? (1.0f - fV) : fV;
        float oy = (eEye == vr::Eye_Left) ? fU : (1.0f - fU);
        float out[3][2];
        for (int ch = 0; ch < 3; ++ch) {
            float d = kD[ch];
            float qx = (kPanelW * ox - kPanelHalf) / d;
            float qy = (kPanelW * oy - kPanelHalf) / d;
            float r2 = qx * qx + qy * qy;
            float ff = k0 + r2 * (k1 + r2 * (k2 + r2 * (k3 + r2 * (k4 + r2 * k5))));
            out[ch][0] = 0.5f + 0.5f * ff * qx / kScale;
            out[ch][1] = 0.5f + 0.5f * ff * qy / kScale;
        }
        vr::DistortionCoordinates_t c{};
        c.rfRed[0] = out[0][0];   c.rfRed[1] = out[0][1];
        c.rfGreen[0] = out[1][0]; c.rfGreen[1] = out[1][1];
        c.rfBlue[0] = out[2][0];  c.rfBlue[1] = out[2][1];
        return c;
    }
    bool ComputeInverseDistortion(vr::HmdVector2_t *pResult, vr::EVREye eEye, uint32_t unChannel, float fU, float fV) override {
        (void)pResult; (void)eEye; (void)unChannel; (void)fU; (void)fV;
        return false;
    }

private:
    MonitorRect rect_;
};


// ---------------------------------------------------------------- direct mode
// Own IVRDriverDirectModeComponent: the compositor renders into the shared
// textures we hand out and calls Present; we copy the two eye images into a
// swap chain window covering the glasses panel and present it. No NVAPI
// direct mode, no HwVRGlassLite, no assistant display helpers.
class CVrGlassDirectMode : public vr::IVRDriverDirectModeComponent {
public:
    CVrGlassDirectMode() { EnsureInit(); }

    bool EnsureInit() {
        if (hwnd_ && IsWindow(hwnd_) && dev_ && ctx_ && swap_ && bb_ && rtv_ && vs_ && psL_ && psR_ && samp_) return true;
        if (swap_) { swap_->Release(); swap_ = nullptr; }
        if (bb_) { bb_->Release(); bb_ = nullptr; }
        if (rtv_) { rtv_->Release(); rtv_ = nullptr; }
        if (samp_) { samp_->Release(); samp_ = nullptr; }
        if (vs_) { vs_->Release(); vs_ = nullptr; }
        if (psL_) { psL_->Release(); psL_ = nullptr; } if (psR_) { psR_->Release(); psR_ = nullptr; }
        if (ctx_) { ctx_->Release(); ctx_ = nullptr; }
        if (dev_) { dev_->Release(); dev_ = nullptr; }
        if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
        hwnd_ = nullptr;
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"VrGlassDirectModeWnd";
        RegisterClassExW(&wc);
        D3D_FEATURE_LEVEL fl{};
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                     D3D11_SDK_VERSION, &dev_, &fl, &ctx_))) {
            DLog("vrglass: DirectMode D3D11CreateDevice failed");
            return false;
        }
        int x = g_glass_rect.x, y = g_glass_rect.y;
        hwnd_ = CreateWindowExW(0, L"VrGlassDirectModeWnd", L"vrglass", WS_POPUP,
                                x, y, (int)kPanelWidth, (int)kPanelHeight,
                                nullptr, nullptr, wc.hInstance, nullptr);
        if (!hwnd_) { DLog("vrglass: DirectMode CreateWindow failed %lu", GetLastError()); return false; }
        ShowWindow(hwnd_, SW_SHOWNA);
        IDXGIDevice *dxdev = nullptr;
        IDXGIAdapter *adapter = nullptr;
        IDXGIFactory2 *fac = nullptr;
        if (SUCCEEDED(dev_->QueryInterface(__uuidof(IDXGIDevice), (void **)&dxdev)) &&
            SUCCEEDED(dxdev->GetAdapter(&adapter)) &&
            SUCCEEDED(adapter->GetParent(__uuidof(IDXGIFactory2), (void **)&fac))) {
            DXGI_SWAP_CHAIN_DESC1 sd{};
            sd.Width = kPanelWidth; sd.Height = kPanelHeight;
            sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            sd.SampleDesc.Count = 1;
            sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.BufferCount = 2;
            sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            HRESULT hr = fac->CreateSwapChainForHwnd(dev_, hwnd_, &sd, nullptr, nullptr, &swap_);
            if (SUCCEEDED(hr)) {
                swap_->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&bb_);
                D3D11_RENDER_TARGET_VIEW_DESC rd{};
                rd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
                dev_->CreateRenderTargetView(bb_, &rd, &rtv_);
                D3D11_SAMPLER_DESC sdsc{};
                sdsc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
                sdsc.AddressU = sdsc.AddressV = sdsc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
                dev_->CreateSamplerState(&sdsc, &samp_);
                const char *hlsl = "struct O{float4 p:SV_POSITION;float2 uv:TEXCOORD;}; O VS(uint id:SV_VertexID){O o;o.uv=float2((id<<1)&2,id&2);o.p=float4(o.uv.x*2-1,1-o.uv.y*2,0,1);return o;}";
                const char *psL = "struct O{float4 p:SV_POSITION;float2 uv:TEXCOORD;}; Texture2D tx:register(t0); SamplerState sm:register(s0); static const float dd[3]={0.01807,0.01800,0.01787}; float4 PS(O i):SV_Target{float2 uv=i.uv; uv=float2(1.0-uv.y,uv.x); float ox=1.0-uv.y; float oy=uv.x; float4 c=0; for(int k=0;k<3;k++){ float d=dd[k]; float qx=(0.0384*ox-0.0192)/d; float qy=(0.0384*oy-0.0192)/d; float r2=qx*qx+qy*qy; float ff=0.9989+r2*(0.3699+r2*(-0.4853+r2*(2.306+r2*(-3.277+r2*1.604)))); float2 t=float2(0.5+0.5*ff*qx/1.5165,0.5+0.5*ff*qy/1.5165); float4 s=tx.Sample(sm,t); float ch=(k==0)?s.r:((k==1)?s.g:s.b); if(k==0)c.r=ch; else if(k==1)c.g=ch; else c.b=ch; } c.a=1.0; c.rgb=pow(max(c.rgb,0.0),0.4545); return c; }";
                const char *psR = "struct O{float4 p:SV_POSITION;float2 uv:TEXCOORD;}; Texture2D tx:register(t0); SamplerState sm:register(s0); static const float dd[3]={0.01807,0.01800,0.01787}; float4 PS(O i):SV_Target{float2 uv=i.uv; uv=float2(uv.y,1.0-uv.x); float ox=uv.y; float oy=1.0-uv.x; float4 c=0; for(int k=0;k<3;k++){ float d=dd[k]; float qx=(0.0384*ox-0.0192)/d; float qy=(0.0384*oy-0.0192)/d; float r2=qx*qx+qy*qy; float ff=0.9989+r2*(0.3699+r2*(-0.4853+r2*(2.306+r2*(-3.277+r2*1.604)))); float2 t=float2(0.5+0.5*ff*qx/1.5165,0.5+0.5*ff*qy/1.5165); float4 s=tx.Sample(sm,t); float ch=(k==0)?s.r:((k==1)?s.g:s.b); if(k==0)c.r=ch; else if(k==1)c.g=ch; else c.b=ch; } c.a=1.0; c.rgb=pow(max(c.rgb,0.0),0.4545); return c; }";
                ID3DBlob *vsb = nullptr, *psb = nullptr, *err = nullptr;
                if (SUCCEEDED(D3DCompile(hlsl, strlen(hlsl), nullptr, nullptr, nullptr, "VS", "vs_5_0", 0, 0, &vsb, &err)))
                    dev_->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_);
                if (SUCCEEDED(D3DCompile(psL, strlen(psL), nullptr, nullptr, nullptr, "PS", "ps_5_0", 0, 0, &psb, &err)))
                    dev_->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &psL_);
                if (SUCCEEDED(D3DCompile(psR, strlen(psR), nullptr, nullptr, nullptr, "PS", "ps_5_0", 0, 0, &psb, &err)))
                    dev_->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &psR_);
                if (err) { DLog("vrglass: DirectMode shader err: %s", (const char *)err->GetBufferPointer()); }
                if (vsb) vsb->Release();
                if (psb) psb->Release();
                if (err) err->Release();
                DLog("vrglass: DirectMode ready (%dx%d)", (int)kPanelWidth, (int)kPanelHeight);
            } else {
                DLog("vrglass: DirectMode CreateSwapChainForHwnd failed %08lx", (unsigned long)hr);
            }
        }
        if (fac) fac->Release();
        if (adapter) adapter->Release();
        if (dxdev) dxdev->Release();
        return hwnd_ && dev_ && ctx_ && swap_ && bb_ && rtv_ && vs_ && psL_ && psR_ && samp_;
    }
    ~CVrGlassDirectMode() { DestroyAll(); }

    void CreateSwapTextureSet(uint32_t, const SwapTextureSetDesc_t *d, SwapTextureSet_t *pOut) override {
        if (!d || !pOut) return;
        if (!EnsureInit()) return;
        for (int i = 0; i < 3; i++) pOut->rSharedTextureHandles[i] = INVALID_SHARED_TEXTURE_HANDLE;
        pOut->unTextureFlags = 0;
        eye_fmt_ = d->nFormat;
        for (int i = 0; i < 3; i++) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = d->nWidth; td.Height = d->nHeight; td.MipLevels = 1; td.ArraySize = 1;
            td.Format = (DXGI_FORMAT)d->nFormat;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
            ID3D11Texture2D *tex = nullptr;
            HRESULT hr = dev_->CreateTexture2D(&td, nullptr, &tex);
            if (FAILED(hr)) { DLog("vrglass: DirectMode CreateTexture2D failed %08lx", (unsigned long)hr); continue; }
            IDXGIResource *res = nullptr;
            HANDLE sh = nullptr;
            if (SUCCEEDED(tex->QueryInterface(__uuidof(IDXGIResource), (void **)&res))) {
                res->GetSharedHandle(&sh);
                res->Release();
            }
            pOut->rSharedTextureHandles[i] = (vr::SharedTextureHandle_t)(uintptr_t)sh;
            SetInfo si{};
            si.h[0] = si.h[1] = si.h[2] = pOut->rSharedTextureHandles[i];
            si.tex = tex;
            sets_.push_back(si);
            if (i == 0) { pOut->rSharedTextureHandles[1] = pOut->rSharedTextureHandles[0]; pOut->rSharedTextureHandles[2] = pOut->rSharedTextureHandles[0]; break; }
        }
        DLog("vrglass: DirectMode swap set %ux%u fmt=%u handles=%llu", d->nWidth, d->nHeight, d->nFormat, (unsigned long long)pOut->rSharedTextureHandles[0]);
    }
    void DestroySwapTextureSet(vr::SharedTextureHandle_t h) override {
        for (size_t i = 0; i < sets_.size(); i++) {
            if (sets_[i].h[0] == h) {
                if (sets_[i].tex) sets_[i].tex->Release();
                sets_.erase(sets_.begin() + i);
                return;
            }
        }
    }
    void DestroyAllSwapTextureSets(uint32_t) override { DestroyAll(); }
    void GetNextSwapTextureSetIndex(vr::SharedTextureHandle_t handles[2], uint32_t (*pIdx)[2]) override {
        (void)handles;
        if (pIdx) { (*pIdx)[0] = 0; (*pIdx)[1] = 0; }
    }
    void SubmitLayer(const SubmitLayerPerEye_t (&perEye)[2]) override {
        frame_h_[0] = perEye[0].hTexture;
        frame_h_[1] = perEye[1].hTexture;
        frame_ok_ = (frame_h_[0] != 0 && frame_h_[1] != 0);
    }
    void Present(vr::SharedTextureHandle_t) override {
        if (!EnsureInit()) return;
        if (!frame_ok_) return;
        for (int e = 0; e < 2; e++) {
            ID3D11Texture2D *tex = nullptr;
            if (FAILED(dev_->OpenSharedResource((HANDLE)(uintptr_t)frame_h_[e], __uuidof(ID3D11Texture2D), (void **)&tex)) || !tex) continue;
            ID3D11ShaderResourceView *srv = nullptr;
            DXGI_FORMAT sfmt = (DXGI_FORMAT)eye_fmt_;
            if (SUCCEEDED(dev_->CreateShaderResourceView(tex, nullptr, &srv)) && srv) {
                D3D11_VIEWPORT vp{};
                vp.TopLeftX = (float)(e ? kEyeWidth : 0);
                vp.Width = (float)kEyeWidth;
                vp.Height = (float)kEyeHeight;
                vp.MaxDepth = 1.0f;
                ctx_->RSSetViewports(1, &vp);
                ctx_->OMSetRenderTargets(1, &rtv_, nullptr);
                ctx_->IASetInputLayout(nullptr);
                ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                ctx_->VSSetShader(vs_, nullptr, 0);
                ctx_->PSSetShader(e ? psR_ : psL_, nullptr, 0);
                ctx_->PSSetShaderResources(0, 1, &srv);
                ctx_->PSSetSamplers(0, 1, &samp_);
                ctx_->Draw(3, 0);
                ID3D11ShaderResourceView *nullsrv = nullptr;
                ctx_->PSSetShaderResources(0, 1, &nullsrv);
                srv->Release();
            }
            tex->Release();
        }
        HRESULT phr = swap_->Present(1, 0);
    }
    void PostPresent(const Throttling_t *) override {}
    void GetFrameTiming(vr::DriverDirectMode_FrameTiming *t) override {
        if (t) t->m_nReprojectionFlags = 0;
    }

private:
    struct SetInfo { vr::SharedTextureHandle_t h[3]{}; ID3D11Texture2D *tex = nullptr; };
    void DestroyAll() {
        for (auto &s : sets_) if (s.tex) s.tex->Release();
        sets_.clear();
    }
    ID3D11Device *dev_ = nullptr;
    ID3D11DeviceContext *ctx_ = nullptr;
    IDXGISwapChain1 *swap_ = nullptr;
    ID3D11Texture2D *bb_ = nullptr;
    HWND hwnd_ = nullptr;
    std::vector<SetInfo> sets_;
    vr::SharedTextureHandle_t frame_h_[2] = {};
    bool frame_ok_ = false;
    ID3D11VertexShader *vs_ = nullptr;
    ID3D11PixelShader *psL_ = nullptr;
    ID3D11PixelShader *psR_ = nullptr;
    ID3D11SamplerState *samp_ = nullptr;
    ID3D11RenderTargetView *rtv_ = nullptr;
    uint32_t eye_fmt_ = 0;
};
// ---------------------------------------------------------------- device

class CVrGlassDevice : public vr::ITrackedDeviceServerDriver {
public:
    CVrGlassDevice() { is_active_ = false; device_index_ = vr::k_unTrackedDeviceIndexInvalid; }
    ~CVrGlassDevice() { StopThread(); }

    vr::EVRInitError Activate(uint32_t unObjectId) override;
    void Deactivate() override;
    void EnterStandby() override {}
    void DebugRequest(const char *, char *pchResponseBuffer, uint32_t unResponseBufferSize) override {
        if (unResponseBufferSize >= 1) pchResponseBuffer[0] = 0;
    }
    void *GetComponent(const char *pchComponentNameAndVersion) override {
        void *ret = nullptr;
        if (strncmp(pchComponentNameAndVersion, "IVRDisplayComponent_", 20) == 0)
            ret = display_.get();
        else if (strncmp(pchComponentNameAndVersion, "IVRDriverDirectModeComponent_", 29) == 0)
            ret = dm_.get();
        // DirectMode component is dm_ (our own swap-chain present path).
        return ret;
    }
    vr::DriverPose_t GetPose() override { return current_pose_; }

private:
    void StartThread();
    void StopThread();
    void PoseThread();

    std::unique_ptr<CVrGlassDisplay> display_;
    std::unique_ptr<CVrGlassDirectMode> dm_;
    vr::VRInputComponentHandle_t proximity_handle_ = vr::k_ulInvalidInputComponentHandle;
    std::thread pose_thread_;
    std::atomic<bool> is_active_;
    std::atomic<uint32_t> device_index_;
    HeadFusion fusion_;
    vr::DriverPose_t current_pose_{};
};

void CVrGlassDevice::StartThread() {
    is_active_ = true;
    pose_thread_ = std::thread(&CVrGlassDevice::PoseThread, this);
}

void CVrGlassDevice::StopThread() {
    if (is_active_.exchange(false)) {
        if (pose_thread_.joinable()) pose_thread_.join();
    }
}

void CVrGlassDevice::PoseThread() {
    LARGE_INTEGER freq, last;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&last);

    HeadFusion fus;
    fus.Init();

    while (is_active_) {
        {
            static ULONGLONG s_cs_last = 0;
            ULONGLONG ncs = GetTickCount64();
            if (ncs - s_cs_last >= 500) {
                s_cs_last = ncs;
                HMODULE cm = GetModuleHandleW(L"ControllerStatus.dll");
                if (cm) {
                    typedef void *(*PFN_GS)();
                    PFN_GS gs = (PFN_GS)(void *)GetProcAddress(cm, "GetShareData");
                    if (gs) {
                        unsigned char *p = (unsigned char *)gs();
                        if (p) {
                            static unsigned char *s_prev = nullptr; static bool s_have = false;
                            if (!s_prev) s_prev = (unsigned char *)malloc(4096);
                            unsigned long h = 2166136261u; int first = -1;
                            for (int k = 0; k < 4096; k++) { h ^= p[k]; h *= 16777619u; if (s_have && first < 0 && p[k] != s_prev[k]) first = k; }
                            if (!s_have || first >= 0) {
                                memcpy(s_prev, p, 4096); s_have = true;
                            }
                        }
                    }
                }
            }
        }
        float buf[64];
        memset(buf, 0, sizeof(buf));
        bool have = false;
        if (g_hmd_get_raw) {
            g_hmd_get_raw(buf);
            float n = sqrtf(buf[0] * buf[0] + buf[1] * buf[1] + buf[2] * buf[2]);
            // Accept any plausible gravity magnitude: fast head motion adds linear
            // acceleration and briefly pushes the norm past the old 5..20 window,
            // which used to invalidate the pose and make SteamVR snap to its identity
            // pose (height 0, pitch 0) for a frame.
            have = (n > 1.0f && n < 60.0f);
        }

        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        float dt = (float)((double)(now.QuadPart - last.QuadPart) / (double)freq.QuadPart);
        last = now;

        // Hold the pose valid for 0.3 s after a good sample so a single bad/garbled
        // accel sample never flips the HMD pose invalid (SteamVR then snaps to its
        // identity pose: height 0, pitch 0, yaw 0).
        static LARGE_INTEGER last_good = {};
        if (have) last_good = now;
        bool pose_valid = fus.inited && (have || (last_good.QuadPart != 0 &&
                            (double)(now.QuadPart - last_good.QuadPart) < (double)freq.QuadPart * 0.3));

        if (have && dt > 0.0f && dt < 0.5f) {
            // Hmd.dll raw accel is specific force (points UP at rest, +Y_s when worn),
            // while HeadFusion expects a "down" vector and negates it, so pass -acc.
            // Raw gyro is consistent with the accel frame (checked on recordings: the
            // roll prediction error is ~1 deg with the raw Z vs ~45 deg flipped), so
            // flip nothing here.
            float acc[3] = { -buf[0], -buf[1], -buf[2] };
            float gyro[3] = { buf[3], buf[4], buf[5] };
            fus.Update(acc, gyro, dt);
        }

        vr::DriverPose_t pose = {};
        pose.qWorldFromDriverRotation.w = 1.0;
        pose.qDriverFromHeadRotation.w = 1.0;
        // ---- 6DoF head pose from the Huawei visual module (VR6DOF slam client) ----
        // A 3DoF fallback stays active when the kit is absent or init failed.
        bool from6 = false;
        float rqw = 1.0f, rqx = 0.0f, rqy = 0.0f, rqz = 0.0f;
        float sp[3] = { 0.0f, 0.0f, 0.0f };
        if (g_use_6dof.load() && g_sixdof_ok && g_slam_get_pose && g_slam_client) {
            static int s6_tick = 0;
            static float lq[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
            static float lp[3] = { 0.0f, 0.0f, 0.0f };
            static bool lok = false;
            if ((s6_tick++ & 7) == 0) {
                unsigned char sb[0x400];
                memset(sb, 0, sizeof(sb));
                void *sret = g_slam_get_pose(g_slam_client, sb, (void *)0xE4, (void *)0);
                { float *ob = (float *)sb;
                  float tr = ob[0xC0/4], gr = ob[0xC4/4], tl = ob[0x50/4], gl = ob[0x54/4];
                  tr = tr < 0 ? 0 : (tr > 1 ? 1 : tr); gr = gr < 0 ? 0 : (gr > 1 ? 1 : gr);
                  tl = tl < 0 ? 0 : (tl > 1 ? 1 : tl); gl = gl < 0 ? 0 : (gl > 1 ? 1 : gl);
                  g_hid[0].trig_v.store(tr); g_hid[0].grip_v.store(gr); g_hid[0].trig.store(tr > 0.5f); g_hid[0].grip.store(gr > 0.5f);
                  g_hid[1].trig_v.store(tl); g_hid[1].grip_v.store(gl); g_hid[1].trig.store(tl > 0.5f); g_hid[1].grip.store(gl > 0.5f); }
                if (sret) { for (int c = 0; c < 2; c++) { const unsigned char *blk = (const unsigned char *)sret + (c == 0 ? 0xB4 : 0x44); float cq[4], cp[3]; memcpy(cq, blk + 0x18, 16); memcpy(cp, blk + 0x28, 12); float cn = sqrtf(cq[0]*cq[0] + cq[1]*cq[1] + cq[2]*cq[2] + cq[3]*cq[3]); bool cok = cn > 0.9f && cn < 1.1f && fabsf(cp[0]) < 50.0f && fabsf(cp[1]) < 50.0f && fabsf(cp[2]) < 50.0f && (fabsf(cq[0]) + fabsf(cq[1]) + fabsf(cq[2]) > 1e-3f || fabsf(cp[0]) + fabsf(cp[1]) + fabsf(cp[2]) > 1e-3f); g_slam_ctrl_valid[c].store(cok); if (cok) { for (int k = 0; k < 4; k++) g_slam_ctrl_q[c][k].store(cq[k]); for (int k = 0; k < 3; k++) g_slam_ctrl_p[c][k].store(cp[k]); } } }
                float *sf = (float *)sb;
                float qx = sf[6], qy = sf[7], qz = sf[8], qw = sf[9];
                float n = sqrtf(qx * qx + qy * qy + qz * qz + qw * qw);
                if (n > 0.9f && n < 1.1f && fabsf(sf[10]) < 100.0f && fabsf(sf[11]) < 100.0f && fabsf(sf[12]) < 100.0f) {
                    lq[0] = qw / n; lq[1] = qx / n; lq[2] = qy / n; lq[3] = qz / n;
                    lp[0] = sf[10]; lp[1] = sf[11]; lp[2] = sf[12];
                    lok = true;
                } else {
                    lok = false;
                }
            }
            if (lok) {
                rqw = lq[0]; rqx = lq[1]; rqy = lq[2]; rqz = lq[3];
                sp[0] = lp[0]; sp[1] = lp[1]; sp[2] = lp[2];
                from6 = true;
            }
        }
        float fw, fx, fy, fz;
        if (from6) {
            fw = rqw; fx = rqx; fy = rqy; fz = rqz;
            pose_valid = true;
            // SLAM origin is arbitrary: record it once so the head starts at (0, eye_height, 0).
            if (!g_slam_origin_valid) {
                g_slam_origin[0] = sp[0]; g_slam_origin[1] = sp[1]; g_slam_origin[2] = sp[2];
                g_world_origin_x = 0.0f; g_world_origin_z = 0.0f;
                g_slam_origin_valid = true;
                DLog("vrglass: 6DoF slam origin (%.3f %.3f %.3f)", sp[0], sp[1], sp[2]);
            }
        } else {
            // Sensor accel frame and OpenVR HMD frame coincide (worn-static accel +Y_s is
            // the physical up, nod axis = +X_s, right = +X_s, back = +Z_s): no mount rotation.
            // Hmd.dll raw accel is specific force (points UP at rest, +Y_s when worn),
            // while HeadFusion expects a "down" vector and negates it, so pass -acc.
            fw = fus.qw; fx = fus.qx; fy = fus.qy; fz = fus.qz;
            float n = sqrtf(fw * fw + fx * fx + fy * fy + fz * fz);
            if (n > 1e-6f) { fw /= n; fx /= n; fy /= n; fz /= n; }
        }
        // Driver-side recenter (shared by 3DoF and 6DoF): align the current gaze
        // (yaw + pitch) to -Z, so the SteamVR screen/screen target ends up straight ahead.
        if (g_recenter_req.exchange(false)) {
            float fwdx = -(2.0f * (fx * fz + fw * fy));
            float fwdy = -(2.0f * (fy * fz - fw * fx));
            float fwdz = -(1.0f - 2.0f * (fx * fx + fy * fy));
            float yawh = atan2f(-fwdx, -fwdz);
            float pit = asinf(fwdy > 1.0f ? 1.0f : (fwdy < -1.0f ? -1.0f : fwdy));
            if (from6 && g_slam_origin_valid) {
                // Keep the world position continuous while the horizontal frame turns.
                float ody = g_yaw_offset.load();
                float dx = sp[0] - g_slam_origin[0], dz = sp[2] - g_slam_origin[2];
                float c = cosf(ody), s = sinf(ody);
                float wx = g_world_origin_x + dx * c + dz * s;
                float wz = g_world_origin_z - dx * s + dz * c;
                g_world_origin_x = wx; g_world_origin_z = wz;
                g_slam_origin[0] = sp[0]; g_slam_origin[2] = sp[2];
            }
            g_yaw_offset.store(-yawh);
            g_pitch_offset.store(-pit);
            DLog("vrglass: recenter offset yaw=%.1f pitch=%.1f deg", -yawh * 57.29578f, -pit * 57.29578f);
        }
        float oy = g_yaw_offset.load();
        float op = g_pitch_offset.load();
        if (fabsf(oy) > 1e-7f || fabsf(op) > 1e-7f) {
            float cy = cosf(oy * 0.5f), sy = sinf(oy * 0.5f);
            float cx = cosf(op * 0.5f), sx = sinf(op * 0.5f);
            float aw = cx * cy, ax = sx * cy, ay = cx * sy, az = sx * sy;
            float rw = aw * fw - ax * fx - ay * fy - az * fz;
            float rx = aw * fx + ax * fw + ay * fz - az * fy;
            float ry = aw * fy - ax * fz + ay * fw + az * fx;
            float rz = aw * fz + ax * fy - ay * fx + az * fw;
            fw = rw; fx = rx; fy = ry; fz = rz;
        }
        g_hmd_qw.store(fw); g_hmd_qx.store(fx); g_hmd_qy.store(fy); g_hmd_qz.store(fz);
        pose.qRotation.w = fw;
        pose.qRotation.x = fx;
        pose.qRotation.y = fy;
        pose.qRotation.z = fz;
        if (from6) {
            // Same yaw rotation as the orientation above; height = eye height + SLAM delta.
            float dx = sp[0] - g_slam_origin[0];
            float dz = sp[2] - g_slam_origin[2];
            float c = cosf(oy), s = sinf(oy);
            pose.vecPosition[0] = g_world_origin_x + dx * c + dz * s;
            pose.vecPosition[1] = g_eye_height.load() + (sp[1] - g_slam_origin[1]);
            pose.vecPosition[2] = g_world_origin_z - dx * s + dz * c;
        } else {
            // 3DoF head: report a normal standing eye height so SteamVR puts the
            // dashboard / playspace at eye level instead of "above the head".
            // Adjustable with F10/F11 and persisted in vrglass.ini next to the DLL.
            pose.vecPosition[0] = 0.0;
            pose.vecPosition[1] = g_eye_height.load();
            pose.vecPosition[2] = 0.0;
        }
        pose.poseIsValid = pose_valid;
        pose.deviceIsConnected = true;
        pose.result = pose.poseIsValid ? vr::TrackingResult_Running_OK : vr::TrackingResult_Uninitialized;
        pose.shouldApplyHeadModel = false;
        pose.willDriftInYaw = true;

        current_pose_ = pose;

        uint32_t idx = device_index_.load();
        if (idx != vr::k_unTrackedDeviceIndexInvalid && vr::VRServerDriverHost()) {
            vr::VRServerDriverHost()->TrackedDevicePoseUpdated(idx, pose, sizeof(pose));
        }
        // Keep the "worn" state asserted so SteamVR does not drop into standby.
        static int s_prox_tick = 0;
        if ((++s_prox_tick % 50) == 0 && vr::VRDriverInput()) {
            if (proximity_handle_ != vr::k_ulInvalidInputComponentHandle) vr::VRDriverInput()->UpdateBooleanComponent(proximity_handle_, true, 0.0);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

vr::EVRInitError CVrGlassDevice::Activate(uint32_t unObjectId) {
    device_index_ = unObjectId;

    MonitorRect rect = DetectMonitor();
    g_glass_rect = rect;
    display_.reset(new CVrGlassDisplay(rect));
    dm_.reset(new CVrGlassDirectMode());
    DLog("vrglass: display window %dx%d at (%d,%d) found=%d", rect.w, rect.h, rect.x, rect.y, (int)g_glass_rect_ready);

    vr::PropertyContainerHandle_t container = vr::VRProperties()->TrackedDeviceToPropertyContainer(unObjectId);
    vr::VRProperties()->SetStringProperty(container, vr::Prop_TrackingSystemName_String, "huawei_vrglass");
    vr::VRProperties()->SetStringProperty(container, vr::Prop_ModelNumber_String, "HUAWEI VR Glass CV10");
    vr::VRProperties()->SetStringProperty(container, vr::Prop_SerialNumber_String, "CV10-0001");
    vr::VRProperties()->SetStringProperty(container, vr::Prop_ManufacturerName_String, "HUAWEI");
    vr::VRProperties()->SetStringProperty(container, vr::Prop_HardwareRevision_String, "CV10AC10.0.1.357");
    vr::VRProperties()->SetFloatProperty(container, vr::Prop_DisplayFrequency_Float, 90.0f);
    vr::VRProperties()->SetFloatProperty(container, vr::Prop_UserIpdMeters_Float, 0.0635f);
    vr::VRProperties()->SetFloatProperty(container, vr::Prop_UserHeadToEyeDepthMeters_Float, 0.0f);
    vr::VRProperties()->SetFloatProperty(container, vr::Prop_SecondsFromVsyncToPhotons_Float, 0.01111111f);
    vr::VRProperties()->SetBoolProperty(container, vr::Prop_IsOnDesktop_Bool, false);
    vr::VRProperties()->SetBoolProperty(container, vr::Prop_HasDriverDirectModeComponent_Bool, true);
    vr::VRProperties()->SetBoolProperty(container, vr::Prop_DriverDirectModeSendsVsyncEvents_Bool, true);
    vr::VRProperties()->SetBoolProperty(container, vr::Prop_DisplayDebugMode_Bool, true);
    vr::VRProperties()->SetBoolProperty(container, vr::Prop_ContainsProximitySensor_Bool, true);
    vr::VRProperties()->SetBoolProperty(container, vr::Prop_WillDriftInYaw_Bool, true);
    if (vr::VRDriverInput()) {
            vr::IVRDriverInput *in = vr::VRDriverInput();
        vr::EVRInputError err = vr::VRDriverInput()->CreateBooleanComponent(container, "/proximity", &proximity_handle_);
        if (err == vr::VRInputError_None && proximity_handle_ != vr::k_ulInvalidInputComponentHandle) {
            vr::VRDriverInput()->UpdateBooleanComponent(proximity_handle_, true, 0.0);
            DLog("vrglass: proximity component created, state=true");
        } else {
            DLog("vrglass: CreateBooleanComponent(proximity) failed err=%d", (int)err);
        }
        DLog("vrglass: proximity component err=%d handle=%llu", (int)err, (unsigned long long)proximity_handle_);
    }

    InitHmdLib();
    StartThread();
    DLog("vrglass: HMD activated (object id %u)", unObjectId);
    return vr::VRInitError_None;
}

void CVrGlassDevice::Deactivate() {
    StopThread();
    device_index_ = vr::k_unTrackedDeviceIndexInvalid;
    DLog("vrglass: HMD deactivated");
}

static std::atomic<int> g_active_hand{ 0 };     // 0 = right hand, 1 = left hand (mouse controls it)
static std::atomic<float> g_ctrl_yaw[2] = { 0.0f, 0.0f };    // per hand, degrees relative to the head
static std::atomic<float> g_ctrl_pitch[2] = { 0.0f, 0.0f };
static std::atomic<float> g_pos_x[2] = { 0.0f, 0.0f };       // per hand mouse offsets (metres)
static std::atomic<float> g_pos_y[2] = { 0.0f, 0.0f };
// ---------------------------------------------------------------- virtual controller (mouse)

// One right-hand "vive_controller" driven by the mouse.  The pose is static
// (to the user's right); mouse buttons drive trigger / grip / menu / system,
// the mouse position drives the trackpad.  Lets OpenXR games that require VR
// controllers work on our keyboard/gamepad-only setup.
class CVrGlassController : public vr::ITrackedDeviceServerDriver {
public:
    static LRESULT CALLBACK RawWndProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
        if (msg == WM_INPUT) {
            RAWINPUT ri;
            UINT sz = sizeof(ri);
            if (GetRawInputData((HRAWINPUT)l, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) == sz) {
                if (ri.header.dwType == RIM_TYPEMOUSE && (ri.data.mouse.usButtonFlags & RI_MOUSE_WHEEL)) {
                    auto *self = (CVrGlassController*)GetWindowLongPtrW(h, GWLP_USERDATA);
                    if (self) self->wheel_delta_.fetch_add((int)(short)ri.data.mouse.usButtonData);
                }
            }
        }
        return DefWindowProcW(h, msg, w, l);
    }    CVrGlassController(vr::ETrackedControllerRole role, float side, const char *serial, int type)
        : role_(role), side_(side), serial_(serial), type_(type) {}
    vr::EVRInitError Activate(uint32_t unObjectId) override {
        device_index_ = unObjectId;
        vr::PropertyContainerHandle_t c = vr::VRProperties()->TrackedDeviceToPropertyContainer(unObjectId);
        g_haptic_container[side_ > 0.0f ? 0 : 1].store((uint64_t)c);
        vr::VRProperties()->SetStringProperty(c, vr::Prop_TrackingSystemName_String, "huawei_vrglass");
        vr::VRProperties()->SetStringProperty(c, vr::Prop_ModelNumber_String, "VR Glass Virtual Controller");
        vr::VRProperties()->SetStringProperty(c, vr::Prop_SerialNumber_String, serial_);
        vr::VRProperties()->SetStringProperty(c, vr::Prop_ManufacturerName_String, "vrglass");
        const bool is_touch = type_ == 1;
        vr::VRProperties()->SetStringProperty(c, vr::Prop_ControllerType_String, is_touch ? "oculus_touch" : "vive_controller");
        vr::VRProperties()->SetStringProperty(c, vr::Prop_RenderModelName_String, is_touch ? (side_ > 0.0f ? "huawei_controller_right" : "huawei_controller_left") : "vr_controller_vive_1_5");
        vr::VRProperties()->SetStringProperty(c, vr::Prop_InputProfilePath_String, is_touch ? "{vrglass}/input/oculus_touch_profile.json" : "{vrglass}/input/vive_controller_profile.json");
        vr::VRProperties()->SetInt32Property(c, (vr::ETrackedDeviceProperty)3007, (int32_t)role_); // Prop_ControllerRoleHint_Int32
        vr::VRProperties()->SetBoolProperty(c, vr::Prop_DeviceCanPowerOff_Bool, false);
        vr::VRProperties()->SetBoolProperty(c, vr::Prop_DeviceProvidesBatteryStatus_Bool, false);

        if (vr::VRDriverInput()) {
            vr::IVRDriverInput *in = vr::VRDriverInput();
            in->CreateScalarComponent(c, "/input/trigger/value", &trigger_value_, vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedOneSided);
            in->CreateBooleanComponent(c, "/input/trigger/click", &trigger_click_);
            in->CreateBooleanComponent(c, "/input/trigger/touch", &trigger_touch_);
            in->CreateScalarComponent(c, "/input/grip/value", &grip_value_, vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedOneSided);
            in->CreateBooleanComponent(c, "/input/grip/click", &grip_click_);
            in->CreateBooleanComponent(c, "/input/grip/touch", &grip_touch_);
            in->CreateBooleanComponent(c, "/input/system/click", &system_click_);
            in->CreateHapticComponent(c, "/output/haptic", &haptic_);
            if (is_touch) {
                in->CreateScalarComponent(c, "/input/joystick/x", &trackpad_x_, vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedTwoSided);
                in->CreateScalarComponent(c, "/input/joystick/y", &trackpad_y_, vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedTwoSided);
                in->CreateBooleanComponent(c, "/input/joystick/click", &trackpad_click_);
                in->CreateBooleanComponent(c, "/input/joystick/touch", &trackpad_touch_);
                in->CreateBooleanComponent(c, "/input/menu/click", &menu_click_);
                in->CreateBooleanComponent(c, "/input/thumbrest/touch", &thumbrest_touch_);
                if (side_ > 0.0f) {
                    in->CreateBooleanComponent(c, "/input/a/click", &a_click_);
                    in->CreateBooleanComponent(c, "/input/a/touch", &a_touch_);
                    in->CreateBooleanComponent(c, "/input/b/click", &b_click_);
                    in->CreateBooleanComponent(c, "/input/b/touch", &b_touch_);
                } else {
                    in->CreateBooleanComponent(c, "/input/x/click", &a_click_);
                    in->CreateBooleanComponent(c, "/input/x/touch", &a_touch_);
                    in->CreateBooleanComponent(c, "/input/y/click", &b_click_);
                    in->CreateBooleanComponent(c, "/input/y/touch", &b_touch_);
                }
            } else {
                in->CreateBooleanComponent(c, "/input/application_menu/click", &menu_click_);
                in->CreateBooleanComponent(c, "/input/trackpad/click", &trackpad_click_);
                in->CreateBooleanComponent(c, "/input/trackpad/touch", &trackpad_touch_);
                in->CreateScalarComponent(c, "/input/trackpad/x", &trackpad_x_, vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedTwoSided);
                in->CreateScalarComponent(c, "/input/trackpad/y", &trackpad_y_, vr::VRScalarType_Absolute, vr::VRScalarUnits_NormalizedTwoSided);
            }
        }

        pose_ = {};
        pose_.qWorldFromDriverRotation.w = 1.0;
        pose_.qDriverFromHeadRotation.w = 1.0;
        pose_.qRotation.w = 1.0;
        // to the user's right, chest height, slightly forward (world-fixed)
        pose_.vecPosition[0] = 0.30;
        pose_.vecPosition[1] = 1.00;
        pose_.vecPosition[2] = -0.25;
        pose_.poseIsValid = true;
        pose_.deviceIsConnected = true;
        pose_.result = vr::TrackingResult_Running_OK;

        running_ = true;
        thread_ = std::thread(&CVrGlassController::ThreadProc, this);
        DLog("vrglass: controller activated (object id %u)", unObjectId);
        return vr::VRInitError_None;
    }

    void Deactivate() override {
        running_ = false;
        if (thread_.joinable()) thread_.join();
        device_index_ = vr::k_unTrackedDeviceIndexInvalid;
        DLog("vrglass: controller deactivated");
    }
    void EnterStandby() override {}
    void *GetComponent(const char *) override { return nullptr; }
    void DebugRequest(const char *, char *, uint32_t) override {}
    vr::DriverPose_t GetPose() override { return pose_; }

private:
    uint32_t device_index_ = vr::k_unTrackedDeviceIndexInvalid;
    std::thread thread_;
    std::atomic<bool> running_{ false };
    vr::DriverPose_t pose_{};
    HWND raw_hwnd_ = nullptr;
    float wheel_y_ = 0.0f;
    std::atomic<int> wheel_delta_{ 0 };
    ULONGLONG wheel_time_ = 0;
    vr::ETrackedControllerRole role_ = vr::TrackedControllerRole_RightHand;
    float side_ = 1.0f;
    const char *serial_ = "";
    int type_ = 1;

    vr::VRInputComponentHandle_t trigger_click_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t trigger_value_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t trigger_touch_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t grip_value_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t grip_touch_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t a_click_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t a_touch_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t b_click_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t b_touch_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t thumbrest_touch_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t grip_click_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t menu_click_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t system_click_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t trackpad_click_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t trackpad_touch_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t trackpad_x_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t trackpad_y_ = vr::k_ulInvalidInputComponentHandle;
    vr::VRInputComponentHandle_t haptic_ = vr::k_ulInvalidInputComponentHandle;

    void ThreadProc() {
        static bool s_raw_class = false;
        if (!s_raw_class) {
            WNDCLASSEXW wc = {};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = &CVrGlassController::RawWndProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"VrGlassControllerRaw";
            RegisterClassExW(&wc);
            s_raw_class = true;
        }
        raw_hwnd_ = CreateWindowExW(0, L"VrGlassControllerRaw", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (raw_hwnd_) {
            SetWindowLongPtrW(raw_hwnd_, GWLP_USERDATA, (LONG_PTR)this);
            RAWINPUTDEVICE rid = {};
            rid.usUsagePage = 0x01;
            rid.usUsage = 0x02;
            rid.dwFlags = RIDEV_INPUTSINK;
            rid.hwndTarget = raw_hwnd_;
            RegisterRawInputDevices(&rid, 1, sizeof(rid));
        }
        const bool is_right = side_ > 0.0f;
        const int idx = is_right ? 0 : 1;
        POINT last_pt{};
        bool have_last = false;
        bool prev_t = false, prev_g = false, prev_m = false, prev_s = false, prev_tp = false, prev_tt = false;
        float prev_x = 0.0f, prev_y = 0.0f;
        float prev_tv = 0.0f, prev_gv = 0.0f;
        bool prev_face1 = false, prev_face2 = false;
        ULONGLONG last_tick = GetTickCount64();
        bool prev_f8 = false, prev_f7 = false;
        while (running_) {
            ULONGLONG now = GetTickCount64();
            float dt = (float)(now - last_tick) / 1000.0f;
            last_tick = now;

            // Keyboard (read once, by the right controller's thread):
            //   F8  = switch which hand the mouse controls (right <-> left)
            //   arrows = rotate the active hand relative to the head
            //   F7  = reset that rotation
            if (is_right) {
                bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
                if (f8 && !prev_f8) {
                    int nh = 1 - g_active_hand.load();
                    g_active_hand.store(nh);
                    DLog("vrglass: mouse controls %s controller (F8)", nh == 0 ? "right" : "left");
                }
                prev_f8 = f8;
                bool f7 = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
                if (f7 && !prev_f7) {
                    int ak = g_active_hand.load();
                    g_ctrl_yaw[ak].store(0.0f); g_ctrl_pitch[ak].store(0.0f);
                    DLog("vrglass: controller rotation reset (F7)");
                }
                prev_f7 = f7;
                int ak = g_active_hand.load();
                float yaw = g_ctrl_yaw[ak].load(), pitch = g_ctrl_pitch[ak].load();
                bool ch = false;
                if (GetAsyncKeyState(VK_LEFT) & 0x8000) { yaw += 60.0f * dt; ch = true; }
                if (GetAsyncKeyState(VK_RIGHT) & 0x8000) { yaw -= 60.0f * dt; ch = true; }
                if (GetAsyncKeyState(VK_UP) & 0x8000) { pitch += 60.0f * dt; ch = true; }
                if (GetAsyncKeyState(VK_DOWN) & 0x8000) { pitch -= 60.0f * dt; ch = true; }
                if (ch) {
                    if (yaw > 180.0f) yaw -= 360.0f;
                    if (yaw < -180.0f) yaw += 360.0f;
                    if (pitch > 80.0f) pitch = 80.0f;
                    if (pitch < -80.0f) pitch = -80.0f;
                    g_ctrl_yaw[ak].store(yaw); g_ctrl_pitch[ak].store(pitch);
                }
            }

            const bool active = (g_active_hand.load() == (is_right ? 0 : 1));
            bool t = active && ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
            bool g = active && ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
            bool m = active && ((GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0);
            bool s = active && ((GetAsyncKeyState(VK_F6) & 0x8000) != 0);
            const bool hid = g_hid[idx].valid.load();
            POINT pt; GetCursorPos(&pt);

            float tx = 0.0f, ty = 0.0f;
            bool tt = false, tpc = false;
            {
                MSG msg;
                while (PeekMessageW(&msg, raw_hwnd_, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
                int wd = wheel_delta_.exchange(0);
                if (active && wd != 0) {
                    wheel_y_ += (float)wd / 120.0f * 0.35f;
                    if (wheel_y_ > 1.0f) wheel_y_ = 1.0f;
                    if (wheel_y_ < -1.0f) wheel_y_ = -1.0f;
                    wheel_time_ = GetTickCount64();
                    DLog("vrglass: wheel %d -> trackpad y %.2f", wd, wheel_y_);
                }
                if (!active) { wheel_y_ = 0.0f; }
                tt = wheel_y_ != 0.0f;
                if (tt && GetTickCount64() - wheel_time_ > 250) { wheel_y_ = 0.0f; tt = false; }
                ty = wheel_y_;
            }

            // Relative mouse movement nudges the active hand; switching hands
            // keeps both hands exactly where they were.
            {
                if (have_last && active) {
                    float dx = (float)(pt.x - last_pt.x) * 0.00025f;
                    float dy = (float)(last_pt.y - pt.y) * 0.00025f;
                    float x = g_pos_x[idx].load() + dx;
                    float y = g_pos_y[idx].load() + dy;
                    if (x > 0.50f) x = 0.50f; if (x < -0.50f) x = -0.50f;
                    if (y > 0.35f) y = 0.35f; if (y < -0.35f) y = -0.35f;
                    g_pos_x[idx].store(x); g_pos_y[idx].store(y);
                }
                last_pt = pt;
                have_last = true;
            }
            if (hid) {
                // Real CF20 buttons / sticks from the visual module HID stream.
                t = g_hid[idx].trig.load();
                g = g_hid[idx].grip.load();
                m = g_hid[idx].menu.load();
                s = false;
                tx = g_hid[idx].sx.load();
                ty = g_hid[idx].sy.load();
                tpc = g_hid[idx].stick_click.load();
                tt = tpc || fabsf(tx) > 0.15f || fabsf(ty) > 0.15f;
            }
            if (g_hid_test.load()) {
                // Keyboard self-test: 1/2/3/4 = right trigger/grip/menu/stick, 5/6/7/8 = left; I/K/J/L = right stick, T/G/F/H = left stick
                auto K = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
                if (is_right) {
                    t = K('1'); g = K('2'); m = K('3'); tpc = K('4');
                    tx = (K('L') ? 1.0f : 0.0f) - (K('J') ? 1.0f : 0.0f);
                    ty = (K('I') ? 1.0f : 0.0f) - (K('K') ? 1.0f : 0.0f);
                } else {
                    t = K('5'); g = K('6'); m = K('7'); tpc = K('8');
                    tx = (K('H') ? 1.0f : 0.0f) - (K('F') ? 1.0f : 0.0f);
                    ty = (K('T') ? 1.0f : 0.0f) - (K('G') ? 1.0f : 0.0f);
                }
                tt = tpc || fabsf(tx) > 0.15f || fabsf(ty) > 0.15f;
            }
            vr::IVRDriverInput *in = vr::VRDriverInput();
            if (in) {
                if (type_ == 1) {
                    bool f5 = active && ((GetAsyncKeyState(VK_F5) & 0x8000) != 0);
                    bool face1 = false, face2 = false;
                    if (is_right) {
                        face1 = active && ((GetAsyncKeyState('A') & 0x8000) != 0); // A
                        face2 = active && ((GetAsyncKeyState('B') & 0x8000) != 0); // B
                    } else {
                        face1 = active && ((GetAsyncKeyState('X') & 0x8000) != 0); // X
                        face2 = active && ((GetAsyncKeyState('Y') & 0x8000) != 0); // Y
                    }
                    if (hid) { face1 = g_hid[idx].face1.load(); face2 = g_hid[idx].face2.load(); f5 = tpc; }
                    bool menu_btn = hid ? m : (active && (m || s));
                    bool sys_btn = hid ? m : (active && (m || s));
                    bool joy_touch = hid ? tt : ((ty != 0.0f) || f5);
                    if (t != prev_t) { in->UpdateBooleanComponent(trigger_click_, t, 0.0); in->UpdateBooleanComponent(trigger_touch_, t, 0.0); prev_t = t; }
                    if (g != prev_g) { in->UpdateBooleanComponent(grip_click_, g, 0.0); in->UpdateBooleanComponent(grip_touch_, g, 0.0); prev_g = g; }
                    float tv = hid ? g_hid[idx].trig_v.load() : (t ? 1.0f : 0.0f);
                    float gv = hid ? g_hid[idx].grip_v.load() : (g ? 1.0f : 0.0f);
                    if (tv != prev_tv) { in->UpdateScalarComponent(trigger_value_, tv, 0.0); prev_tv = tv; }
                    if (gv != prev_gv) { in->UpdateScalarComponent(grip_value_, gv, 0.0); prev_gv = gv; }
                    if (menu_btn != prev_m) { in->UpdateBooleanComponent(menu_click_, menu_btn, 0.0); prev_m = menu_btn; }
                    if (sys_btn != prev_s) { in->UpdateBooleanComponent(system_click_, sys_btn, 0.0); prev_s = sys_btn; }
                    if (f5 != prev_tp) { in->UpdateBooleanComponent(trackpad_click_, f5, 0.0); prev_tp = f5; }
                    if (joy_touch != prev_tt) { in->UpdateBooleanComponent(trackpad_touch_, joy_touch, 0.0); prev_tt = joy_touch; }
                    if (tx != prev_x) { in->UpdateScalarComponent(trackpad_x_, tx, 0.0); prev_x = tx; }
                    if (ty != prev_y) { in->UpdateScalarComponent(trackpad_y_, ty, 0.0); prev_y = ty; }
                    if (face1 != prev_face1) { in->UpdateBooleanComponent(a_click_, face1, 0.0); in->UpdateBooleanComponent(a_touch_, face1, 0.0); prev_face1 = face1; }
                    if (face2 != prev_face2) { in->UpdateBooleanComponent(b_click_, face2, 0.0); in->UpdateBooleanComponent(b_touch_, face2, 0.0); prev_face2 = face2; }
                } else {
                    if (t != prev_t) { in->UpdateBooleanComponent(trigger_click_, t, 0.0); in->UpdateScalarComponent(trigger_value_, t ? 1.0f : 0.0f, 0.0); prev_t = t; }
                    if (g != prev_g) { in->UpdateBooleanComponent(grip_click_, g, 0.0); prev_g = g; }
                    if (m != prev_m) { in->UpdateBooleanComponent(menu_click_, m, 0.0); prev_m = m; }
                    if (s != prev_s) { in->UpdateBooleanComponent(system_click_, s, 0.0); prev_s = s; }
                    if (tt != prev_tt) { in->UpdateBooleanComponent(trackpad_touch_, tt, 0.0); prev_tt = tt; }
                    if (tpc != prev_tp) { in->UpdateBooleanComponent(trackpad_click_, tpc, 0.0); prev_tp = tpc; }
                    if (tx != prev_x) { in->UpdateScalarComponent(trackpad_x_, tx, 0.0); prev_x = tx; }
                    if (ty != prev_y) { in->UpdateScalarComponent(trackpad_y_, ty, 0.0); prev_y = ty; }
                }
            }

            // Pose: in front of the head, slightly below eye level, head-locked
            // orientation. The active hand follows the mouse (+-20 cm / +-15 cm);
            // the other stays at its side. Arrow keys add a yaw/pitch offset.
                if (g_slam_ctrl_valid[idx].load()) {
                    float cw = g_slam_ctrl_q[idx][3].load(), cx = g_slam_ctrl_q[idx][0].load(), cy = g_slam_ctrl_q[idx][1].load(), cz = g_slam_ctrl_q[idx][2].load();
                    float oy = g_yaw_offset.load(), op = g_pitch_offset.load();
                    if (fabsf(oy) > 1e-7f || fabsf(op) > 1e-7f) {
                        float cyc = cosf(oy * 0.5f), syc = sinf(oy * 0.5f);
                        float cxc = cosf(op * 0.5f), sxc = sinf(op * 0.5f);
                        float aw = cxc * cyc, ax = sxc * cyc, ay = cxc * syc, az = sxc * syc;
                        float rw = aw * cw - ax * cx - ay * cy - az * cz;
                        float rx = aw * cx + ax * cw + ay * cz - az * cy;
                        float ry = aw * cy - ax * cz + ay * cw + az * cx;
                        float rz = aw * cz + ax * cy - ay * cx + az * cw;
                        cw = rw; cx = rx; cy = ry; cz = rz;
                    }
                    float cp0 = g_slam_ctrl_p[idx][0].load() - g_slam_origin[0];
                    float cp1 = g_slam_ctrl_p[idx][1].load() - g_slam_origin[1];
                    float cp2 = g_slam_ctrl_p[idx][2].load() - g_slam_origin[2];
                    float c = cosf(oy), s = sinf(oy);
                    pose_.vecPosition[0] = g_world_origin_x + cp0 * c + cp2 * s;
                    pose_.vecPosition[1] = g_eye_height.load() + cp1;
                    pose_.vecPosition[2] = g_world_origin_z - cp0 * s + cp2 * c;
                    pose_.qRotation.w = cw; pose_.qRotation.x = cx; pose_.qRotation.y = cy; pose_.qRotation.z = cz;
                } else {
                int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
                float nx = sw > 0 ? ((float)pt.x / (float)sw) * 2.0f - 1.0f : 0.0f;
                float ny = sh > 0 ? 1.0f - ((float)pt.y / (float)sh) * 2.0f : 0.0f;
                if (nx > 1.0f) nx = 1.0f; if (nx < -1.0f) nx = -1.0f;
                if (ny > 1.0f) ny = 1.0f; if (ny < -1.0f) ny = -1.0f;

                float hw = g_hmd_qw.load(), hx = g_hmd_qx.load(), hy = g_hmd_qy.load(), hz = g_hmd_qz.load();
                float fx = -(2.0f * (hx * hz + hw * hy));
                float fy = -(2.0f * (hy * hz - hw * hx));
                float fz = -(1.0f - 2.0f * (hx * hx + hy * hy));
                float rx = 1.0f - 2.0f * (hy * hy + hz * hz);
                float ry = 2.0f * (hx * hy + hw * hz);
                float rz = 2.0f * (hx * hz - hw * hy);
                float ux = 2.0f * (hx * hy - hw * hz);
                float uy = 1.0f - 2.0f * (hx * hx + hz * hz);
                float uz = 2.0f * (hy * hz + hw * hx);

                float eh = g_eye_height.load();
                float ox = side_ * 0.16f + g_pos_x[idx].load();
                float oy = -0.20f + g_pos_y[idx].load();
                float px = fx * 0.55f + rx * ox + ux * oy;
                float py = eh + fy * 0.55f + ry * ox + uy * oy;
                float pz = fz * 0.55f + rz * ox + uz * oy;
                pose_.vecPosition[0] = px; pose_.vecPosition[1] = py; pose_.vecPosition[2] = pz;

                float yaw = g_ctrl_yaw[idx].load();
                float pit = g_ctrl_pitch[idx].load();
                if (fabsf(yaw) < 1e-4f && fabsf(pit) < 1e-4f) {
                    pose_.qRotation.w = hw; pose_.qRotation.x = hx; pose_.qRotation.y = hy; pose_.qRotation.z = hz;
                } else {
                    float y2 = yaw * 0.5f * 0.0174532925f, p2 = pit * 0.5f * 0.0174532925f;
                    float cy = cosf(y2), sy = sinf(y2), cp = cosf(p2), sp = sinf(p2);
                    float ow = cy * cp, oxx = cy * sp, oyy = sy * cp, ozz = -sy * sp;
                    pose_.qRotation.w = hw * ow - hx * oxx - hy * oyy - hz * ozz;
                    pose_.qRotation.x = hw * oxx + hx * ow + hy * ozz - hz * oyy;
                    pose_.qRotation.y = hw * oyy - hx * ozz + hy * ow + hz * oxx;
                    pose_.qRotation.z = hw * ozz + hx * oyy - hy * oxx + hz * ow;
                }
            }
            uint32_t didx = device_index_;
            if (didx != vr::k_unTrackedDeviceIndexInvalid && vr::VRServerDriverHost()) {
                vr::VRServerDriverHost()->TrackedDevicePoseUpdated(didx, pose_, sizeof(pose_));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (raw_hwnd_) { DestroyWindow(raw_hwnd_); raw_hwnd_ = nullptr; }
    }};
// ---------------------------------------------------------------- provider

class CVrGlassProvider : public vr::IServerTrackedDeviceProvider {
public:
    vr::EVRInitError Init(vr::IVRDriverContext *pDriverContext) override;
    const char *const *GetInterfaceVersions() override { return vr::k_InterfaceVersions; }
    void RunFrame() override;
    bool ShouldBlockStandbyMode() override { return false; }
    void EnterStandby() override {}
    void LeaveStandby() override {}
    void Cleanup() override;

private:
    std::unique_ptr<CVrGlassDevice> device_;
    std::unique_ptr<CVrGlassController> controller_r_;
    std::unique_ptr<CVrGlassController> controller_l_;
    std::thread window_thread_;
    std::atomic<bool> window_run_{false};
    void WindowThread();
};

void CVrGlassProvider::WindowThread() {
    // SteamVR creates its compositor window ("Headset Window") for a desktop-window HMD,
    // but it re-centers it onto the primary monitor and parks it off-screen when the
    // window is larger than the primary monitor. Move it onto the glasses panel instead.
    while (window_run_) {
        if (g_glass_rect_ready) {
            HWND h = FindWindowW(L"Headset Window", nullptr);
            if (h) {
                LONG_PTR style = GetWindowLongPtrW(h, GWL_STYLE);
                if (style & (WS_CAPTION | WS_THICKFRAME | WS_BORDER)) {
                    SetWindowLongPtrW(h, GWL_STYLE, style & ~(LONG_PTR)(WS_CAPTION | WS_THICKFRAME | WS_BORDER));
                }
                RECT r;
                if (GetWindowRect(h, &r)) {
                    BOOL same = (r.left == g_glass_rect.x) && (r.top == g_glass_rect.y) &&
                                (r.right - r.left == (LONG)g_glass_rect.w) && (r.bottom - r.top == (LONG)g_glass_rect.h);
                    if (!same) {
                        SetWindowPos(h, HWND_TOPMOST, g_glass_rect.x, g_glass_rect.y,
                                     (int)g_glass_rect.w, (int)g_glass_rect.h, SWP_SHOWWINDOW);
                        DLog("vrglass: moved Headset Window to (%d,%d) %ux%u",
                             g_glass_rect.x, g_glass_rect.y, g_glass_rect.w, g_glass_rect.h);
                    }
                }
            }
        }
        // Y long-press: SteamVR's own quickrecenter (vrcompositor: "Recenter action
        // triggered. Resetting zero pose" - it places the SteamVR screen along the
        // current head direction) PLUS our yaw recenter.  Both together are the
        // original behavior: the screen's height and direction follow the head.
        {
            static bool y_down = false, y_fired = false;
            static ULONGLONG y_since = 0;
            XINPUT_STATE xs;
            bool y = (XInputGetState(0, &xs) == ERROR_SUCCESS) && ((xs.Gamepad.wButtons & XINPUT_GAMEPAD_Y) != 0);
            if (y && !y_down) { y_down = true; y_fired = false; y_since = GetTickCount64(); }
            else if (!y) { y_down = false; y_fired = false; }
            else if (!y_fired && GetTickCount64() - y_since > 800) {
                y_fired = true;
                g_recenter_req.store(true);
                DLog("vrglass: recenter requested (gamepad Y long-press)");
            }
            static bool f9_down = false;
            bool f9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
            if (f9 && !f9_down) {
                g_recenter_req.store(true);
                DLog("vrglass: recenter requested (F9)");
            }
            f9_down = f9;
            static bool f10_down = false, f11_down = false;
            bool f10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
            bool f11 = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
            if (f10 && !f10_down) {
                float h = g_eye_height.load() + 0.05f;
                if (h > 2.50f) h = 2.50f;
                g_eye_height.store(h);
                SaveEyeHeight(h);
                DLog("vrglass: eye height %.2f m (F10)", h);
            }
            if (f11 && !f11_down) {
                float h = g_eye_height.load() - 0.05f;
                if (h < 0.50f) h = 0.50f;
                g_eye_height.store(h);
                SaveEyeHeight(h);
                DLog("vrglass: eye height %.2f m (F11)", h);
            }
            f10_down = f10;
            f11_down = f11;
        }
        Sleep(100);
    }
}

vr::EVRInitError CVrGlassProvider::Init(vr::IVRDriverContext *pDriverContext) {
    VR_INIT_SERVER_DRIVER_CONTEXT(pDriverContext);
    DLog("vrglass: provider init");
    LoadEyeHeight();

    device_.reset(new CVrGlassDevice());

    std::string serial = "CV10-0001";
    if (!vr::VRServerDriverHost()->TrackedDeviceAdded(serial.c_str(), vr::TrackedDeviceClass_HMD, device_.get())) {
        DLog("vrglass: TrackedDeviceAdded failed");
        return vr::VRInitError_Driver_Unknown;
    }
    // 3DoF: only the HMD is tracked, so do not create the two controllers.
    if (g_use_6dof.load()) {
        controller_r_.reset(new CVrGlassController(vr::TrackedControllerRole_RightHand, +1.0f, "VRGLASS-CTRL-R", g_ctrl_type.load()));
        if (!vr::VRServerDriverHost()->TrackedDeviceAdded("VRGLASS-CTRL-R", vr::TrackedDeviceClass_Controller, controller_r_.get())) {
            DLog("vrglass: right controller TrackedDeviceAdded failed");
            controller_r_.reset();
        } else {
            DLog("vrglass: right controller added");
        }
        controller_l_.reset(new CVrGlassController(vr::TrackedControllerRole_LeftHand, -1.0f, "VRGLASS-CTRL-L", g_ctrl_type.load()));
        if (!vr::VRServerDriverHost()->TrackedDeviceAdded("VRGLASS-CTRL-L", vr::TrackedDeviceClass_Controller, controller_l_.get())) {
            DLog("vrglass: left controller TrackedDeviceAdded failed");
            controller_l_.reset();
        } else {
            DLog("vrglass: left controller added");
        }
    }
    StartHidThread();
    window_run_ = true;
    window_thread_ = std::thread(&CVrGlassProvider::WindowThread, this);
    return vr::VRInitError_None;
}

void CVrGlassProvider::RunFrame() {
    vr::VREvent_t evt;
    uint64_t now = GetTickCount64();
    while (vr::VRServerDriverHost() && vr::VRServerDriverHost()->PollNextEvent(&evt, sizeof(evt))) {
        if (evt.eventType != vr::VREvent_Input_HapticVibration) continue;
        const vr::VREvent_HapticVibration_t &hv = evt.data.hapticVibration;
        int idx = -1;
        if (hv.containerHandle == g_haptic_container[0].load()) idx = 0;
        else if (hv.containerHandle == g_haptic_container[1].load()) idx = 1;
        if (idx < 0) continue;
        // SteamVR UI hover haptics: dur=0, freq=1.0, amp=0.16
        if (!g_haptic_hover.load() && hv.fDurationSeconds <= 0.0f && fabs(hv.fFrequency - 1.0f) < 1e-4f && fabs(hv.fAmplitude - 0.16f) < 1e-4f) {
            DLog("vrglass: haptic hover dropped (%s)", idx == 0 ? "R" : "L");
            continue;
        }
        float amp = hv.fAmplitude;
        DLog("vrglass: haptic %s dur=%.3f freq=%.1f amp=%.2f", idx == 0 ? "R" : "L", hv.fDurationSeconds, hv.fFrequency, amp);
        if (amp <= 0.0f) { g_haptic_acc[idx].store(0.0f); continue; }
        uint64_t last = g_haptic_last[idx].load();
        uint64_t elapsed = now - last;
        const uint64_t rate_ms = 0; // official ShakeSleepTime default = 0 (no throttle)
        if (elapsed < rate_ms) { g_haptic_acc[idx].store(g_haptic_acc[idx].load() + amp); continue; }
        float acc = g_haptic_acc[idx].load() + amp;
        if (elapsed > (uint64_t)(rate_ms * 1.3)) acc = amp;
        float dur_us = acc * 1000.0f;
        if (dur_us > 65535.0f) dur_us = 65535.0f;
        float a10 = amp * 10.0f;
        if (a10 > 10.0f) a10 = 10.0f;
        if (a10 < 0.0f) a10 = 0.0f;
        HapticPacket(idx == 0 ? 0x82 : 0x83, (uint16_t)(dur_us + 0.5f), (uint8_t)(a10 + 0.5f));
        g_haptic_last[idx].store(now);
        g_haptic_acc[idx].store(0.0f);
    }
}

void CVrGlassProvider::Cleanup() {
    window_run_ = false;
    if (window_thread_.joinable()) window_thread_.join();
    controller_l_.reset();
    controller_r_.reset();
    device_.reset();
    ShutdownHmdLib();
    DLog("vrglass: cleanup");
}

static CVrGlassProvider g_provider;

extern "C" __declspec(dllexport) void *HmdDriverFactory(const char *pInterfaceName, int *pReturnCode) {
    if (strcmp(vr::IServerTrackedDeviceProvider_Version, pInterfaceName) == 0) {
        return &g_provider;
    }
    if (pReturnCode) *pReturnCode = vr::VRInitError_Init_InterfaceNotFound;
    return nullptr;
}
