/* BetterWiperBlades for GTA VI: a live slider for the streaks that wipers leave on the glass.
 * Created by Sheets and Claude. Open source, MIT License: see LICENSE.
 *
 * How it works
 *   1. The mod is loaded before the game. It waits for the game, then finds the graphics device through the objects the
 *      game keeps in its own data (the game image has no import table to hook).
 *   2. While the game loads, it watches the device build its pipelines. The one built from the wiper-mask pixel shader
 * is built ten more times, once for each step of the slider, from edited copies made in memory (shader_edit.c). Then
 * the device's own functions are put back.
 *   3. While the slider is below 100, the drawing call that picks a pipeline swaps the game's for the chosen step. At
 * 100 every drawing call is the game's own again. Nothing on disk is changed but BetterWiperBlades.ini and .log. If
 * anything isn't recognised, the game is left alone. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include "../third_party/kerosene/kerosene_addon.h"
#include "shader_edit.h"
#define VERSION "1.0.0"
static wchar_t g_dir[MAX_PATH];
static FILE* g_log;
static CRITICAL_SECTION g_cs, g_lcs, g_ics;
static volatile LONG g_late, g_refused, g_pct = 100, g_slot = -1, g_hooked, g_nbase, g_swaps, g_dirty, g_armed;
static int step(int p) {
    p = p < 0 ? 0 : p > 100 ? 100 : p;
    return (p + 5) / 10;
}
static void say(const char* f, ...) {
    if (!g_log) return;
    EnterCriticalSection(&g_lcs);
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(g_log, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list a;
    va_start(a, f);
    vfprintf(g_log, f, a);
    va_end(a);
    fputs("\r\n", g_log);
    fflush(g_log);
    LeaveCriticalSection(&g_lcs);
}
/* reads that fail instead of crashing when an address is bad */
static int rd(const void* p, void* o, size_t n) {
    SIZE_T k = 0;
    return ReadProcessMemory(GetCurrentProcess(), p, o, n, &k) && k == n;
}
static int isptr(uint64_t v) {
    return v >= 0x10000 && v < 0x7fffffff0000ull;
}
static int put64(void* p, uint64_t v) {
    DWORD o, x;
    MEMORY_BASIC_INFORMATION m;
    if (!VirtualQuery(p, &m, sizeof m)) return 0;
    if (m.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) {
        InterlockedExchange64((LONG64*)p, (LONG64)v);
        return 1;
    }
    DWORD np = (m.Protect & 0xF0) ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
    if (!VirtualProtect(p, 8, np, &o)) return 0;
    InterlockedExchange64((LONG64*)p, (LONG64)v);
    VirtualProtect(p, 8, o, &x);
    return 1;
}

/* ---- the wiper pipelines: [k] is what the game holds, var[k][s] the same pipeline at each step ---- */
#define MAXB 4
uint64_t bwb_bases[MAXB] = {0xFFFFDEAD00000001ull, 0xFFFFDEAD00000001ull, 0xFFFFDEAD00000001ull, 0xFFFFDEAD00000001ull};
static void* g_var[MAXB][STEPS];
static void* volatile g_ms[8];
/* the pipeline to draw with, for the one the game asked for */
uint64_t bwb_swap(uint64_t p, void* m) {
    for (int k = 0; k < MAXB; k++)
        if (bwb_bases[k] == p) {
            InterlockedIncrement(&g_swaps);
            for (int i = 0; i < 8 && g_ms[i] != m; i++)
                if (!g_ms[i] && !InterlockedCompareExchangePointer((void* volatile*)&g_ms[i], m, 0)) break;
            void* v = g_var[k][step(g_pct)];
            return v ? (uint64_t)v : p;
        }
    return p;
}

typedef struct {
    uint64_t r[4];
    uint64_t idx, ret;
} Ctx; /* saved rcx,rdx,r8,r9 */
typedef struct {
    void** at;
    void *orig, *thunk;
    int slot, kind;
    volatile LONG calls, keep, off;
} Hook; /* one replaced function; kind 0: of the device, 1: of another graphics object */
#define MAXH 6000
static Hook g_h[MAXH];
static LONG g_nh;
static void* g_vt[64];
static int g_nvt;
static unsigned char* g_code;
static size_t g_used;
static uint64_t g_xb, g_xe;
static volatile LONG g_dx;
#define CODE 0x200000
typedef uint64_t(WINAPI* F12)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                              uint64_t, uint64_t, uint64_t);

static int wiper(uint64_t p, int* dx) {
    unsigned char h[28];
    if (!rd((void*)p, h, 28) || memcmp(h, "DXBC", 4)) return 0;
    *dx = 1;
    return *(uint32_t*)(h + 24) == SHADER_SIZE && shader_edit_known(h);
}
typedef struct {
    uint64_t *at[16], old[16];
    int n;
} Locs; /* every place the description names the wiper shader */
static void scan(uint64_t at, int n, int* dx, Locs* l) {
    uint64_t q[512];
    while (n >= 2 && !rd((void*)at, q, n * 8)) n /= 2;
    for (int i = 0; i + 1 < n; i++)
        if (isptr(q[i]) && q[i + 1] >= 64 && q[i + 1] < 0x400000 && wiper(q[i], dx) && l->n < 16) {
            int k = 0;
            while (k < l->n && l->at[k] != (uint64_t*)at + i) k++;
            if (k == l->n) {
                l->at[k] = (uint64_t*)at + i;
                l->old[k] = q[i];
                l->n++;
            }
        }
}
static int find(uint64_t a, int* dx, Locs* l) {
    uint64_t q[2];
    l->n = 0;
    if (!isptr(a) || (a & 7) || !rd((void*)a, q, 16)) return 0;
    scan(a, 128, dx, l);
    if (q[0] >= 16 && q[0] <= 0x1000 && isptr(q[1]) && !(q[1] & 7)) scan(q[1], (int)(q[0] / 8), dx, l);
    return l->n;
}
static int use(Locs* l, const void* sh) {
    int ok = 1;
    for (int i = 0; i < l->n; i++) ok &= put64(l->at[i], sh ? (uint64_t)sh : l->old[i]);
    return ok;
}
static int isexec(void* p) {
    MEMORY_BASIC_INFORMATION m;
    return VirtualQuery(p, &m, sizeof m) && m.State == MEM_COMMIT && (m.Protect & 0xF0) && !(m.Protect & PAGE_GUARD);
}
static int isobj(uint64_t p, void*** vt) {
    void* v[3];
    MEMORY_BASIC_INFORMATION m;
    if (!isptr(p) || (p & 7) || !rd((void*)p, vt, 8) || !isptr((uint64_t)*vt) || ((uint64_t)*vt & 7) || !rd(*vt, v, 24))
        return 0;
    if ((uint64_t)*vt < g_xb || (uint64_t)*vt >= g_xe) return 0;
    (void)m;
    return isexec(v[0]) && isexec(v[1]) && isexec(v[2]);
}

/* the game is building a wiper pipeline: build it, then the same one again from each edited shader */
static void build(Hook* h, Ctx* c, uint64_t* st, int di, Locs* loc) {
    uint64_t a[12];
    memcpy(a, c->r, 32);
    memcpy(a + 4, st, 64);
    F12 f = (F12)h->orig;
#define CALL() f(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11])
    EnterCriticalSection(&g_ics);
    c->ret = CALL();
    int o = di + 2;
    uint64_t obj = 0;
    void** vt;
    int k = (int)g_nbase;
    if ((int32_t)c->ret < 0 || !isptr(a[o]) || !rd((void*)a[o], &obj, 8) || !isobj(obj, &vt)) {
        LeaveCriticalSection(&g_ics);
        say("wiper pipeline built (call %d, result 0x%08x); live changes not possible for it", h->slot,
            (unsigned)c->ret);
        return;
    }
    for (int i = 0; i < k; i++)
        if (bwb_bases[i] == obj) k = MAXB;
    if (k < MAXB) {
        int ok = 1;
        uint64_t game = a[o];
        static unsigned char own[SHADER_SIZE];
        int ready = rd((void*)loc->old[0], own, SHADER_SIZE) && shader_edit_prepare(own);
        if (!ready) {
            InterlockedExchange(&g_refused, 1);
            say("this shader could not be edited: the game's own stays in use");
        }
        g_var[k][OWN] = (void*)obj;
        for (int s = 0; ready && s < OWN; s++) {
            void* t = 0;
            if (!use(loc, g_steps[s])) break;
            a[o] = (uint64_t)&t;
            uint64_t r = CALL();
            if ((int32_t)r >= 0 && t) {
                g_var[k][s] = t;
                ok++;
            }
        }
        a[o] = game;
        use(loc, 0);
        ((uint32_t(WINAPI*)(void*))vt[1])((void*)obj); /* our own reference: its address can't be reused */
        MemoryBarrier();
        bwb_bases[k] = obj;
        InterlockedIncrement(&g_nbase);
        InterlockedExchange(&g_slot, h->slot);
        say("wiper pipeline %d built (call %d): %d of %d steps ready", k + 1, h->slot, ok, STEPS);
    } else
        say("one more wiper pipeline than expected: left alone");
    LeaveCriticalSection(&g_ics);
}

static void hook_object(void* obj, int device);
void* bwb_pre(Ctx* c, uint64_t* st) {
    DWORD e = GetLastError();
    Hook* h = &g_h[c->idx];
    void* r = h->orig;
    if (h->slot && !h->off) {
        int dx = 0;
        for (int i = 1; i <= 3; i++) {
            Locs l;
            if (find(c->r[i], &dx, &l)) {
                build(h, c, st, i, &l);
                r = 0;
                break;
            }
        }
        if (dx) {
            InterlockedIncrement(&g_dx);
            if (!InterlockedExchange(&h->keep, 1))
                say("%s call %d takes shaders", h->kind ? "object" : "device", h->slot);
        }
    }
    SetLastError(e);
    return r;
}
void bwb_post(Ctx* c, uint64_t* st) {
    DWORD e = GetLastError();
    Hook* h = &g_h[c->idx];
    LONG n = InterlockedIncrement(&h->calls);
    if (!h->off && !h->slot && (int32_t)c->ret >= 0) {
        for (int i = 2; i < 12; i++) {
            uint64_t a = i < 4 ? c->r[i] : st[i - 4], p = 0;
            void** vt;
            if (isptr(a) && !(a & 7) && rd((void*)a, &p, 8) && isobj(p, &vt)) hook_object((void*)p, 1);
        }
    }
    if ((h->keep ? n >= 200000 && h->slot != g_slot : n >= (h->slot ? 64 : 400)) && !InterlockedExchange(&h->off, 1) &&
        *h->at == h->thunk)
        put64(h->at, (uint64_t)h->orig);
    SetLastError(e);
}
extern void bwb_call(void);
extern void bwb_swapin(void);
__asm__(
    ".text\n.globl bwb_call\n.def bwb_call; .scl 2; .type 32; .endef\n.seh_proc bwb_call\nbwb_call:\n" /* rax = hook
                                                                                                         index */
    "subq $0xD8,%rsp\n.seh_stackalloc 0xD8\n.seh_endprologue\n"
    "movq %rcx,0x60(%rsp)\nmovq %rdx,0x68(%rsp)\nmovq %r8,0x70(%rsp)\nmovq %r9,0x78(%rsp)\nmovq %rax,0x80(%rsp)\n"
    "movups %xmm0,0x90(%rsp)\nmovups %xmm1,0xA0(%rsp)\nmovups %xmm2,0xB0(%rsp)\nmovups %xmm3,0xC0(%rsp)\n"
    "movups 0x100(%rsp),%xmm0\nmovups %xmm0,0x20(%rsp)\nmovups 0x110(%rsp),%xmm0\nmovups %xmm0,0x30(%rsp)\n"
    "movups 0x120(%rsp),%xmm0\nmovups %xmm0,0x40(%rsp)\nmovups 0x130(%rsp),%xmm0\nmovups %xmm0,0x50(%rsp)\n"
    "leaq 0x60(%rsp),%rcx\nleaq 0x20(%rsp),%rdx\nsubq $0x20,%rsp\ncall bwb_pre\naddq $0x20,%rsp\ntestq %rax,%rax\njz "
    "1f\n"
    "movq 0x60(%rsp),%rcx\nmovq 0x68(%rsp),%rdx\nmovq 0x70(%rsp),%r8\nmovq 0x78(%rsp),%r9\n"
    "movups 0x90(%rsp),%xmm0\nmovups 0xA0(%rsp),%xmm1\nmovups 0xB0(%rsp),%xmm2\nmovups 0xC0(%rsp),%xmm3\n"
    "call *%rax\nmovq %rax,0x88(%rsp)\nmovups %xmm0,0x90(%rsp)\n"
    "1: leaq 0x60(%rsp),%rcx\nleaq 0x100(%rsp),%rdx\ncall bwb_post\n"
    "movq 0x88(%rsp),%rax\nmovups 0x90(%rsp),%xmm0\naddq $0xD8,%rsp\nret\n.seh_endproc\n"
    ".globl bwb_swapin\n.def bwb_swapin; .scl 2; .type 32; .endef\n.seh_proc bwb_swapin\nbwb_swapin:\n" /* r10 = the
                                                                                                          real method,
                                                                                                          rdx = a wiper
                                                                                                          pipeline */
    "subq $0x48,%rsp\n.seh_stackalloc 0x48\n.seh_endprologue\nmovq %rcx,0x20(%rsp)\nmovq %r8,0x28(%rsp)\nmovq "
    "%r9,0x30(%rsp)\nmovq %r10,0x38(%rsp)\n"
    "movq %rdx,%rcx\nmovq %r10,%rdx\ncall bwb_swap\nmovq %rax,%rdx\nmovq 0x20(%rsp),%rcx\nmovq 0x28(%rsp),%r8\nmovq "
    "0x30(%rsp),%r9\nmovq 0x38(%rsp),%r10\naddq $0x48,%rsp\njmp *%r10\n.seh_endproc\n");
#define B(...)                                           \
    do {                                                 \
        static const unsigned char x_[] = {__VA_ARGS__}; \
        memcpy(p, x_, sizeof x_);                        \
        p += sizeof x_;                                  \
    } while (0)
#define Q8(v)                        \
    do {                             \
        uint64_t x_ = (uint64_t)(v); \
        memcpy(p, &x_, 8);           \
        p += 8;                      \
    } while (0)
static void* stub(uint64_t idx, void* orig, int full) {
    unsigned char *c = g_code + g_used, *p = c;
    if (full) {
        B(0x48, 0xB8);
        Q8(idx);
        B(0x49, 0xBB);
        Q8(bwb_call);
        B(0x41, 0xFF, 0xE3);
    } else {
        B(0x48, 0xB8);
        Q8(bwb_bases);
        B(0x49, 0xBA);
        Q8(orig);
        B(0x48, 0x3B, 0x10, 0x74, 0x15, 0x48, 0x3B, 0x50, 0x08, 0x74, 0x0F, 0x48, 0x3B, 0x50, 0x10, 0x74, 0x09, 0x48,
          0x3B, 0x50, 0x18, 0x74, 0x03, 0x41, 0xFF, 0xE2);
        B(0x49, 0xBB);
        Q8(bwb_swapin);
        B(0x41, 0xFF, 0xE3);
    }
    g_used += ((p - c) + 15) & ~15;
    return c;
}
static void hook_vt(void** vt, int device);
static void hook_object(void* obj, int device) {
    void** vt;
    if (isobj((uint64_t)obj, &vt)) hook_vt(vt, device);
}
static void hook_vt(void** vt, int device) {
    for (int i = 0; i < g_nvt; i++)
        if (g_vt[i] == vt) return;
    EnterCriticalSection(&g_cs);
    int dup = 0;
    for (int i = 0; i < g_nvt; i++) dup |= g_vt[i] == vt;
    if (!dup && g_nvt < 64) {
        g_vt[g_nvt++] = vt;
        int n = 0, max = device ? 200 : 260;
        for (int s = 0; s < max && g_used + 256 < CODE; s++) {
            if (s >= 1 && s <= 7) continue;
            if (!device && !s) continue;
            void* f;
            if (!rd(vt + s, &f, 8) || !isptr((uint64_t)f) || !isexec(f)) break;
            if ((unsigned char*)f >= g_code && (unsigned char*)f < g_code + CODE)
                continue; /* reached the next vtable, ours already */
            if (g_nh >= MAXH) break;
            Hook* h = &g_h[g_nh];
            void* t = stub(g_nh, f, device);
            h->at = vt + s;
            h->orig = f;
            h->thunk = t;
            h->slot = s;
            h->kind = !device;
            g_nh++;
            MemoryBarrier();
            put64(vt + s, (uint64_t)t);
            n++;
        }
        if (device) {
            InterlockedExchange(&g_hooked, 1);
            say("graphics device found: watching %d calls (vtable +%llX)", n,
                (unsigned long long)((uint64_t)vt - g_xb));
        } else
            say("graphics object: %d calls (vtable +%llX)", n, (unsigned long long)((uint64_t)vt - g_xb));
    }
    LeaveCriticalSection(&g_cs);
}

/* ---- the graphics device, found through the objects the game keeps in its own data (it has no import table) ---- */
static struct {
    void** vt;
    void* obj;
} g_seen[64];
static int g_nseen;
static volatile LONG g_tried;
static int scandata(uint64_t a, uint64_t e) {
    static uint64_t q[8192];
    int news = 0;
    for (; a < e; a += sizeof q) {
        size_t n = e - a < sizeof q ? (size_t)(e - a) : sizeof q;
        if (!rd((void*)a, q, n)) continue;
        uint64_t last = 0;
        for (size_t i = 0; i < n / 8; i++) {
            uint64_t v = q[i];
            if (!v || v == last || !isptr(v) || (v & 7) || (v >= g_xb && v < g_xe)) continue;
            last = v;
            void** vt;
            if (!isobj(v, &vt)) continue;
            int k = 0;
            while (k < g_nseen && g_seen[k].vt != vt) k++;
            if (k == g_nseen && k < 64) {
                g_seen[k].obj = (void*)v;
                g_seen[k].vt = vt;
                g_nseen++;
                news++;
            }
        }
    }
    return news;
}
static int slots(void** vt) {
    int n = 0;
    void* f;
    while (n < 400 && rd(vt + n, &f, 8) && isptr((uint64_t)f) && isexec(f)) n++;
    return n;
}
/* D3D12 children share SetPrivateData.. and GetDevice (slots 3,4,6,7), whatever their type; nothing else in the layer
 * does */
static int child(int i) {
    void *a[8], *b[8];
    if (!rd(g_seen[i].vt, a, 64) || !isexec(a[7])) return 0;
    for (int j = 0; j < g_nseen; j++)
        if (j != i && rd(g_seen[j].vt, b, 64) && a[3] == b[3] && a[4] == b[4] && a[6] == b[6] && a[7] == b[7]) return 1;
    return 0;
}
static int device(void) {
    static const GUID ids[] = {{0x189819f1, 0x1db6, 0x4b57, {0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7}},
                               {0, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}}};
    for (int i = 0; i < g_nseen; i++)
        if (child(i)) {
            void **cv = g_seen[i].vt, *o = 0, **vt;
            for (int k = 0; k < 2; k++) {
                o = 0;
                HRESULT h = ((HRESULT(WINAPI*)(void*, const void*, void**))cv[7])(g_seen[i].obj, &ids[k], &o);
                if (!g_tried) say("asked a graphics object for its device: 0x%08lx %p", (unsigned long)h, o);
                if (h >= 0 && o && isobj((uint64_t)o, &vt) && slots(vt) >= 30) {
                    InterlockedExchange(&g_tried, 1);
                    hook_object(o, 1);
                    return 1;
                }
            }
            uint64_t w[96];
            void** best = 0;
            void* bo = 0;
            int bn = 39;
            if (rd(g_seen[i].obj, w, sizeof w))
                for (int k = 1; k < 96; k++) {
                    if (isobj(w[k], &vt) && vt != cv) {
                        int n = slots(vt);
                        if (n > bn && n > slots(cv)) {
                            bn = n;
                            best = vt;
                            bo = (void*)w[k];
                        }
                    }
                }
            if (best) {
                InterlockedExchange(&g_tried, 1);
                say("device taken from inside a graphics object (%d calls)", bn);
                hook_object(bo, 1);
                return 1;
            }
            InterlockedExchange(&g_tried, 1);
        }
    return 0;
}
static int uses(Hook* h) {
    for (int i = 0; i < 8; i++)
        if (g_ms[i] && h->orig == g_ms[i]) return 1;
    return 0;
}
static char g_keep[260];
static int g_trimmed;
static int restore(int kind, int all) {
    int n = 0;
    for (LONG i = 0; i < g_nh; i++) {
        Hook* h = &g_h[i];
        if (h->kind != kind) continue;
        if (!all && (kind ? g_keep[h->slot] : h->slot == g_slot)) continue;
        if (*h->at == h->thunk && put64(h->at, (uint64_t)h->orig)) n++;
        if (!kind) InterlockedExchange(&h->off, 1);
    }
    return n;
}
/* the drawing side is only touched while the slider is below 100 */
static void arm(int on) {
    int n = 0;
    EnterCriticalSection(&g_cs);
    if (on) {
        if (!g_trimmed)
            for (int i = 0; i < g_nseen; i++)
                if (child(i)) hook_vt(g_seen[i].vt, 0);
        for (LONG i = 0; i < g_nh; i++) {
            Hook* h = &g_h[i];
            if (h->kind && (!g_trimmed || g_keep[h->slot]) && *h->at == h->orig && put64(h->at, (uint64_t)h->thunk))
                n++;
        }
    } else
        n = restore(1, 1);
    if (InterlockedExchange(&g_armed, on) != on)
        say(on ? "below 100: watching the wipers being drawn"
               : "100: out of the way, every drawing call is the game's own again");
    LeaveCriticalSection(&g_cs);
    (void)n;
}
/* once the wipers have been drawn, only the call that was used for them stays hooked */
static void trim(void) {
    EnterCriticalSection(&g_cs);
    for (LONG i = 0; i < g_nh; i++)
        if (g_h[i].kind && uses(&g_h[i])) g_keep[g_h[i].slot] = 1;
    g_trimmed = 1;
    int n = restore(1, 0);
    LeaveCriticalSection(&g_cs);
    say("the wipers were drawn: %d calls handed back", n);
    for (int s = 0; s < 260; s++)
        if (g_keep[s]) say("pipeline is used by call %d", s);
}
static int isgame(HMODULE m) {
    wchar_t p[MAX_PATH];
    MODULEINFO mi;
    if (m == GetModuleHandleW(0) || !GetModuleFileNameW(m, p, MAX_PATH)) return 0;
    wchar_t* s = wcsrchr(p, L'\\');
    s = s ? s + 1 : p;
    return wcsstr(s, L"-image-") ||
           (GetModuleInformation(GetCurrentProcess(), m, &mi, sizeof mi) && mi.SizeOfImage >= 0x8000000);
}

/* ---- BetterWiperBlades.ini: read, watched while playing, and written back with its comments kept ---- */
static void inipath(wchar_t* p, const wchar_t* ext) {
    swprintf(p, MAX_PATH + 40, L"%ls\\BetterWiperBlades%ls", g_dir, ext);
}
static char* value(char* b) {
    for (char* l = memcmp(b, "\xef\xbb\xbf", 3) ? b : b + 3; l && *l; l = strchr(l, '\n'), l = l ? l + 1 : 0) {
        while (*l == ' ' || *l == '\t' || *l == '\r' || *l == '\n') l++;
        if (!_strnicmp(l, "intensity", 9)) {
            char* e = l + 9;
            while (*e == ' ' || *e == '\t') e++;
            if (*e == '=') return e + 1;
        }
    }
    return 0;
}
static int readall(char* b, int cap) {
    wchar_t p[MAX_PATH + 40];
    inipath(p, L".ini");
    FILE* f = _wfopen(p, L"rb");
    if (!f) return -1;
    int n = (int)fread(b, 1, cap - 1, f);
    fclose(f);
    b[n] = 0;
    return n;
}
static int readini(void) {
    char b[8192];
    if (readall(b, sizeof b) < 0) return -1;
    char *v = value(b), *z;
    if (!v) return -1;
    double d = strtod(v, &z);
    if (z == v || d != d) return -1;
    return d < 0 ? 0 : d > 100 ? 100 : (int)(d + .5);
}
static FILETIME stamp(void) {
    wchar_t p[MAX_PATH + 40];
    inipath(p, L".ini");
    WIN32_FILE_ATTRIBUTE_DATA d;
    FILETIME z = {0, 0};
    return GetFileAttributesExW(p, GetFileExInfoStandard, &d) ? d.ftLastWriteTime : z;
}
static void writeini(int pct) {
    char b[8192];
    int n = readall(b, sizeof b);
    char* v = n >= 0 ? value(b) : 0;
    wchar_t p[MAX_PATH + 40], t[MAX_PATH + 40];
    inipath(p, L".ini");
    inipath(t, L".ini.tmp");
    if (n >= (int)sizeof b - 1) return;
    FILE* f = _wfopen(t, L"wb");
    if (!f) {
        say("couldn't save BetterWiperBlades.ini");
        return;
    }
    if (v) {
        char* e = v;
        while (*e && *e != '\r' && *e != '\n') e++;
        fwrite(b, 1, v - b, f);
        fprintf(f, " %d", pct);
        fwrite(e, 1, n - (e - b), f);
    } else {
        if (n > 0) fwrite(b, 1, n, f);
        fprintf(f, "%s; Wiper streak strength: 0 = no streaks, 100 = game default\r\nintensity = %d\r\n",
                n > 0 ? "\r\n" : "", pct);
    }
    int bad = ferror(f);
    bad |= fclose(f);
    if (bad || !MoveFileExW(t, p, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(t);
        say("couldn't save BetterWiperBlades.ini");
    }
}
static void setpct(int p, const char* who) {
    p = p < 0 ? 0 : p > 100 ? 100 : p;
    if (InterlockedExchange(&g_pct, p) != p && who) say("intensity %d%% (%s)", p, who);
}

/* finds the game and its device, then looks after the hooks */
static DWORD WINAPI early(void* _) {
    (void)_;
    HMODULE *m = malloc(2048 * sizeof(HMODULE)), g = 0;
    ULONGLONG t0 = GetTickCount64(), full = 0;
    int told = 0;
    uint64_t lo = 0, hi = 0, b = 0;
    HMODULE w = LoadLibraryW(L"winmm.dll");
    UINT(WINAPI * tb)(UINT) = w ? (void*)GetProcAddress(w, "timeBeginPeriod") : 0,
                  (WINAPI * te)(UINT) = w ? (void*)GetProcAddress(w, "timeEndPeriod") : 0;
    if (tb) tb(1);
    while (GetTickCount64() - t0 < 600000 && !g_hooked) {
        if (!g) {
            DWORD c = 0;
            if (EnumProcessModules(GetCurrentProcess(), m, 2048 * sizeof(HMODULE), &c))
                for (DWORD i = 0; i < c / sizeof(HMODULE) && i < 2048; i++)
                    if (isgame(m[i])) {
                        MODULEINFO mi;
                        GetModuleInformation(GetCurrentProcess(), m[i], &mi, sizeof mi);
                        if (g && mi.SizeOfImage < hi - b) continue;
                        g = m[i];
                        b = (uint64_t)g;
                        hi = b + mi.SizeOfImage;
                    }
            if (g) {
                IMAGE_NT_HEADERS64* n = (void*)(b + ((IMAGE_DOS_HEADER*)b)->e_lfanew);
                IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(n);
                if (hi - b < 0x4000000) {
                    g = 0;
                    hi = 0;
                } else {
                    lo = hi = 0;
                    for (int i = 0; i < n->FileHeader.NumberOfSections; i++)
                        if ((s[i].Characteristics & 0x80000000) && !memcmp(s[i].Name, ".data", 6)) {
                            lo = b + s[i].VirtualAddress;
                            hi = lo + s[i].Misc.VirtualSize;
                        }
                    say("game image found (%llX bytes of data)", (unsigned long long)(hi - lo));
                }
            }
        }
        if (g && lo) {
            int news = 0;
            uint64_t x = b + 0x75DF000, y = b + 0x75E8000;
            if (x >= lo && y <= hi) news = scandata(x, y);
            if (GetTickCount64() - full > 250) {
                news += scandata(lo, hi);
                full = GetTickCount64();
            }
            if (news || (!told && g_nseen > 1)) device();
            if (news)
                told = 0;
            else
                told = 1;
        }
        Sleep(1);
    }
    if (!g_hooked)
        say(g ? "the graphics device was never found (%d object types): nothing changed"
              : "no game image seen: nothing changed",
            g_nseen);
    if (te) {
        te(1);
        te = 0;
    }
    if (g_hooked) {
        uint64_t x = b + 0x75DF000, y = b + 0x75E8000;
        if (x < lo || y > hi) {
            x = lo;
            y = hi;
        }
        int dev = 0, told2 = 0;
        LONG last = -1, c0 = 0;
        ULONGLONG t1 = GetTickCount64(), ts = 0, tb0 = 0, tc = 0;
        for (;; Sleep(40)) {
            ULONGLONG now = GetTickCount64();
            if (!g_trimmed && now - t1 < 600000 && now >= ts) {
                scandata(x, y);
                ts = now + 1000;
                if (g_armed) arm(1);
            }
            if (g_nbase && !tb0) tb0 = now;
            if (!dev && tb0 && now - tb0 > 300) {
                dev = 1;
                EnterCriticalSection(&g_cs);
                int n = restore(0, 0);
                LeaveCriticalSection(&g_cs);
                say("set-up done: %d calls handed back", n);
            }
            if (!dev && !told2 && now - t1 > 300000) {
                told2 = 1;
                InterlockedExchange(&g_late, 1);
                say("the game has not used the wiper shader this mod knows, 5 minutes in: this game version may not be "
                    "supported");
            }
            int want = step(g_pct) != OWN;
            if (want != g_armed) arm(want);
            if (g_swaps && !tc) tc = now;
            if (tc && !g_trimmed && now - tc > 4000) trim();
            if (last != step(g_pct)) {
                last = step(g_pct);
                c0 = g_swaps;
                t0 = now;
            } else if (t0 && now - t0 > 5000 && g_swaps != c0) {
                t0 = 0;
                say("%ld%%: drawn %ld times in 5 s", last * 10, g_swaps - c0);
            }
        }
    }
    if (te) te(1);
    free(m);
    return 0;
}
static DWORD WINAPI settings(void* _) {
    (void)_;
    FILETIME last = stamp();
    for (;;) {
        Sleep(500);
        if (InterlockedExchange(&g_dirty, 0)) {
            int a;
            do {
                a = g_pct;
                Sleep(700);
            } while (a != g_pct);
            InterlockedExchange(&g_dirty, 0);
            writeini(a);
            last = stamp();
            say("saved %d%% to BetterWiperBlades.ini", a);
            continue;
        }
        FILETIME n = stamp();
        if (CompareFileTime(&n, &last) && (n.dwLowDateTime || n.dwHighDateTime)) {
            Sleep(100);
            last = stamp();
            int p = readini();
            if (p >= 0) setpct(p, "BetterWiperBlades.ini");
        }
    }
    return 0;
}

/* ---- the page in Kerosene > Addons ---- */
static const KeroseneApiV1* g_api;
static KeroItem g_row;
static int g_shown = -1;
static void KEROSENE_CALL on_int(void* u, int32_t v) {
    (void)u;
    if (v == g_shown) return;
    g_shown = v;
    if (v != g_pct) {
        setpct(v, "menu");
        InterlockedExchange(&g_dirty, 1);
    }
}
static void KEROSENE_CALL on_tick(void* u, double dt) {
    (void)u;
    (void)dt;
    int p = step(g_pct) * 10;
    if (g_api && g_row && p != g_shown && step(g_shown < 0 ? 0 : g_shown) * 10 != p) {
        g_shown = p;
        int k = g_pct;
        g_api->item_set_int(g_api->context, g_row, p);
        InterlockedExchange(&g_pct, k);
    }
}
static void KEROSENE_CALL on_status(void* u, char* o, uint32_t n) {
    (void)u;
    static LONG seen;
    static int still;
    static LONG shown;
    if (g_swaps != seen) {
        seen = g_swaps;
        still = 0;
    } else
        still++;
    shown = g_swaps;
    const char* s = !g_hooked || g_refused ? "Not working: see log"
                    : !g_nbase             ? (g_late ? "Wiper shader not found" : "Loading")
                    : step(g_pct) == OWN   ? "Game default (hands off)"
                    : shown                ? (still < 30 ? "Live" : "Live (wipers idle)")
                                           : "Waiting for the wipers";
    snprintf(o, n, "%s", s);
}
static void KEROSENE_CALL on_default(void* u) {
    (void)u;
    on_int(0, 100);
    if (g_row) g_api->item_set_int(g_api->context, g_row, 100);
}
KEROSENE_ADDON_MANIFEST("betterwiperblades", "Wipers", VERSION, 0);
KEROSENE_EXPORT int32_t KEROSENE_CALL kerosene_addon_info(KeroseneAddonInfoV1* o) {
    o->abi_major = KEROSENE_ADDON_ABI_MAJOR;
    o->abi_minor = 0;
    snprintf(o->id, sizeof o->id, "betterwiperblades");
    snprintf(o->name, sizeof o->name, "Wipers");
    snprintf(o->version, sizeof o->version, VERSION);
    return KEROSENE_OK;
}
KEROSENE_EXPORT int32_t KEROSENE_CALL kerosene_addon_init(const KeroseneApiV1* a) {
    if (a->abi_major != KEROSENE_ADDON_ABI_MAJOR) return KEROSENE_UNSUPPORTED_ABI;
    g_api = a;
    void* c = a->context;
    KeroMenu m = a->menu_create(c, "Wipers");
    if (!m) return KEROSENE_ERROR;
    g_shown = step(g_pct) * 10;
    g_row = a->add_int(c, m, "Streak Intensity",
                       "How strong the wiper streaks on windscreens are. 0: none. 100: game default, with this mod "
                       "completely out of the way. Changes show at once and are saved.",
                       g_shown, 0, 100, 10, "%d%%", on_int, 0);
    a->add_action(c, m, "Game Default", "Back to 100.", on_default, 0);
    a->add_info(c, m, "Status", "Live means the slider is acting on the wipers right now.", on_status, 0);
    a->register_tick(c, on_tick, 0);
    say("added to Kerosene's Addons page");
    return KEROSENE_OK;
}
KEROSENE_EXPORT void KEROSENE_CALL kerosene_addon_shutdown(void) {
    g_api = 0;
    g_row = 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD r, LPVOID x) {
    (void)x;
    if (r != DLL_PROCESS_ATTACH) return TRUE;
    HMODULE pin;
    DisableThreadLibraryCalls(h);
    InitializeCriticalSection(&g_cs);
    InitializeCriticalSection(&g_lcs);
    InitializeCriticalSection(&g_ics);
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)h, &pin);
    {
        MODULEINFO mi;
        GetModuleInformation(GetCurrentProcess(), GetModuleHandleW(0), &mi, sizeof mi);
        g_xb = (uint64_t)mi.lpBaseOfDll;
        g_xe = g_xb + mi.SizeOfImage;
    }
    GetModuleFileNameW(h, g_dir, MAX_PATH);
    wchar_t* s = wcsrchr(g_dir, L'\\');
    if (s) *s = 0;
    wchar_t p[MAX_PATH + 40];
    inipath(p, L".log");
    g_log = _wfopen(p, L"wb");
    {
        int v = readini();
        if (v >= 0) g_pct = v;
    }
    say("BetterWiperBlades " VERSION " by Sheets and Claude: intensity %ld%% (0 = no streaks, 100 = game default)",
        g_pct);
    g_code = VirtualAlloc(0, CODE, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!g_code) {
        say("no memory for the hooks");
        return TRUE;
    }
    HANDLE t = CreateThread(0, 0, early, 0, 0, 0);
    if (t) {
        SetThreadPriority(t, THREAD_PRIORITY_HIGHEST);
        CloseHandle(t);
    }
    t = CreateThread(0, 0, settings, 0, 0, 0);
    if (t) CloseHandle(t);
    return TRUE;
}
