// ============================================================================
//  Valorant External - Triggerbot (Red) + Aimbot (Red)  ONE FILE
//  File name: triggerbot.cpp
//  Keys: F8 = Triggerbot, F9 = Aimbot, F10 = Quit
// ============================================================================

#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif

#include <windows.h>
#include <mmsystem.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <cmath>

#ifdef _MSC_VER
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "winmm.lib")
#endif

// -------------------- CONFIG --------------------
#define PIX_TOL         60     // هامش اللون الأحمر
#define FOV             150    // مجال فحص/الأيمبوت حول الكروسهير (بكسل)

// Triggerbot
#define TRIG_RADIUS     5      // 11x11 حول الكروسهير
#define TRIG_MIN        2      // أقل عدد بكسلات حمراء
#define TRIG_RMIN       12     // تأخير رد قبل الطلقة (مللي ثانية)
#define TRIG_RMAX       25
#define TRIG_HOLD       25     // مدة الضغط
#define TRIG_CD         80     // فاصل بين الطلقات
#define TRIG_BURST      2      // طلقتين لكل هدف
#define STOP_KEY_HOLD   35     // مدة ضغط A+D لإيقاف الحركة

// Aimbot (قوي + خفيف)
#define AIM_SMOOTH      0.30f
#define AIM_MAX_STEP    18
#define AIM_DEADZONE    3
#define AIM_CLUSTER     45
#define AIM_MIN_PIX     6
#define AIM_FIRE_CD     130
#define AIM_BURST       2
#define AIM_FIRE_MIN    25
#define AIM_FIRE_MAX    55

#define KEY_TRIG_TOGGLE VK_F8
#define KEY_AIM_TOGGLE  VK_F9
#define KEY_QUIT        VK_F10
// ------------------------------------------------

static const int SCAN_SIZE = FOV * 2 + 1;   // 301

// -------------------- Interception API --------------------
#define INTERCEPTION_MAX_KEYBOARD 10
#define INTERCEPTION_MAX_MOUSE    10
#define INTERCEPTION_MOUSE(i)     (INTERCEPTION_MAX_KEYBOARD + (i) + 1)

typedef void* InterceptionContext;
typedef int   InterceptionDevice;

enum {
    INTERCEPTION_MOUSE_LEFT_BUTTON_DOWN = 0x001,
    INTERCEPTION_MOUSE_LEFT_BUTTON_UP   = 0x002
};

typedef struct {
    unsigned short state;
    unsigned short flags;
    short          rolling;
    int            x;
    int            y;
    unsigned int   information;
} InterceptionMouseStroke;

typedef char InterceptionStroke[sizeof(InterceptionMouseStroke)];

typedef InterceptionContext (*PFN_create_context)(void);
typedef void                (*PFN_destroy_context)(InterceptionContext);
typedef int                 (*PFN_send)(InterceptionContext, InterceptionDevice, const InterceptionStroke*, unsigned int);
typedef unsigned int        (*PFN_get_hardware_id)(InterceptionContext, InterceptionDevice, void*, unsigned int);

static PFN_create_context  ic_create_context  = nullptr;
static PFN_destroy_context ic_destroy_context = nullptr;
static PFN_send            ic_send            = nullptr;
static PFN_get_hardware_id ic_get_hardware_id = nullptr;

static bool loadInterception(void) {
    HMODULE dll = LoadLibraryA("interception.dll");
    if (!dll) {
        char exePath[MAX_PATH] = {0};
        DWORD n = GetModuleFileNameA(nullptr, exePath, MAX_PATH);
        if (n > 0) {
            char* slash = strrchr(exePath, '\\');
            if (slash) {
                strcpy(slash + 1, "interception.dll");
                dll = LoadLibraryA(exePath);
            }
        }
    }
    if (!dll) {
        printf("ERROR: cannot load interception.dll (x64).\n");
        return false;
    }
    ic_create_context  = reinterpret_cast<PFN_create_context>(GetProcAddress(dll, "interception_create_context"));
    ic_destroy_context = reinterpret_cast<PFN_destroy_context>(GetProcAddress(dll, "interception_destroy_context"));
    ic_send            = reinterpret_cast<PFN_send>(GetProcAddress(dll, "interception_send"));
    ic_get_hardware_id = reinterpret_cast<PFN_get_hardware_id>(GetProcAddress(dll, "interception_get_hardware_id"));
    if (!ic_create_context || !ic_destroy_context || !ic_send || !ic_get_hardware_id) {
        printf("ERROR: interception.dll missing expected functions (use x64 build).\n");
        return false;
    }
    return true;
}

// -------------------- Globals --------------------
static InterceptionContext g_ctx      = nullptr;
static InterceptionDevice  g_mouse    = 0;
static HDC                 g_screenDC = nullptr;
static HDC                 g_memDC    = nullptr;
static HBITMAP             g_dib      = nullptr;
static HGDIOBJ             g_oldBmp   = nullptr;
static void*               g_bits     = nullptr;
static uint32_t            g_rng      = 0x1234567u;
static int                 g_shots    = 0;
static HWND                g_fgHwnd   = nullptr;
static bool                g_fgIsVal  = false;

static uint32_t nextRand(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

static int randRange(int lo, int hi) {
    return lo + (int)(nextRand() % (uint32_t)(hi - lo + 1));
}

static void crosshairCenter(int& cx, int& cy) {
    cx = GetSystemMetrics(SM_CXSCREEN) / 2;
    cy = GetSystemMetrics(SM_CYSCREEN) / 2;
}

// قراءة بكسل من البفر: ox,oy = إزاحة عن وسط الكروسهير
static inline bool bufRed(int ox, int oy) {
    if (ox < -FOV || ox > FOV || oy < -FOV || oy > FOV) return false;
    const unsigned char* p = (const unsigned char*)g_bits
        + ((oy + FOV) * SCAN_SIZE + (ox + FOV)) * 4;
    int r = p[2], g = p[1], b = p[0];
    return std::abs(r - 255) <= PIX_TOL &&
           std::abs(g - 0)   <= PIX_TOL &&
           std::abs(b - 0)   <= PIX_TOL;
}

// فحص واحد للشاشة: يغذي التريقر والأيمبوت معاً
static bool grabScreen(int cx, int cy) {
    if (!BitBlt(g_memDC, 0, 0, SCAN_SIZE, SCAN_SIZE, g_screenDC,
                cx - FOV, cy - FOV, SRCCOPY))
        return false;
    GdiFlush();
    return true;
}

static int trigCount(void) {
    int hits = 0;
    for (int oy = -TRIG_RADIUS; oy <= TRIG_RADIUS; ++oy)
        for (int ox = -TRIG_RADIUS; ox <= TRIG_RADIUS; ++ox)
            if (bufRed(ox, oy)) ++hits;
    return hits;
}

static bool trigCenter(void) {
    for (int oy = -1; oy <= 1; ++oy)
        for (int ox = -1; ox <= 1; ++ox)
            if (bufRed(ox, oy)) return true;
    return false;
}

struct AimTarget { int dx, dy; };

// 1) أقرب بكسل أحمر للكروسهير  2) مركز تجمع البكسلات حوله
static bool aimFind(AimTarget& t) {
    const int F2 = FOV * FOV;
    int bestD2 = 0x7fffffff, bx = 0, by = 0;

    for (int oy = -FOV; oy <= FOV; ++oy) {
        int maxx = (int)std::sqrt((double)(F2 - oy * oy));
        for (int ox = -maxx; ox <= maxx; ++ox) {
            if (!bufRed(ox, oy)) continue;
            int d2 = ox * ox + oy * oy;
            if (d2 < bestD2) { bestD2 = d2; bx = ox; by = oy; }
        }
    }
    if (bestD2 == 0x7fffffff) return false;

    long sx = 0, sy = 0;
    int n = 0;
    const int R2 = AIM_CLUSTER * AIM_CLUSTER;
    int y0 = by - AIM_CLUSTER; if (y0 < -FOV) y0 = -FOV;
    int y1 = by + AIM_CLUSTER; if (y1 >  FOV) y1 =  FOV;

    for (int oy = y0; oy <= y1; ++oy) {
        int ddy = oy - by;
        int maxx = (int)std::sqrt((double)(R2 - ddy * ddy));
        int x0 = bx - maxx; if (x0 < -FOV) x0 = -FOV;
        int x1 = bx + maxx; if (x1 >  FOV) x1 =  FOV;
        for (int ox = x0; ox <= x1; ++ox) {
            if (!bufRed(ox, oy)) continue;
            sx += ox; sy += oy; ++n;
        }
    }
    if (n < AIM_MIN_PIX) return false;

    t.dx = (int)(sx / n);
    t.dy = (int)(sy / n);
    return true;
}

static void moveMouseRelative(int x, int y) {
    INPUT in = {0};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    in.mi.dx = x;
    in.mi.dy = y;
    SendInput(1, &in, sizeof(INPUT));
}

// ===== FIXED: A و D بالكود الصحيح + وقفة قصيرة بين الضغط والرفع =====
static void pressStopKeys(void) {
    INPUT k[4] = {};
    k[0].type = INPUT_KEYBOARD; k[0].ki.wVk = 'A'; k[0].ki.wScan = (WORD)MapVirtualKeyA('A', 0);
    k[1].type = INPUT_KEYBOARD; k[1].ki.wVk = 'D'; k[1].ki.wScan = (WORD)MapVirtualKeyA('D', 0);
    SendInput(2, k, sizeof(INPUT));

    Sleep(STOP_KEY_HOLD);

    INPUT u[2] = {};
    u[0].type = INPUT_KEYBOARD; u[0].ki.wVk = 'A'; u[0].ki.wScan = (WORD)MapVirtualKeyA('A', 0); u[0].ki.dwFlags = KEYEVENTF_KEYUP;
    u[1].type = INPUT_KEYBOARD; u[1].ki.wVk = 'D'; u[1].ki.wScan = (WORD)MapVirtualKeyA('D', 0); u[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, u, sizeof(INPUT));
    (void)k;
}
// ====================================================================

static void sendLeftClick(void) {
    InterceptionMouseStroke s;
    std::memset(&s, 0, sizeof(s));
    s.state = INTERCEPTION_MOUSE_LEFT_BUTTON_DOWN;
    ic_send(g_ctx, g_mouse, reinterpret_cast<const InterceptionStroke*>(&s), 1);
    Sleep(TRIG_HOLD);
    std::memset(&s, 0, sizeof(s));
    s.state = INTERCEPTION_MOUSE_LEFT_BUTTON_UP;
    ic_send(g_ctx, g_mouse, reinterpret_cast<const InterceptionStroke*>(&s), 1);
    ++g_shots;
}

static bool isValorantForeground(void) {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    if (fg == g_fgHwnd) return g_fgIsVal;

    g_fgHwnd = fg;
    g_fgIsVal = false;

    char title[256] = {0};
    GetWindowTextA(fg, title, sizeof(title) - 1);
    if (strstr(title, "VALORANT") != nullptr) {
        g_fgIsVal = true;
        return true;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid != 0) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (h) {
            char path[MAX_PATH] = {0};
            DWORD len = MAX_PATH;
            if (QueryFullProcessImageNameA(h, 0, path, &len)) {
                const char* exe = strrchr(path, '\\');
                exe = exe ? exe + 1 : path;
                if (_stricmp(exe, "VALORANT-Win64-Shipping.exe") == 0)
                    g_fgIsVal = true;
            }
            CloseHandle(h);
        }
    }
    return g_fgIsVal;
}

static bool keyTapped(int vk) {
    static bool wasDown[256] = {false};
    bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    int idx = vk & 0xFF;
    bool tapped = down && !wasDown[idx];
    wasDown[idx] = down;
    return tapped;
}

// ==================== Main ====================
int main(void) {
    SetProcessDPIAware();
    timeBeginPeriod(1);

    g_rng = (uint32_t)GetTickCount64() ^ ((uint32_t)GetCurrentProcessId() << 16) ^ 0x9E3779B9u;
    if (g_rng == 0) g_rng = 0x1234567u;

    printf("=====================================================\n");
    printf("  Valorant External - Triggerbot + Aimbot (Red)\n");
    printf("=====================================================\n");

    if (!loadInterception()) { timeEndPeriod(1); return 1; }

    g_ctx = ic_create_context();
    if (!g_ctx) {
        printf("ERROR: interception_create_context() failed.\n");
        printf("  Run as admin: install-interception.exe /install, then reboot.\n");
        timeEndPeriod(1);
        return 1;
    }

    for (int i = 0; i < INTERCEPTION_MAX_MOUSE; ++i) {
        InterceptionDevice dev = INTERCEPTION_MOUSE(i);
        wchar_t hwid[512];
        std::memset(hwid, 0, sizeof(hwid));
        unsigned int n = ic_get_hardware_id(g_ctx, dev, hwid,
                                            (unsigned int)(sizeof(hwid) - 2));
        if (n > 0) { g_mouse = dev; break; }
    }
    if (g_mouse == 0) {
        printf("ERROR: no mouse found through Interception.\n");
        ic_destroy_context(g_ctx);
        timeEndPeriod(1);
        return 1;
    }

    g_screenDC = GetDC(nullptr);
    g_memDC = CreateCompatibleDC(g_screenDC);
    BITMAPINFO bmi;
    std::memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = SCAN_SIZE;
    bmi.bmiHeader.biHeight = -SCAN_SIZE;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    g_dib = CreateDIBSection(g_screenDC, &bmi, DIB_RGB_COLORS, &g_bits, nullptr, 0);
    if (!g_memDC || !g_dib || !g_bits) {
        printf("ERROR: GDI init failed.\n");
        timeEndPeriod(1);
        return 1;
    }
    g_oldBmp = SelectObject(g_memDC, g_dib);

    int cx, cy;
    crosshairCenter(cx, cy);
    printf("Screen       : %d x %d  (center %d,%d)\n",
           GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), cx, cy);
    printf("Color        : RED (255,0,0) +/- %d\n", PIX_TOL);
    printf("Triggerbot   : F8 | 11x11 | max %d shots | A+D stop\n", TRIG_BURST);
    printf("Aimbot       : F9 | FOV %dpx | smooth %.2f | maxstep %d | burst %d\n",
           FOV, AIM_SMOOTH, AIM_MAX_STEP, AIM_BURST);
    printf("Quit         : F10\n");
    printf("Status       : OFF\n\n");
    SetConsoleTitleA("Valorant External [Trigger+Aimbot Red] - OFF");

    bool trigOn = false, aimOn = false;
    bool trigArmed = false;
    ULONGLONG trigReady = 0, trigNext = 0, aimNext = 0;
    int trigBurst = 0;

    for (;;) {
        if (keyTapped(KEY_QUIT)) break;

        if (keyTapped(KEY_TRIG_TOGGLE)) {
            trigOn = !trigOn;
            trigArmed = false; trigBurst = 0;
            printf("Triggerbot: %s\n", trigOn ? "ON" : "OFF");
        }
        if (keyTapped(KEY_AIM_TOGGLE)) {
            aimOn = !aimOn;
            printf("Aimbot: %s\n", aimOn ? "ON" : "OFF");
        }
        SetConsoleTitleA((trigOn || aimOn)
            ? "Valorant External [Trigger+Aimbot Red] - ON"
            : "Valorant External [Trigger+Aimbot Red] - OFF");

        if (!isValorantForeground()) { Sleep(1); continue; }

        int tx, ty;
        crosshairCenter(tx, ty);
        if (!grabScreen(tx, ty)) { Sleep(1); continue; }

        ULONGLONG now = GetTickCount64();
        bool userFiring = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;

        // ---------- Triggerbot ----------
        if (trigOn && !userFiring && now >= trigNext) {
            if (trigCount() >= TRIG_MIN && trigCenter()) {
                if (!trigArmed) {
                    trigArmed = true;
                    trigReady = now + (ULONGLONG)randRange(TRIG_RMIN, TRIG_RMAX);
                }
                if (now >= trigReady && trigBurst < TRIG_BURST) {
                    pressStopKeys();          // A + D لإيقاف الحركة بسرعة
                    sendLeftClick();
                    trigNext = GetTickCount64() + TRIG_CD;
                    ++trigBurst;
                    if (trigBurst >= TRIG_BURST) { trigArmed = false; trigBurst = 0; }
                }
            } else {
                trigArmed = false; trigBurst = 0; trigReady = 0;
            }
        }

        // ---------- Aimbot ----------
        if (aimOn) {
            AimTarget t;
            if (aimFind(t)) {
                int dist = (int)std::sqrt((double)(t.dx * t.dx + t.dy * t.dy));

                if (dist <= AIM_DEADZONE) {
                    if (!userFiring && now >= aimNext) {
                        for (int i = 0; i < AIM_BURST; ++i) {
                            Sleep(randRange(AIM_FIRE_MIN, AIM_FIRE_MAX));
                            sendLeftClick();
                            if (i < AIM_BURST - 1) Sleep(20);
                        }
                        aimNext = GetTickCount64() + AIM_FIRE_CD;
                    }
                } else {
                    float fx = t.dx * AIM_SMOOTH;
                    float fy = t.dy * AIM_SMOOTH;
                    float mag = (float)std::sqrt((double)(fx * fx + fy * fy));
                    if (mag > AIM_MAX_STEP) {
                        fx *= (float)AIM_MAX_STEP / mag;
                        fy *= (float)AIM_MAX_STEP / mag;
                    }
                    int mx = (int)fx;
                    int my = (int)fy;
                    if (mx == 0 && fx != 0.0f) mx = (fx > 0) ? 1 : -1;
                    if (my == 0 && fy != 0.0f) my = (fy > 0) ? 1 : -1;
                    mx += randRange(-1, 1);
                    my += randRange(-1, 1);
                    moveMouseRelative(mx, my);
                }
            }
        }

        Sleep(1);
    }

    if (g_memDC) { SelectObject(g_memDC, g_oldBmp); DeleteDC(g_memDC); }
    if (g_dib) DeleteObject(g_dib);
    if (g_screenDC) ReleaseDC(nullptr, g_screenDC);
    if (g_ctx) ic_destroy_context(g_ctx);
    timeEndPeriod(1);
    printf("Exit. Shots fired: %d\n", g_shots);
    return 0;
}
