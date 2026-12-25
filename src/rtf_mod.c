/*
 * Road to Fame - fix mod (dinput8.dll proxy)
 *  - windowed / borderless mode, any resolution and aspect ratio
 *  - widescreen HUD and menus, longer draw distance, free cam
 *  - performance and rendering fixes
 *
 * The game loads dinput8.dll from its own folder, so this file stands in for
 * the system library, forwards calls to it and patches RTF.exe in memory at
 * startup (the file on disk is left untouched).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdarg.h>
#include <math.h>

/* ------------------------------------------------------------------ */
/* log + configuration                                                */
/* ------------------------------------------------------------------ */
static char g_dir[MAX_PATH];
static char g_ini[MAX_PATH];
static int  g_log = 1;

static void mlog(const char *fmt, ...)
{
    if (!g_log) return;
    char path[MAX_PATH], buf[1024];
    wsprintfA(path, "%srtf_mod.log", g_dir);
    va_list ap; va_start(ap, fmt); int n = wvsprintfA(buf, fmt, ap); va_end(ap);
    if (n < 0) return;
    buf[n++] = '\r'; buf[n++] = '\n';
    HANDLE f = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w; WriteFile(f, buf, (DWORD)n, &w, NULL);
    CloseHandle(f);
}

static int cfg_int(const char *sec, const char *key, int def)
{
    return (int)GetPrivateProfileIntA(sec, key, def, g_ini);
}

enum { MODE_FULLSCREEN = 0, MODE_WINDOW = 1, MODE_BORDERLESS = 2 };
static int g_mode, g_w, g_h;

/* ------------------------------------------------------------------ */
/* real dinput8.dll                                                   */
/* ------------------------------------------------------------------ */
static HMODULE g_real;
static FARPROC real_fn(const char *name)
{
    if (!g_real) {
        char p[MAX_PATH];
        GetSystemDirectoryA(p, MAX_PATH);
        lstrcatA(p, "\\dinput8.dll");
        g_real = LoadLibraryA(p);
        if (!g_real) { mlog("ERROR: cannot load %s", p); return NULL; }
    }
    return GetProcAddress(g_real, name);
}

static void hook_dinput(void *di);
HRESULT WINAPI m_DirectInput8Create(HINSTANCE inst, DWORD ver, REFIID riid, LPVOID *out, LPVOID outer)
{
    typedef HRESULT (WINAPI *F)(HINSTANCE, DWORD, REFIID, LPVOID *, LPVOID);
    F f = (F)real_fn("DirectInput8Create");
    if (!f) return E_FAIL;
    HRESULT hr = f(inst, ver, riid, out, outer);
    if (SUCCEEDED(hr) && out && *out) hook_dinput(*out);
    return hr;
}
HRESULT WINAPI m_DllCanUnloadNow(void)
{
    typedef HRESULT (WINAPI *F)(void);
    F f = (F)real_fn("DllCanUnloadNow");
    return f ? f() : S_FALSE;
}
HRESULT WINAPI m_DllGetClassObject(REFCLSID c, REFIID r, LPVOID *o)
{
    typedef HRESULT (WINAPI *F)(REFCLSID, REFIID, LPVOID *);
    F f = (F)real_fn("DllGetClassObject");
    return f ? f(c, r, o) : E_FAIL;
}
HRESULT WINAPI m_DllRegisterServer(void)
{
    typedef HRESULT (WINAPI *F)(void);
    F f = (F)real_fn("DllRegisterServer");
    return f ? f() : E_FAIL;
}
HRESULT WINAPI m_DllUnregisterServer(void)
{
    typedef HRESULT (WINAPI *F)(void);
    F f = (F)real_fn("DllUnregisterServer");
    return f ? f() : E_FAIL;
}

/* ------------------------------------------------------------------ */
/* free cam                                                            */
/* ------------------------------------------------------------------ */

typedef void (WINAPI *PFN_LOOKAT)(double, double, double, double, double, double, double, double, double);
static PFN_LOOKAT o_gluLookAt;

#define GAME_HWND (*(HWND *)0x542f08)

static int    fc_key = VK_F8;          /* on/off key */
static double fc_speed_mul = 1.0;      /* speed multiplier from ini */
static double fc_sens = 0.15;          /* mouse sensitivity (degrees / pixel) */
static int    fc_invert = 0;

static volatile int fc_on;
static int g_dbg_sec, g_dbg_yaw, g_dbg_up, g_dbg_drive;              /* also read by the DirectInput hooks */
static double fc_pos[3], fc_up[3], fc_h1[3], fc_h2[3];
static double fc_yaw, fc_pitch, fc_base;
static double fc_side_sign = 1.0;
static LARGE_INTEGER fc_last, fc_freq;
static int    fc_prev_toggle, fc_prev_plus, fc_prev_minus;
static double fc_user_mul = 1.0;        /* +/- while playing */
static double fc_last_game[9];          /* last game camera */

static double dot3(const double *a, const double *b) { return a[0]*b[0] + a[1]*b[1] + a[2]*b[2]; }
static void cross3(const double *a, const double *b, double *o)
{
    o[0] = a[1]*b[2] - a[2]*b[1];
    o[1] = a[2]*b[0] - a[0]*b[2];
    o[2] = a[0]*b[1] - a[1]*b[0];
}
static void norm3(double *a)
{
    double l = sqrt(dot3(a, a));
    if (l > 1e-12) { a[0] /= l; a[1] /= l; a[2] /= l; }
}
static int key_down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

static int game_focused(void)
{
    HWND fg = GetForegroundWindow();
    return fg && (fg == GAME_HWND);
}

static void fc_forward(double *f)
{
    double cp = cos(fc_pitch), sp = sin(fc_pitch), cy = cos(fc_yaw), sy = sin(fc_yaw);
    for (int i = 0; i < 3; i++) f[i] = cp * (cy * fc_h1[i] + sy * fc_h2[i]) + sp * fc_up[i];
}

static void center_cursor(void)
{
    RECT r;
    HWND h = GAME_HWND;
    if (!h || !GetClientRect(h, &r)) return;
    POINT p = { (r.right - r.left) / 2, (r.bottom - r.top) / 2 };
    ClientToScreen(h, &p);
    SetCursorPos(p.x, p.y);
}

static void fc_enable(void)
{
    double *g = fc_last_game;
    double e[3] = { g[0], g[1], g[2] }, f[3] = { g[3]-g[0], g[4]-g[1], g[5]-g[2] };
    double u[3] = { g[6], g[7], g[8] };
    double dist = sqrt(dot3(f, f));
    norm3(f);

    /* world "up" = the axis closest to the game camera up vector */
    int ax = 0;
    for (int i = 1; i < 3; i++) if (fabs(u[i]) > fabs(u[ax])) ax = i;
    fc_up[0] = fc_up[1] = fc_up[2] = 0;
    fc_up[ax] = u[ax] >= 0 ? 1.0 : -1.0;
    double t[3] = { 0, 0, 0 };
    t[(ax + 1) % 3] = 1.0;
    cross3(t, fc_up, fc_h1); norm3(fc_h1);  /* h1 perpendicular to up */
    cross3(fc_up, fc_h1, fc_h2); norm3(fc_h2); /* h1 x h2 = up */

    double s = dot3(f, fc_up);
    if (s > 1) s = 1; if (s < -1) s = -1;
    fc_pitch = asin(s);
    fc_yaw = atan2(dot3(f, fc_h2), dot3(f, fc_h1));
    fc_pos[0] = e[0]; fc_pos[1] = e[1]; fc_pos[2] = e[2];
    {   /* sign of the game camera third axis relative to forward x up */
        float *gs = (float *)0x50a7e0;
        double gf[3] = { gs[3], gs[4], gs[5] }, gu[3] = { gs[6], gs[7], gs[8] }, g2[3] = { gs[9], gs[10], gs[11] }, cc[3];
        cross3(gf, gu, cc);
        fc_side_sign = dot3(cc, g2) >= 0 ? 1.0 : -1.0;
        mlog("FreeCam: side axis sign %d", (int)fc_side_sign);
    }

    /* speed matched to world scale: ~3x camera-to-target distance per second */
    fc_base = dist > 0.01 ? dist * 3.0 : 10.0;
    fc_user_mul = 1.0;
    QueryPerformanceCounter(&fc_last);
    center_cursor();
    fc_on = 1;
    mlog("FreeCam ON: position %d,%d,%d up axis %d, camera distance x100 = %d",
         (int)e[0], (int)e[1], (int)e[2], ax, (int)(dist * 100));
}

static void fc_update(void)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double dt = (double)(now.QuadPart - fc_last.QuadPart) / (double)fc_freq.QuadPart;
    fc_last = now;
    if (dt > 0.1) dt = 0.1;
    if (dt <= 0) return;
    if (!game_focused()) return;

    /* mouse */
    RECT r; HWND h = GAME_HWND;
    if (h && GetClientRect(h, &r)) {
        POINT c = { (r.right - r.left) / 2, (r.bottom - r.top) / 2 }, p;
        ClientToScreen(h, &c);
        if (GetCursorPos(&p)) {
            int dx = p.x - c.x, dy = p.y - c.y;
            if (dx || dy) {
                double k = fc_sens * 3.14159265358979 / 180.0;
                fc_yaw   -= dx * k;
                fc_pitch -= (fc_invert ? -dy : dy) * k;
                if (fc_pitch > 1.55) fc_pitch = 1.55;
                if (fc_pitch < -1.55) fc_pitch = -1.55;
                SetCursorPos(c.x, c.y);
            }
        }
    }
    /* arrow keys rotate too */
    double kr = 1.5 * dt;
    if (key_down(VK_LEFT))  fc_yaw += kr;
    if (key_down(VK_RIGHT)) fc_yaw -= kr;
    if (key_down(VK_UP))    { fc_pitch += kr; if (fc_pitch > 1.55) fc_pitch = 1.55; }
    if (key_down(VK_DOWN))  { fc_pitch -= kr; if (fc_pitch < -1.55) fc_pitch = -1.55; }

    /* speed */
    int plus = key_down(VK_ADD) || key_down(VK_OEM_PLUS);
    int minus = key_down(VK_SUBTRACT) || key_down(VK_OEM_MINUS);
    if (plus && !fc_prev_plus) fc_user_mul *= 1.5;
    if (minus && !fc_prev_minus) fc_user_mul /= 1.5;
    fc_prev_plus = plus; fc_prev_minus = minus;

    double spd = fc_base * fc_speed_mul * fc_user_mul;
    if (key_down(VK_SHIFT))   spd *= 4.0;
    if (key_down(VK_CONTROL)) spd *= 0.25;

    double f[3], rt[3];
    fc_forward(f);
    cross3(f, fc_up, rt); norm3(rt);
    double mv[3] = { 0, 0, 0 };
    if (key_down('W')) for (int i = 0; i < 3; i++) mv[i] += f[i];
    if (key_down('S')) for (int i = 0; i < 3; i++) mv[i] -= f[i];
    if (key_down('D')) for (int i = 0; i < 3; i++) mv[i] += rt[i];
    if (key_down('A')) for (int i = 0; i < 3; i++) mv[i] -= rt[i];
    if (key_down('E') || key_down(VK_SPACE)) for (int i = 0; i < 3; i++) mv[i] += fc_up[i];
    if (key_down('Q') || key_down('C'))      for (int i = 0; i < 3; i++) mv[i] -= fc_up[i];
    for (int i = 0; i < 3; i++) fc_pos[i] += mv[i] * spd * dt;
}

static void WINAPI h_gluLookAt(double ex, double ey, double ez, double cx, double cy, double cz,
                               double ux, double uy, double uz)
{
    /* main camera only (full viewport); reflections/pbuffers are left alone */
    static void (WINAPI *glGetIntegerv_)(unsigned, int *);
    if (!glGetIntegerv_) {
        HMODULE gl = GetModuleHandleA("opengl32.dll");
        if (gl) glGetIntegerv_ = (void (WINAPI *)(unsigned, int *))GetProcAddress(gl, "glGetIntegerv");
    }
    if (glGetIntegerv_) {
        int vp[4] = { 0, 0, 0, 0 };
        glGetIntegerv_(0x0BA2 /* GL_VIEWPORT */, vp);
        if (vp[2] != *(int *)0x5392f8 || vp[3] != *(int *)0x5392fc) {
            o_gluLookAt(ex, ey, ez, cx, cy, cz, ux, uy, uz);
            return;
        }
    }

    {   /* [Debug] AutoFreeCamSec: automatic free cam for testing */
        static DWORD t0; static int done;
        if (g_dbg_sec > 0 && !done) {
            if (!t0) t0 = GetTickCount();
            if (GetTickCount() - t0 > (DWORD)g_dbg_sec * 1000) {
                done = 1;
                fc_enable();
                fc_yaw += g_dbg_yaw * 3.14159265358979 / 180.0;
                for (int i = 0; i < 3; i++) fc_pos[i] += fc_up[i] * g_dbg_up;
                QueryPerformanceCounter(&fc_last);
            }
        }
    }
    int t = game_focused() && key_down(fc_key);
    static DWORD last_toggle;
    if (t && !fc_prev_toggle && GetTickCount() - last_toggle > 400) {
        last_toggle = GetTickCount();
        if (fc_on) { fc_on = 0; mlog("FreeCam OFF"); }
        else fc_enable();
    }
    fc_prev_toggle = t;

    if (!fc_on) {
        double *g = fc_last_game;
        g[0] = ex; g[1] = ey; g[2] = ez; g[3] = cx; g[4] = cy; g[5] = cz; g[6] = ux; g[7] = uy; g[8] = uz;
        if (g_dbg_drive) {   /* [Debug] compare camera struct direction with the actual view */
            float *cs = (float *)0x50a7e0;
            double v[3] = { cx - ex, cy - ey, cz - ez }; norm3(v);
            double sf[3] = { cs[3], cs[4], cs[5] }; norm3(sf);
            double pd[3] = { cs[0] - ex, cs[1] - ey, cs[2] - ez };
            double a = acos(fmax(-1.0, fmin(1.0, dot3(v, sf)))) * 57.29578;
            static DWORD t0; static double amax, pmax;
            if (a > amax) amax = a;
            double pl = sqrt(dot3(pd, pd)); if (pl > pmax) pmax = pl;
            if (GetTickCount() - t0 > 1000) { mlog("camera: struct/view angle max %d/10 deg, offset %d/100", (int)(amax * 10), (int)(pmax * 100)); amax = 0; pmax = 0; t0 = GetTickCount(); }
        }        o_gluLookAt(ex, ey, ez, cx, cy, cz, ux, uy, uz);
        return;
    }
    fc_update();
    double f[3];
    fc_forward(f);
    {   /* also write the camera into the game camera struct (eye, dir, up) so the
           engine computes visibility/sectors from the free cam position */
        void **ra = (void **)__builtin_frame_address(0) + 1;   /* return address */
        if (*ra == (void *)0x411f01) {
            float *cs = *(float **)((BYTE *)ra + 0x50);
            if (cs == (float *)0x50a7e0) {
                /* struct: position + 3x3 matrix (forward, up, side) */
                double rt[3], u[3], sd[3];
                cross3(f, fc_up, rt); norm3(rt);
                cross3(rt, f, u); norm3(u);
                cross3(f, u, sd);
                for (int i = 0; i < 3; i++) {
                    cs[i] = (float)fc_pos[i];
                    cs[3 + i] = (float)f[i];
                    cs[6 + i] = (float)u[i];
                    cs[9 + i] = (float)(fc_side_sign * sd[i]);
                }
            }
        }
    }
    o_gluLookAt(fc_pos[0], fc_pos[1], fc_pos[2],
                fc_pos[0] + f[0], fc_pos[1] + f[1], fc_pos[2] + f[2],
                fc_up[0], fc_up[1], fc_up[2]);
}

static int patch(DWORD va, const void *expect, const void *data, int n);
static void patch_iat(DWORD slot, void *fn);
/* ------------------------------------------------------------------ */
/* Widescreen HUD / menus.                                            */
/* The game scales 2D by width/1024 (constant 0x4e5f38), so at 16:9   */
/* the bottom goes off screen. Fix:                                   */
/*  1) constant 1024 -> 768*w/h: 2D scales by height,                 */
/*  2) every glBegin..glEnd batch is shifted horizontally:            */
/*     menus to the centre, HUD to the left/right edge or centre      */
/*     depending on position; full-screen elements unchanged.         */
/* ------------------------------------------------------------------ */
typedef void (WINAPI *PFN_ORTHO)(double, double, double, double, double, double);
static PFN_ORTHO o_glOrtho;
static int g_hudfix = 1;

enum { L2D_OFF = 0, L2D_MENU = 1, L2D_HUD = 2 };
static int g_l2d;                       /* current 2D drawing mode */

typedef void (WINAPI *PFN_U)(unsigned);
typedef void (WINAPI *PFN_V)(void);
typedef void (WINAPI *PFN_2D)(double, double);
typedef void (WINAPI *PFN_3D)(double, double, double);
typedef void (WINAPI *PFN_4D)(double, double, double, double);
typedef void (WINAPI *PFN_2I)(int, int);
typedef void (WINAPI *PFN_2F)(float, float);
typedef void (WINAPI *PFN_3F)(float, float, float);
typedef void (WINAPI *PFN_4F)(float, float, float, float);
typedef void (WINAPI *PFN_FV)(const float *);
typedef void (WINAPI *PFN_PERSP)(double, double, double, double);

static PFN_U  o_glBegin;
static PFN_V  o_glEnd;
static PFN_2D o_glVertex2d;
static PFN_3D o_glVertex3d;
static PFN_2I o_glVertex2i;
static PFN_2F o_glVertex2f;
static PFN_3F o_glVertex3f;
static PFN_FV o_glVertex3fv;
static PFN_2F o_glTexCoord2f;
static PFN_4D o_glColor4d;
static PFN_3D o_glColor3d;
static PFN_4F o_glColor4f;
static PFN_3F o_glColor3f;
static PFN_FV o_glNormal3fv;
static PFN_PERSP o_gluPerspective;

enum { OP_V, OP_TC, OP_C4, OP_N };
typedef struct { int op; float a, b, c, d; } GLOP;
#define MAXOPS 8192
static GLOP g_ops[MAXOPS];
static int  g_nops, g_inbatch, g_overflow;
static unsigned g_bmode;

static int g_inlist;
static volatile DWORD g_last_hud;
static volatile LONG g_frame;
static int layout_active(void) { return g_hudfix && g_l2d != L2D_OFF && !g_inlist; }

/* Fonts and cursor: the game scales glyphs by width/800 and height/600 (constants
   0x4e6204 and 0x4e6a64), so on a wide screen text was too wide and too large
   relative to the menus. Width is computed as for a 4:3 area. */
static void update_font_consts(double w, double h)
{
    static float last = 0;
    if (w <= 0 || h <= 0) return;
    float v = (w * 3 > h * 4 && g_hudfix) ? (float)(600.0 * w / h) : 800.0f, nv = -v;
    if (v != last) {
        patch(0x4e6204, NULL, &v, 4);
        patch(0x4e6a64, NULL, &nv, 4);
        last = v;
    }
}
static void update_scale_const(void)
{
    static float last = 0;
    double w = *(int *)0x5392f8, h = *(int *)0x5392fc;
    update_font_consts(w, h);
    float v = (w * 3 > h * 4 && g_hudfix) ? (float)(768.0 * w / h) : 1024.0f;
    if (v != last) {
        patch(0x4e5f38, NULL, &v, 4);
        last = v;
    }
}

static void WINAPI h_glBegin(unsigned mode)
{
    if (layout_active()) {
        g_inbatch = 1; g_nops = 0; g_overflow = 0; g_bmode = mode;
        return;
    }
    o_glBegin(mode);
}

static void push_op(int op, float a, float b, float c, float d)
{
    if (g_nops >= MAXOPS) { g_overflow = 1; return; }
    GLOP *o = &g_ops[g_nops++];
    o->op = op; o->a = a; o->b = b; o->c = c; o->d = d;
}

static void WINAPI h_glEnd(void)
{
    if (!g_inbatch) { o_glEnd(); return; }
    DWORD ra_end = (DWORD)__builtin_return_address(0);
    g_inbatch = 0;
    double w = *(int *)0x5392f8, h = *(int *)0x5392fc;
    double w43 = h * 4.0 / 3.0, extra = w - w43;
    float minx = 1e30f, maxx = -1e30f;
    for (int i = 0; i < g_nops; i++)
        if (g_ops[i].op == OP_V) {
            if (g_ops[i].a < minx) minx = g_ops[i].a;
            if (g_ops[i].a > maxx) maxx = g_ops[i].a;
        }
    float off = 0;
    if (extra > 0 && maxx >= minx && (maxx - minx) < w * 0.98) {
        if (g_l2d == L2D_HUD) {
            double cx = (minx + maxx) * 0.5;
            if (fabs(cx - w43 * 0.5) < w43 * 0.03 || ra_end == 0x446d42) off = (float)(extra * 0.5);  /* 0x446d42: markers on the progress bar */
            else off = cx < w43 * 0.5 ? 0 : (float)extra;
        } else {
            off = (float)(extra * 0.5);
        }
    }
    if (g_dbg_drive >= 2 && (maxx - minx) > w * 0.5) { static DWORD sr[64]; static int ns; int q; for (q = 0; q < ns && sr[q] != ra_end; q++) {} if (q == ns && ns < 64) { if (g_dbg_drive != 4) sr[ns++] = ra_end; float mny = 1e30f, mxy = -1e30f; for (int qi = 0; qi < g_nops; qi++) if (g_ops[qi].op == OP_V) { if (g_ops[qi].b < mny) mny = g_ops[qi].b; if (g_ops[qi].b > mxy) mxy = g_ops[qi].b; } mlog("big batch ra=%08lx n=%d x=%d..%d y=%d..%d l2d=%d", ra_end, g_nops, (int)minx, (int)maxx, (int)mny, (int)mxy, g_l2d); } }
    /* full-screen menu images (intro, comic, loading screens): squeeze to 4:3 */
    float sq = 1.0f;
    if (extra > 0 && g_l2d == L2D_MENU && minx <= 1 && maxx >= w - 1) {
        int tex = 0;
        for (int i = 0; i < g_nops; i++) if (g_ops[i].op == OP_TC) { tex = 1; break; }
        if (tex) { sq = (float)(w43 / w); off = (float)(extra * 0.5); }
    }
    /* image sized from screen width (comic: height = width*3/4, runs off the
       bottom of the screen): also squeeze vertically about the top edge */
    float sqy = 1.0f;
    if (sq != 1.0f) {
        float mny = 1e30f, mxy = -1e30f;
        for (int i = 0; i < g_nops; i++) if (g_ops[i].op == OP_V) { if (g_ops[i].b < mny) mny = g_ops[i].b; if (g_ops[i].b > mxy) mxy = g_ops[i].b; }
        if (mxy - mny > h * 1.05) sqy = sq;
    }
    o_glBegin(g_bmode);
    for (int i = 0; i < g_nops; i++) {
        GLOP *o = &g_ops[i];
        switch (o->op) {
        case OP_V:  o_glVertex3f(o->a * sq + off, sqy != 1.0f ? (float)(h - (h - o->b) * sqy) : o->b, o->c); break;
        case OP_TC: o_glTexCoord2f(o->a, o->b); break;
        case OP_C4: o_glColor4f(o->a, o->b, o->c, o->d); break;
        case OP_N:  { float n[3] = { o->a, o->b, o->c }; o_glNormal3fv(n); } break;
        }
    }
    o_glEnd();
}

#define VTX(x, y, z) do { if (g_inbatch) { push_op(OP_V, (float)(x), (float)(y), (float)(z), 0); return; } } while (0)
static void WINAPI h_glVertex2d(double x, double y) { VTX(x, y, 0); o_glVertex2d(x, y); }
static void WINAPI h_glVertex3d(double x, double y, double z) { VTX(x, y, z); o_glVertex3d(x, y, z); }
static void WINAPI h_glVertex2i(int x, int y) { VTX(x, y, 0); o_glVertex2i(x, y); }
static void WINAPI h_glVertex2f(float x, float y) { VTX(x, y, 0); o_glVertex2f(x, y); }
static void WINAPI h_glVertex3f(float x, float y, float z) { VTX(x, y, z); o_glVertex3f(x, y, z); }
static void WINAPI h_glVertex3fv(const float *v) { VTX(v[0], v[1], v[2]); o_glVertex3fv(v); }
static void WINAPI h_glTexCoord2f(float s, float t)
{ if (g_inbatch) { push_op(OP_TC, s, t, 0, 0); return; } o_glTexCoord2f(s, t); }
static void WINAPI h_glColor4d(double r, double g, double b, double a)
{ if (g_inbatch) { push_op(OP_C4, (float)r, (float)g, (float)b, (float)a); return; } o_glColor4d(r, g, b, a); }
static void WINAPI h_glColor3d(double r, double g, double b)
{ if (g_inbatch) { push_op(OP_C4, (float)r, (float)g, (float)b, 1.0f); return; } o_glColor3d(r, g, b); }
static void WINAPI h_glColor4f(float r, float g, float b, float a)
{ if (g_inbatch) { push_op(OP_C4, r, g, b, a); return; } o_glColor4f(r, g, b, a); }
static void WINAPI h_glColor3f(float r, float g, float b)
{ if (g_inbatch) { push_op(OP_C4, r, g, b, 1.0f); return; } o_glColor3f(r, g, b); }
static void WINAPI h_glNormal3fv(const float *v)
{ if (g_inbatch) { push_op(OP_N, v[0], v[1], v[2], 0); return; } o_glNormal3fv(v); }

/* [Debug] DrawCount=1: draw calls per frame in the log */
typedef void (WINAPI *PFN_DE)(unsigned, int, unsigned, const void *);
static PFN_DE o_glDrawElements;
static volatile LONG g_dc;
static void WINAPI h_glDrawElements(unsigned m, int n, unsigned t, const void *i) { g_dc++; o_glDrawElements(m, n, t, i); }
typedef void (WINAPI *PFN_DA)(unsigned, int, int);
static PFN_DA o_glDrawArrays;
static void WINAPI h_glDrawArrays(unsigned m, int f, int n) { g_dc++; o_glDrawArrays(m, f, n); }
typedef void (WINAPI *PFN_DRE)(unsigned, unsigned, unsigned, int, unsigned, const void *);
static PFN_DRE o_dre;
static void WINAPI h_dre(unsigned m, unsigned s, unsigned e, int n, unsigned t, const void *i) { g_dc++; o_dre(m, s, e, n, t, i); }
typedef void (WINAPI *PFN_CL)(unsigned);
static PFN_CL o_glCallList;
static volatile LONG g_dl;
static int g_l2d_dummy;
static float g_cull_c = 0.5f; static int g_cull_pct;
/* Off-screen culling (0x46f550) is computed for 4:3: constants 0.94/-0.94
   (sideways frame corner rays) and 0.5 (plane tilt). On a wide screen objects
   near the edges vanished and popped in when turning. */
static float g_side_p = 0.94f, g_side_m = -0.94f;
static void update_cull(void)
{
    double ww = *(int *)0x5392f8, hh = *(int *)0x5392fc;
    double r = (hh > 0 && ww * 3 > hh * 4) ? ww / hh / (4.0 / 3.0) : 1.0;
    double s = 1.3 * r; if (s > 1.8) s = 1.8;
    g_side_p = (float)(0.94 * s); g_side_m = -g_side_p;
    g_cull_c = g_cull_pct > 0 ? (float)(0.5 * g_cull_pct / 100.0) : 5.0f;
}
static int g_drawcount;
static void drawcount_tick(void)
{
    if (!g_drawcount) return;
    void **pp = (void **)0x4f99a4;
    if (*pp && *pp != (void *)h_dre) { o_dre = (PFN_DRE)*pp; *pp = (void *)h_dre; mlog("DrawCount: hooked pointer 0x4f99a4"); }
    static DWORD fr, t0; static LONG acc, accl;
    acc += g_dc; accl += g_dl; g_dc = 0; g_dl = 0; fr++;
    if (!t0) t0 = GetTickCount();
    if (GetTickCount() - t0 > 2000 && fr) { mlog("fps %ld, draws/frame %ld, lists/frame %ld, c=%d/100", (LONG)(fr * 1000 / (GetTickCount() - t0)), acc / (LONG)fr, accl / (LONG)fr, (int)(g_cull_c * 100)); acc = 0; accl = 0; fr = 0; t0 = GetTickCount(); }
}
static void WINAPI h_gluPerspective(double fovy, double aspect, double zn, double zf)
{
    g_l2d = L2D_OFF;
    o_gluPerspective(fovy, aspect, zn, zf);
}

static volatile DWORD g_heartbeat;
static void WINAPI h_glOrtho(double l, double r, double b, double t, double n, double f)
{
    g_heartbeat = GetTickCount();
    /* who called the 2D setup (0x4449c0)? Full-screen 3D compositing
       (0x44bfdf, 0x44c0c3, 0x44c178, 0x44c298) is left unchanged. */
    DWORD caller = 0;
    {
        static const DWORD known[8] = { 0x44bfdf, 0x44c0c3, 0x44c178, 0x44c298,
                                        0x44c5a4, 0x4581fa, 0x458312, 0x45ad70 };
        DWORD *sp = (DWORD *)__builtin_frame_address(0);
        for (int i = 2; i < 96 && !caller; i++)
            for (int k = 0; k < 8; k++)
                if (sp[i] == known[k]) { caller = known[k]; break; }
    }
    int composite = caller == 0x44bfdf || caller == 0x44c0c3 || caller == 0x44c178 || caller == 0x44c298;
    if (caller == 0x44c5a4 || caller == 0) {
        { static DWORD fr, t0; static LONG acc; if (g_dc) { acc += g_dc; g_dc = 0; fr++; } if (!t0) t0 = GetTickCount(); if (GetTickCount() - t0 > 3000 && fr) { mlog("draws/frame %ld", acc / (LONG)fr); acc = 0; fr = 0; t0 = GetTickCount(); } }
    }
    update_cull();
    if (g_hudfix) update_scale_const();
    g_l2d = composite ? L2D_OFF : (caller == 0x44c5a4 ? L2D_HUD : L2D_MENU);
    if (caller == 0x44c5a4) g_last_hud = GetTickCount();
    o_glOrtho(l, r, b, t, n, f);
}

/* race HUD (0x445d90) is drawn after 3D compositing, without a new glOrtho */
__attribute__((used, noinline)) void hud_begin(void) { g_frame++; drawcount_tick(); g_last_hud = GetTickCount(); g_heartbeat = g_last_hud; if (g_hudfix) { update_scale_const(); g_l2d = L2D_HUD; } }
__attribute__((used, noinline)) void hud_end(void)   { g_l2d = L2D_OFF; }
__attribute__((used)) DWORD p_hud_fn = 0x445d90;
void hud_thunk(void);
__asm__(
    ".globl _hud_thunk\n"
    "_hud_thunk:\n"
    "  pushal\n"
    "  pushfl\n"
    "  call _hud_begin\n"
    "  popfl\n"
    "  popal\n"
    "  call *_p_hud_fn\n"
    "  pushal\n"
    "  pushfl\n"
    "  call _hud_end\n"
    "  popfl\n"
    "  popal\n"
    "  ret\n"
);

/* Text: start position via glTranslated (first call in each of the 9 text
   functions), then glCallList per glyph. Only the start is shifted. */
typedef void (WINAPI *PFN_TD)(double, double, double);
static PFN_TD o_glTranslated;
static PFN_U o_glNewList; static PFN_V o_glEndList;
static void WINAPI h_glCallList(unsigned l) { if (g_l2d == L2D_OFF && !g_inlist) g_dl++; o_glCallList(l); }
static void WINAPI h_glNewList(unsigned l, unsigned m) { g_inlist = 1; ((void (WINAPI *)(unsigned, unsigned))o_glNewList)(l, m); }
static void WINAPI h_glEndList(void) { g_inlist = 0; o_glEndList(); }
static void WINAPI h_glTranslated(double x, double y, double z)
{
    if (layout_active() && !g_inlist) {
        DWORD ra = (DWORD)__builtin_return_address(0);
        static const DWORD starts[9] = { 0x444c03, 0x444e03, 0x444f76, 0x445183, 0x445397,
                                         0x4455ff, 0x445816, 0x445972, 0x445ac2 };
        for (int k = 0; k < 9; k++) if (ra == starts[k]) {
            double w = *(int *)0x5392f8, h = *(int *)0x5392fc;
            double w43 = h * 4.0 / 3.0, ex = w - w43;
            if (ex > 0) {
                /* HUD: the game itself anchors text to the left/right edge (x from w) */
                if (g_l2d != L2D_HUD) x += ex * 0.5;
                else {
                    /* x from the text function argument (game [ebp+0xc]): text placed from the
                       real width (x >= 4:3) stays, text in the right half of 4:3 -> right edge */
                    int *gebp = *(int **)__builtin_frame_address(0);
                    int a = gebp ? gebp[3] : (int)x;
                    if (a > w43 * 0.5 && a < w43) x += ex;
                }
            }
            break;
        }
    }
    o_glTranslated(x, y, z);
}
/* Menu mouse: the game reads GetCursorPos (0x453c57) and compares it with
   element positions measured from the left edge; the menu is shifted by half
   the extra width, so the mouse is shifted the same amount the other way. */
typedef BOOL (WINAPI *PFN_GCP)(POINT *);
static PFN_GCP o_GetCursorPos;
static BOOL WINAPI h_GetCursorPos(POINT *p)
{
    BOOL r = o_GetCursorPos(p);
    if (r && g_hudfix && g_l2d == L2D_MENU && (DWORD)__builtin_return_address(0) == 0x453c59) {
        double w = *(int *)0x5392f8, h = *(int *)0x5392fc, ex = w - h * 4.0 / 3.0;
        if (ex > 0) p->x -= (LONG)(ex * 0.5);
    }
    return r;
}
/* Speedometer needles: positioned via glTranslatef (0x44733e, 0x4475b5) */
typedef void (WINAPI *PFN_TF)(float, float, float);
static PFN_TF o_glTranslatef;
static void WINAPI h_glTranslatef(float x, float y, float z)
{
    if (layout_active() && g_l2d == L2D_HUD) {
        DWORD ra = (DWORD)__builtin_return_address(0);
        if (ra == 0x447344 || ra == 0x4475bb) {
            double w = *(int *)0x5392f8, h = *(int *)0x5392fc, w43 = h * 4.0 / 3.0, ex = w - w43;
            if (ex > 0 && x > w43 * 0.5 && x < w43) x += (float)ex;
        }
    }
    o_glTranslatef(x, y, z);
}
/* 3D views in menus (garage, car preview): glViewport at 0x45a840 is measured from the left edge */
typedef void (WINAPI *PFN_VP)(int, int, int, int);
static PFN_VP o_glViewport;
static void WINAPI h_glViewport(int x, int y, int vw, int vh)
{
    if (g_hudfix && (DWORD)__builtin_return_address(0) == 0x45a846) {
        double w = *(int *)0x5392f8, h = *(int *)0x5392fc, ex = w - h * 4.0 / 3.0;
        if (ex > 0) x += (int)(ex * 0.5);
    }
    o_glViewport(x, y, vw, vh);
}
/* Off-screen culling (0x46f550): side planes computed for 4:3.
   The 0.5 factor (0x4efa80) on the forward axis is replaced with our own. */

static void apply_cull_fix(void)
{
    static const BYTE ex[8] = { 0xf3, 0x0f, 0x10, 0x0d, 0x80, 0xfa, 0x4e, 0x00 };
    g_cull_pct = cfg_int("Display", "CullWidthPercent", 0);
    double k = g_cull_pct > 0 ? g_cull_pct / 100.0 : 1.0;
    DWORD a = (DWORD)&g_cull_c;
    BYTE nb[8]; memcpy(nb, ex, 4); memcpy(nb + 4, &a, 4);
    if (patch(0x46f5ee, ex, nb, 8)) mlog("Side culling: %d%% (0 = from aspect ratio)", g_cull_pct);
    {
        static const BYTE e1[8] = { 0xf3, 0x0f, 0x10, 0x05, 0xd0, 0x4d, 0x4e, 0x00 };
        static const BYTE e2[8] = { 0xf3, 0x0f, 0x59, 0x25, 0x90, 0x9b, 0x4e, 0x00 };
        BYTE n1[8], n2[8]; DWORD a1 = (DWORD)&g_side_p, a2 = (DWORD)&g_side_m;
        memcpy(n1, e1, 4); memcpy(n1 + 4, &a1, 4); memcpy(n2, e2, 4); memcpy(n2 + 4, &a2, 4);
        patch(0x46f55f, e1, n1, 8); patch(0x46f5b0, e2, n2, 8);
    }
    update_cull();
}
/* Intro video (DirectShow): the game sizes the video window from IVideoWindow::get_Width/Height,
   which stretched the picture on wide screens. We size it from the real video size. */
static HRESULT __stdcall h_vw_setpos(void *self, long l, long t, long ww, long hh)
{
    void **vt = *(void ***)self;
    static const GUID iid_bv = { 0x56a868b5, 0x0ad4, 0x11ce, { 0xb0, 0x3a, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70 } };
    void *bv = NULL;
    long vw = 0, vh = 0;
    HRESULT (__stdcall *qi)(void *, const GUID *, void **) = (HRESULT (__stdcall *)(void *, const GUID *, void **))vt[0];
    if (qi(self, &iid_bv, &bv) == 0 && bv) {
        void **bt = *(void ***)bv;
        ((HRESULT (__stdcall *)(void *, long *))bt[10])(bv, &vw);
        ((HRESULT (__stdcall *)(void *, long *))bt[11])(bv, &vh);
        ((ULONG (__stdcall *)(void *))bt[2])(bv);
    }
    int sw = *(int *)0x5392f8, sh = *(int *)0x5392fc;
    if (vw > 0 && vh > 0 && sw > 0 && sh > 0) {
        double s = (double)sw / vw; if ((double)sh / vh < s) s = (double)sh / vh;
        ww = (long)(vw * s + 0.5); hh = (long)(vh * s + 0.5);
        l = (sw - ww) / 2; t = (sh - hh) / 2;
        mlog("Intro video: %ldx%ld -> %ldx%ld at %ld,%ld", vw, vh, ww, hh, l, t);
    }
    return ((HRESULT (__stdcall *)(void *, long, long, long, long))vt[39])(self, l, t, ww, hh);
}
/* Lights/glows (type 8): the game tests each one for occlusion with a GL_SAMPLES_PASSED
   query and spins until the result arrives, stalling the CPU until the GPU finishes
   after every light (Neon Chamber: 84% of frame time). One query per object, result from the previous frame. */
typedef void (WINAPI *PFN_GQ)(int, unsigned *);
typedef void (WINAPI *PFN_BQ)(unsigned, unsigned);
typedef void (WINAPI *PFN_EQ)(unsigned);
typedef void (WINAPI *PFN_GQO)(unsigned, unsigned, int *);
#define OCC_N 16384
static struct { void *o; unsigned q; char pend, vis; LONG fr; } occ[OCC_N];
static int g_occ_used;
/* table full (very long race): free the queries and start over */
static void occ_reset(int del)
{
    void (WINAPI *dq)(int, const unsigned *) = *(void (WINAPI **)(int, const unsigned *))0x4f96ac;
    if (del && dq) for (int i = 0; i < OCC_N; i++) if (occ[i].o && occ[i].q) dq(1, &occ[i].q);
    memset(occ, 0, sizeof(occ)); g_occ_used = 0;
}
static PFN_GQ p_genq;
__attribute__((used)) int occl_obj(BYTE *o)
{
    PFN_BQ bq = *(PFN_BQ *)0x4f96b4; PFN_EQ eq = *(PFN_EQ *)0x4f96b8; PFN_GQO gqi = *(PFN_GQO *)0x4f96c0, gqu = *(PFN_GQO *)0x4f96c4;
    if (!p_genq) p_genq = (PFN_GQ)((PROC (WINAPI *)(LPCSTR))GetProcAddress(GetModuleHandleA("opengl32.dll"), "wglGetProcAddress"))("glGenQueriesARB");
    if (!p_genq || !bq || !eq || !gqi || !gqu) return 1;
    {   /* a new race often means a new GL context: old queries do not exist there */
        static HGLRC (WINAPI *gcc)(void); static HGLRC last;
        if (!gcc) gcc = (HGLRC (WINAPI *)(void))GetProcAddress(GetModuleHandleA("opengl32.dll"), "wglGetCurrentContext");
        HGLRC cur = gcc ? gcc() : NULL;
        if (cur != last) { last = cur; occ_reset(0); p_genq = (PFN_GQ)((PROC (WINAPI *)(LPCSTR))GetProcAddress(GetModuleHandleA("opengl32.dll"), "wglGetProcAddress"))("glGenQueriesARB"); if (!p_genq) return 1; }
    }
    /* Neon Chamber has ~1500 lights; the table holds 16384 and is reset at half full */
    if (g_occ_used > OCC_N / 2) occ_reset(1);
    DWORD h = (((DWORD)o >> 4) * 2654435761u) & (OCC_N - 1); int i;
    for (i = 0; i < OCC_N; i++, h = (h + 1) & (OCC_N - 1)) if (occ[h].o == o || !occ[h].o) break;
    if (i == OCC_N) return 1;
    if (!occ[h].o) { occ[h].o = o; p_genq(1, &occ[h].q); occ[h].pend = 0; occ[h].vis = 0; g_occ_used++; }
    if (occ[h].pend) {
        int av = 0; gqi(occ[h].q, 0x8867, &av);
        if (av) { int r = 0; gqu(occ[h].q, 0x8866, &r); occ[h].vis = r != 0; occ[h].pend = 0; }
        else if (g_frame - occ[h].fr > 4) { int r = 0; gqu(occ[h].q, 0x8866, &r); occ[h].vis = r != 0; occ[h].pend = 0; }
    }
    if (!occ[h].pend) {
        bq(0x8914, occ[h].q);
        (*(void (WINAPI **)(unsigned))0x4e228c)(0);
        (*(void (WINAPI **)(const float *))0x4e229c)((const float *)(o + 0x60));
        (*(void (WINAPI **)(void))0x4e2174)();
        eq(0x8914);
        occ[h].pend = 1; occ[h].fr = g_frame;
    }
    return occ[h].vis;
}
__attribute__((used)) DWORD p_occ_up = 0x44a7da, p_occ_down = 0x44a803;
void occl_thunk(void);
__asm__(
    ".globl _occl_thunk\n"
    "_occl_thunk:\n"
    "  pushl %edi\n"
    "  call _occl_obj\n"
    "  addl $4, %esp\n"
    "  testl %eax, %eax\n"
    "  jz 1f\n"
    "  jmp *_p_occ_up\n"
    "1: jmp *_p_occ_down\n"
);
static HANDLE (WINAPI *o_CreateFileA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
static HANDLE WINAPI h_CreateFileA(LPCSTR n, DWORD a, DWORD s, LPSECURITY_ATTRIBUTES sa, DWORD c, DWORD fl, HANDLE t)
{ if (n) { int L = lstrlenA(n); if (L > 4 && !lstrcmpiA(n + L - 4, ".nms")) mlog("file: %s", n); } return o_CreateFileA(n, a, s, sa, c, fl, t); }
static void install_occl_fix(void)
{
    if (!cfg_int("Display", "AsyncLights", 1)) return;
    static const BYTE ex[6] = { 0x8b, 0x15, 0xc0, 0x92, 0x53, 0x00 };
    BYTE nb[6]; nb[0] = 0xe9; *(DWORD *)(nb + 1) = (DWORD)occl_thunk - (0x44a766 + 5); nb[5] = 0x90;
    if (patch(0x44a766, ex, nb, 6)) mlog("Lights: occlusion queries without waiting");
}
static void install_video_fix(void)
{
    static const BYTE ex[6] = { 0xff, 0x93, 0x9c, 0x00, 0x00, 0x00 };
    BYTE nb[6]; DWORD rel = (DWORD)h_vw_setpos - (0x454e6c + 5);
    nb[0] = 0xe8; memcpy(nb + 1, &rel, 4); nb[5] = 0x90;
    patch(0x454e6c, ex, nb, 6);
}
static void install_layout_hooks(void)
{
#define HOOK(slot, var, fn) do { var = *(void **)(slot); if (var) patch_iat(slot, (void *)fn); } while (0)
    HOOK(0x4e228c, *(void **)&o_glBegin, h_glBegin);
    HOOK(0x4e2174, *(void **)&o_glEnd, h_glEnd);
    HOOK(0x4e21bc, *(void **)&o_glVertex2d, h_glVertex2d);
    HOOK(0x4e21cc, *(void **)&o_glVertex3d, h_glVertex3d);
    HOOK(0x4e220c, *(void **)&o_glVertex2i, h_glVertex2i);
    HOOK(0x4e227c, *(void **)&o_glVertex2f, h_glVertex2f);
    HOOK(0x4e2298, *(void **)&o_glVertex3f, h_glVertex3f);
    HOOK(0x4e229c, *(void **)&o_glVertex3fv, h_glVertex3fv);
    HOOK(0x4e2220, *(void **)&o_glTexCoord2f, h_glTexCoord2f);
    HOOK(0x4e21d0, *(void **)&o_glColor4d, h_glColor4d);
    HOOK(0x4e21d4, *(void **)&o_glColor3d, h_glColor3d);
    HOOK(0x4e2290, *(void **)&o_glColor4f, h_glColor4f);
    HOOK(0x4e2294, *(void **)&o_glColor3f, h_glColor3f);
    HOOK(0x4e21c4, *(void **)&o_glNormal3fv, h_glNormal3fv);
    HOOK(0x4e202c, *(void **)&o_gluPerspective, h_gluPerspective);
    HOOK(0x4e2210, *(void **)&o_glTranslated, h_glTranslated);
    g_drawcount = cfg_int("Debug", "DrawCount", 0);
    if (g_drawcount) { HOOK(0x4e20f4, *(void **)&o_CreateFileA, h_CreateFileA); HOOK(0x4e2214, *(void **)&o_glCallList, h_glCallList); HOOK(0x4e21ec, *(void **)&o_glDrawElements, h_glDrawElements); HOOK(0x4e225c, *(void **)&o_glDrawArrays, h_glDrawArrays); }
    HOOK(0x4e2240, *(void **)&o_glViewport, h_glViewport);
    HOOK(0x4e2204, *(void **)&o_glTranslatef, h_glTranslatef);
    HOOK(0x4e22ec, *(void **)&o_GetCursorPos, h_GetCursorPos);
    HOOK(0x4e21b4, *(void **)&o_glNewList, h_glNewList);
    HOOK(0x4e21b8, *(void **)&o_glEndList, h_glEndList);
#undef HOOK
}

/* ------------------------------------------------------------------ */
/* Draw distance. Each level (map\Lxx.ini) has Cut, CutSprite and the */
/* D00..D09 table; the game multiplies them by 0.75/0.8/1.0 (gfxlevel) */
/* from 0x4f91f0. We replace that multiplier and push the fog back.   */
/* ------------------------------------------------------------------ */
static int patch(DWORD va, const void *expect, const void *data, int n);
static void patch_iat(DWORD slot, void *fn);
static float g_dd_mul = 4.0f;
static float g_fog_mul = 4.0f;
typedef void (WINAPI *PFN_FOGF)(unsigned, float);
static PFN_FOGF o_glFogf;
static void WINAPI h_glFogf(unsigned pname, float v)
{
    if (pname == 0x0B63 /* GL_FOG_START */ || pname == 0x0B64 /* GL_FOG_END */) v *= g_fog_mul;
    o_glFogf(pname, v);
}

static void apply_draw_distance(void)
{
    static const BYTE e1[8] = { 0xf3, 0x0f, 0x10, 0x05, 0xf0, 0x91, 0x4f, 0x00 };
    static const BYTE e2[8] = { 0xf3, 0x0f, 0x59, 0x05, 0xf0, 0x91, 0x4f, 0x00 };
    if (g_dd_mul != 1.0f) {
        DWORD a = (DWORD)&g_dd_mul;
        if (memcmp((void *)0x4678b7, e1, 8) == 0 && memcmp((void *)0x46796c, e2, 8) == 0) {
            patch(0x4678bb, NULL, &a, 4);
            patch(0x467970, NULL, &a, 4);
            mlog("Draw distance: x%d%% (instead of the graphics quality setting)", (int)(g_dd_mul * 100));
        }
    }
    if (g_fog_mul != 1.0f) {
        o_glFogf = *(PFN_FOGF *)0x4e2170;
        if (o_glFogf) patch_iat(0x4e2170, (void *)h_glFogf);
        mlog("Fog: x%d%%", (int)(g_fog_mul * 100));
    }
}
/* ------------------------------------------------------------------ */
/* DirectInput: block car controls while free cam is on              */
/* ------------------------------------------------------------------ */
typedef HRESULT (WINAPI *PFN_CREATEDEV)(void *, const GUID *, void **, void *);
typedef HRESULT (WINAPI *PFN_GETSTATE)(void *, DWORD, void *);
typedef HRESULT (WINAPI *PFN_GETDATA)(void *, DWORD, void *, DWORD *, DWORD);
static PFN_CREATEDEV o_CreateDevice;
static PFN_GETSTATE  o_GetDeviceState;
static PFN_GETDATA   o_GetDeviceData;

static HRESULT WINAPI h_GetDeviceState(void *self, DWORD cb, void *data)
{
    HRESULT hr = o_GetDeviceState(self, cb, data);
    if ((g_dbg_drive == 1 || g_dbg_drive == 3 || g_dbg_drive == 5) && cb == 256 && data && !fc_on) {
        if (FAILED(hr)) { memset(data, 0, cb); hr = 0; }
        /* [Debug] AutoDrive=1: test driving (throttle + turns), Enter every 2 s in menus */
        BYTE *k = (BYTE *)data; DWORD t = GetTickCount();
        if (GetTickCount() - g_last_hud < 500) {
            if (g_dbg_drive != 5) k[0xC8] = 0x80; else return hr;
            DWORD ph = (t / 700) % 4;
            if (ph == 1) k[0xCB] = 0x80; else if (ph == 3) k[0xCD] = 0x80;
        } else if (g_dbg_drive == 3 || g_dbg_drive == 5) { if ((t % 9000) < 120) k[0x1C] = 0x80; }
        else if ((t % 4000) < 120) k[0x1C] = 0x80;
        else if ((t % 4000) >= 2000 && (t % 4000) < 2120) k[0x01] = 0x80;
    }
    if (fc_on && data && SUCCEEDED(hr)) {
        BYTE *b = (BYTE *)data;
        for (DWORD i = 0; i < cb; i++) b[i] = 0;
        if (cb == 80 || cb == 272) {   /* joystick: centre the axes */
            LONG *l = (LONG *)data;
            for (int i = 0; i < 8; i++) l[i] = 32767;
        }
    }
    return hr;
}

static HRESULT WINAPI h_GetDeviceData(void *self, DWORD cbo, void *rgdod, DWORD *inout, DWORD flags)
{
    HRESULT hr = o_GetDeviceData(self, cbo, rgdod, inout, flags);
    if (fc_on && inout && SUCCEEDED(hr) && !(flags & 1 /* DIGDD_PEEK */)) *inout = 0;
    return hr;
}

static void vt_patch(void **vt, int idx, void *fn, void **orig)
{
    if (vt[idx] == fn) return;
    DWORD old;
    VirtualProtect(&vt[idx], sizeof(void *), PAGE_EXECUTE_READWRITE, &old);
    if (!*orig) *orig = vt[idx];
    vt[idx] = fn;
    VirtualProtect(&vt[idx], sizeof(void *), old, &old);
}

static HRESULT WINAPI h_CreateDevice(void *self, const GUID *g, void **dev, void *outer)
{
    HRESULT hr = o_CreateDevice(self, g, dev, outer);
    if (SUCCEEDED(hr) && dev && *dev) {
        void **vt = *(void ***)*dev;
        vt_patch(vt, 9,  (void *)h_GetDeviceState, (void **)&o_GetDeviceState);
        vt_patch(vt, 10, (void *)h_GetDeviceData,  (void **)&o_GetDeviceData);
    }
    return hr;
}

static void hook_dinput(void *di)
{
    void **vt = *(void ***)di;
    vt_patch(vt, 3, (void *)h_CreateDevice, (void **)&o_CreateDevice);
    mlog("DirectInput hooked");
}

/* ------------------------------------------------------------------ */
/* in-memory patches                                                  */
/* ------------------------------------------------------------------ */
static int patch(DWORD va, const void *expect, const void *data, int n)
{
    BYTE *p = (BYTE *)va;
    if (expect && memcmp(p, expect, n) != 0) {
        mlog("ERROR: unexpected bytes at %08lx - different RTF.exe version? patch skipped", va);
        return 0;
    }
    DWORD old;
    VirtualProtect(p, n, PAGE_EXECUTE_READWRITE, &old);
    memcpy(p, data, n);
    VirtualProtect(p, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, n);
    return 1;
}

static void patch_iat(DWORD slot, void *fn)
{
    DWORD old;
    VirtualProtect((void *)slot, 4, PAGE_READWRITE, &old);
    *(void **)slot = fn;
    VirtualProtect((void *)slot, 4, old, &old);
}

/* addresses in RTF.exe (build of 2005-02-28, 1 097 728 bytes) */
#define IAT_CreateWindowExA 0x4e22bc
#define IAT_SetWindowPos    0x4e22c0
#define IAT_gluLookAt       0x4e2024
#define ADDR_FS_JNE         0x454551   /* jne -> full-screen path           */
#define ADDR_RES_JA         0x415fb3   /* ja -> default case (800x600)      */
#define ADDR_RES_W          0x416004   /* imm32 width in the default case   */
#define ADDR_RES_H          0x41600e   /* imm32 height                      */

typedef HWND (WINAPI *PFN_CWEX)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
typedef BOOL (WINAPI *PFN_SWP)(HWND, HWND, int, int, int, int, UINT);
static PFN_CWEX o_CreateWindowExA;
static PFN_SWP  o_SetWindowPos;
static HWND g_hwnd;

static DWORD win_style(void)
{
    if (g_mode == MODE_BORDERLESS) return WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    return WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
}

static HWND WINAPI h_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR name, DWORD style, int x, int y,
                                     int w, int h, HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    /* the game creates its windowed-mode window with style WS_CLIPCHILDREN (0x02000000) */
    if (g_mode != MODE_FULLSCREEN && style == 0x02000000) {
        style = win_style();
        mlog("CreateWindowExA: window style -> %08lx", style);
    }
    HWND r = o_CreateWindowExA(ex, cls, "Road to Fame", style, x, y, w, h, parent, menu, inst, param);
    if (!g_hwnd) g_hwnd = r;
    return r;
}

static BOOL WINAPI h_SetWindowPos(HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    if (g_mode != MODE_FULLSCREEN && hwnd == g_hwnd) {
        int cw = *(int *)0x5392f8, ch = *(int *)0x5392fc;
        RECT r = { 0, 0, cw, ch };
        DWORD st = (DWORD)GetWindowLongA(hwnd, GWL_STYLE);
        AdjustWindowRectEx(&r, st, FALSE, (DWORD)GetWindowLongA(hwnd, GWL_EXSTYLE));
        int ww = r.right - r.left, wh = r.bottom - r.top;
        RECT area;
        if (g_mode == MODE_BORDERLESS) {
            area.left = 0; area.top = 0;
            area.right = GetSystemMetrics(SM_CXSCREEN); area.bottom = GetSystemMetrics(SM_CYSCREEN);
        } else {
            SystemParametersInfoA(SPI_GETWORKAREA, 0, &area, 0);
        }
        x = area.left + ((area.right - area.left) - ww) / 2;
        y = area.top + ((area.bottom - area.top) - wh) / 2;
        if (g_mode == MODE_WINDOW && y < area.top) y = area.top;   /* keep the title bar visible */
        mlog("SetWindowPos: client %dx%d, window %dx%d at %d,%d", cw, ch, ww, wh, x, y);
        return o_SetWindowPos(hwnd, after, x, y, ww, wh, flags);
    }
    return o_SetWindowPos(hwnd, after, x, y, cx, cy, flags);
}

static void apply_patches(void)
{
    /* exe version check: known bytes in several places */
    static const BYTE fs_jne[6] = { 0x0f, 0x85, 0xa8, 0x00, 0x00, 0x00 };
    static const BYTE res_ja[2] = { 0x77, 0x49 };
    static const BYTE res_w[4]  = { 0x20, 0x03, 0x00, 0x00 };
    static const BYTE res_h[4]  = { 0x58, 0x02, 0x00, 0x00 };

    apply_draw_distance();
    apply_cull_fix();
    install_video_fix();
    install_occl_fix();
    update_font_consts(g_w, g_h);
    o_glOrtho = *(PFN_ORTHO *)0x4e221c;
    if (g_hudfix) {
        /* HUD draw call (0x445d90) after 3D compositing */
        static const BYTE c1[5] = { 0xe8, 0x54, 0x98, 0xff, 0xff };
        BYTE nc[5]; DWORD rel = (DWORD)hud_thunk - (0x44c537 + 5);
        nc[0] = 0xe8; memcpy(nc + 1, &rel, 4);
        patch(0x44c537, c1, nc, 5);
        install_layout_hooks();
    }
    if (o_glOrtho) patch_iat(0x4e221c, (void *)h_glOrtho);
    o_gluLookAt = *(PFN_LOOKAT *)IAT_gluLookAt;
    if (o_gluLookAt) patch_iat(IAT_gluLookAt, (void *)h_gluLookAt);

    if (g_mode != MODE_FULLSCREEN) {
        static const BYTE nop6[6] = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
        if (patch(ADDR_FS_JNE, fs_jne, nop6, 6)) {
            o_CreateWindowExA = *(PFN_CWEX *)IAT_CreateWindowExA;
            o_SetWindowPos    = *(PFN_SWP *)IAT_SetWindowPos;
            patch_iat(IAT_CreateWindowExA, (void *)h_CreateWindowExA);
            patch_iat(IAT_SetWindowPos, (void *)h_SetWindowPos);
            mlog("Mode: %s", g_mode == MODE_WINDOW ? "window" : "borderless window");
        }
    } else {
        mlog("Mode: full screen (original)");
    }

    if (g_w > 0 && g_h > 0) {
        static const BYTE jmp[2] = { 0xeb, 0x49 };
        if (memcmp((void *)ADDR_RES_W, res_w, 4) == 0 && memcmp((void *)ADDR_RES_H, res_h, 4) == 0 &&
            patch(ADDR_RES_JA, res_ja, jmp, 2)) {
            patch(ADDR_RES_W, NULL, &g_w, 4);
            patch(ADDR_RES_H, NULL, &g_h, 4);
            mlog("Resolution: %dx%d (the in-game setting is ignored)", g_w, g_h);
        } else {
            mlog("ERROR: cannot set the resolution (different exe version?)");
        }
    } else {
        mlog("Resolution: from the game menu");
    }
}

/* ------------------------------------------------------------------ */
/* ------------------------------------------------------------------ */
/* Hang and crash diagnostics, written to rtf_mod.log                */
/* ------------------------------------------------------------------ */
static DWORD g_main_tid;
static void log_stack(const DWORD *sp, int n)
{
    char buf[512]; int len = 0, cnt = 0;
    len += wsprintfA(buf + len, "  stos:");
    for (int i = 0; i < n && cnt < 24; i++) {
        DWORD v;
        if (IsBadReadPtr(sp + i, 4)) break;
        v = sp[i];
        if (v >= 0x401000 && v < 0x4e2000) { len += wsprintfA(buf + len, " %08lx", v); cnt++; }
    }
    mlog("%s", buf);
}
static void log_mem(void)
{
    MEMORYSTATUSEX ms; ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms))
        mlog("  memory: %lu MB used of %lu MB game address space", (DWORD)((ms.ullTotalVirtual - ms.ullAvailVirtual) >> 20), (DWORD)(ms.ullTotalVirtual >> 20));
}
static LONG CALLBACK veh(EXCEPTION_POINTERS *ep)
{
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    static int n;
    if ((code == 0xC0000005 || code == 0xC00000FD || code == 0xC0000094 || code == 0xC000001D) && n < 8) {
        n++;
        CONTEXT *cx = ep->ContextRecord;
        mlog("EXCEPTION %08lx at %08lx (eax=%08lx ebx=%08lx ecx=%08lx edx=%08lx esi=%08lx edi=%08lx esp=%08lx ebp=%08lx)",
             code, (DWORD)ep->ExceptionRecord->ExceptionAddress, cx->Eax, cx->Ebx, cx->Ecx, cx->Edx, cx->Esi, cx->Edi, cx->Esp, cx->Ebp);
        if (code == 0xC0000005)
            mlog("  %s of address %08lx", ep->ExceptionRecord->ExceptionInformation[0] ? "write" : "read",
                 (DWORD)ep->ExceptionRecord->ExceptionInformation[1]);
        {   HMODULE m = NULL; char mn[MAX_PATH] = "?";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   (LPCSTR)ep->ExceptionRecord->ExceptionAddress, &m) && m) GetModuleFileNameA(m, mn, MAX_PATH);
            mlog("  module: %s +%08lx, thread %s", mn, (DWORD)ep->ExceptionRecord->ExceptionAddress - (DWORD)m,
                 GetCurrentThreadId() == g_main_tid ? "game" : "other (e.g. graphics driver)"); }
        log_mem();
        log_stack((const DWORD *)cx->Esp, 2048);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
static DWORD WINAPI watchdog(LPVOID p)
{
    (void)p;
    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, g_main_tid);
    int reported = 0;
    for (;;) {
        Sleep(1000);
        DWORD hb = g_heartbeat;
        static DWORD memt;
        if (g_dbg_drive) *(volatile BYTE *)0x542f15 = 1;   /* [Debug]: keep the game running without focus */
        if (hb && GetTickCount() - memt > 30000) { memt = GetTickCount(); log_mem(); }
        if (!hb || !th) continue;
        if (*(volatile BYTE *)0x542f15 == 0) { reported = 0; continue; }   /* window inactive: the game waits on purpose */
        DWORD age = GetTickCount() - hb;
        if (age < 4000) { reported = 0; continue; }
        if (reported >= 6) continue;
        reported++;
        CONTEXT cx; cx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (SuspendThread(th) != (DWORD)-1) {
            if (GetThreadContext(th, &cx)) {
                mlog("HANG? no frame for %lu ms, game thread at %08lx (esp=%08lx ebp=%08lx eax=%08lx ecx=%08lx esi=%08lx edi=%08lx)",
                     age, cx.Eip, cx.Esp, cx.Ebp, cx.Eax, cx.Ecx, cx.Esi, cx.Edi);
                log_stack((const DWORD *)cx.Esp, 4096);
            }
            ResumeThread(th);
        }
    }
    return 0;
}
/* [Debug] Profile=1: sample the game thread every ~1 ms during a race, ranking in the log */
#define PROF_N 4096
static DWORD prof_key[PROF_N], prof_cnt[PROF_N];
static void prof_add(DWORD k)
{
    DWORD h = (k * 2654435761u) & (PROF_N - 1);
    for (int i = 0; i < PROF_N; i++, h = (h + 1) & (PROF_N - 1)) {
        if (prof_key[h] == k) { prof_cnt[h]++; return; }
        if (!prof_key[h]) { prof_key[h] = k; prof_cnt[h] = 1; return; }
    }
}
static DWORD WINAPI profiler(LPVOID p)
{
    (void)p;
    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, g_main_tid);
    { HMODULE wm = LoadLibraryA("winmm.dll"); UINT (WINAPI *tbp)(UINT) = wm ? (UINT (WINAPI *)(UINT))GetProcAddress(wm, "timeBeginPeriod") : NULL; if (tbp) tbp(1); }
    DWORD total = 0, t0 = 0;
    for (;;) {
        Sleep(1);
        if (GetTickCount() - g_last_hud > 300) continue;   /* races only */
        if (!t0) t0 = GetTickCount();
        CONTEXT cx; cx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (SuspendThread(th) == (DWORD)-1) continue;
        DWORD key = 0, mod = 0;
        if (GetThreadContext(th, &cx)) {
            if (cx.Eip >= 0x401000 && cx.Eip < 0x4e2000) key = cx.Eip & ~0x3f;
            else {
                const DWORD *sp = (const DWORD *)cx.Esp;
                for (int i = 0; i < 512; i++) {
                    if (IsBadReadPtr(sp + i, 4)) break;
                    DWORD r = sp[i]; if (r >= 0x401006 && r < 0x4e2000) { const BYTE *q = (const BYTE *)r; if (q[-5] == 0xe8 || (q[-6] == 0xff && (q[-5] & 0x38) == 0x10) || (q[-2] == 0xff && (q[-1] & 0x38) == 0x10) || (q[-3] == 0xff && (q[-2] & 0x38) == 0x10)) { key = r | 0x80000000; break; } }
                }
                HMODULE m = NULL;
                if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)cx.Eip, &m)) mod = (DWORD)m;
            }
        }
        ResumeThread(th);
        if (key) prof_add(key);
        if (mod) prof_add(0x40000000 | (mod >> 16));
        if (++total >= 8000) break;
    }
    mlog("PROFILE: %lu samples in %lu ms (key with bit 80000000 = return address into the game from system/driver code, 4000xxxx = module)", total, GetTickCount() - t0);
    for (int r = 0; r < 40; r++) {
        int best = -1;
        for (int i = 0; i < PROF_N; i++) if (prof_key[i] && (best < 0 || prof_cnt[i] > prof_cnt[best])) best = i;
        if (best < 0) break;
        char mn[MAX_PATH] = "";
        if ((prof_key[best] & 0xc0000000) == 0x40000000) GetModuleFileNameA((HMODULE)((prof_key[best] & 0xffff) << 16), mn, MAX_PATH);
        mlog("  %08lx  %lu (%lu%%) %s", prof_key[best], prof_cnt[best], prof_cnt[best] * 100 / total, mn);
        prof_cnt[best] = 0; prof_key[best] = 0xffffffff;
    }
    return 0;
}
static void start_diagnostics(void)
{
    g_main_tid = GetCurrentThreadId();
    AddVectoredExceptionHandler(1, veh);
    CreateThread(NULL, 0, watchdog, NULL, 0, NULL);
    if (cfg_int("Debug", "Profile", 0)) CreateThread(NULL, 0, profiler, NULL, 0, NULL);
}
BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID res)
{
    (void)res;
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(inst);

    GetModuleFileNameA(NULL, g_dir, MAX_PATH);
    char *s = g_dir + lstrlenA(g_dir);
    while (s > g_dir && s[-1] != '\\') --s;
    *s = 0;
    wsprintfA(g_ini, "%srtf_mod.ini", g_dir);

    {   /* no Windows DPI scaling (sharp image at 125%/150%) */
        HMODULE u = GetModuleHandleA("user32.dll");
        BOOL (WINAPI *dpi)(void) = u ? (BOOL (WINAPI *)(void))GetProcAddress(u, "SetProcessDPIAware") : NULL;
        if (dpi) dpi();
    }

    g_log  = cfg_int("Mod", "Log", 1);
    g_mode = cfg_int("Display", "Mode", MODE_WINDOW);
    g_w    = cfg_int("Display", "Width", 0);
    g_h    = cfg_int("Display", "Height", 0);
    if (g_w == -1 || g_h == -1) {          /* -1 = desktop resolution */
        g_w = GetSystemMetrics(SM_CXSCREEN);
        g_h = GetSystemMetrics(SM_CYSCREEN);
    }

    if (cfg_int("Mod", "CrashLog", 1)) start_diagnostics();
    g_hudfix     = cfg_int("Display", "HudFix", 1);
    g_dd_mul     = cfg_int("Display", "DrawDistancePercent", 400) / 100.0f;
    g_fog_mul    = cfg_int("Display", "FogDistancePercent", 400) / 100.0f;
    fc_key       = cfg_int("FreeCam", "Key", VK_F8);
    fc_speed_mul = cfg_int("FreeCam", "SpeedPercent", 100) / 100.0;
    fc_sens      = cfg_int("FreeCam", "MouseSensitivity", 15) / 100.0;
    fc_invert    = cfg_int("FreeCam", "InvertMouseY", 0);
    g_dbg_sec = cfg_int("Debug", "AutoFreeCamSec", 0);
    g_dbg_yaw = cfg_int("Debug", "AutoYawDeg", 0);
    g_dbg_up  = cfg_int("Debug", "AutoUp", 0);
    g_dbg_drive = cfg_int("Debug", "AutoDrive", 0);
    QueryPerformanceFrequency(&fc_freq);

    mlog("=== rtf_mod start ===");
    apply_patches();
    return TRUE;
}
