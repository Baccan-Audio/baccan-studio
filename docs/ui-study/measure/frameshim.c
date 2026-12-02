// LD_PRELOAD shim for the UI study: per-frame timing + scripted synthetic input.
// Interposes SDL_PollEvent / SDL_WaitEventTimeout / SDL_GetKeyboardFocus of the shared libSDL3.
//
// Env:
//   SHIM_OUT      CSV path (frame,t_ms,work_ms,interval_ms,thread_cpu_ms,proc_cpu_ms,phase)
//   SHIM_PHASES   ';'-separated phases, each  name:seconds[:x0,y0,x1,y1]
//                 name = wait | idle | play (press Space, then idle) | drag (left button held,
//                 sweeping x0,y0 <-> x1,y1 once per second) | hover (motion only) | quit
//   SHIM_FOCUS=1  report the main window as keyboard-focused (a focused desktop app)
#define _GNU_SOURCE
#include <SDL3/SDL.h>
#include <pthread.h>
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <execinfo.h>
#include <signal.h>
#include <sys/syscall.h>

// --- main-thread CPU-time sampler (SHIM_PROF=1) ---
#define MAXS 400000
#define DEPTH 48
static void* g_stack[MAXS / 8][DEPTH];
static unsigned char g_depth[MAXS / 8];
static short g_sphase[MAXS / 8];
static volatile int g_ns;
static int g_cur = -1;
static void on_prof(int sig, siginfo_t* si, void* uc) {
    (void)sig; (void)si; (void)uc;
    int i = g_ns;
    if (i >= MAXS / 8) return;
    g_depth[i] = (unsigned char)backtrace(g_stack[i], DEPTH);
    g_sphase[i] = (short)g_cur;
    g_ns = i + 1;
}
static void start_prof(void) {
    if (!getenv("SHIM_PROF")) return;
    void* warm[4]; backtrace(warm, 4); // load libgcc before the first signal
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_prof; sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGRTMIN + 3, &sa, NULL);
    clockid_t cid; pthread_getcpuclockid(pthread_self(), &cid);
    struct sigevent sev; memset(&sev, 0, sizeof sev);
    sev.sigev_notify = SIGEV_THREAD_ID; sev.sigev_signo = SIGRTMIN + 3;
    sev._sigev_un._tid = (pid_t)syscall(SYS_gettid);
    timer_t tid; timer_create(cid, &sev, &tid);
    struct itimerspec its; memset(&its, 0, sizeof its);
    its.it_interval.tv_nsec = 1000000; its.it_value.tv_nsec = 1000000; // 1 ms of main-thread CPU
    timer_settime(tid, 0, &its, NULL);
}

typedef bool (*poll_fn)(SDL_Event*);
typedef bool (*wait_fn)(SDL_Event*, Sint32);
typedef SDL_Window* (*focus_fn)(void);

static poll_fn real_poll;
static wait_fn real_wait;
static focus_fn real_focus;

#define MAXF 200000
static double g_t[MAXF], g_work[MAXF], g_int[MAXF], g_tcpu[MAXF], g_pcpu[MAXF];
static int g_phase_of[MAXF];
static int g_frames;

#define MAXP 32
struct phase { char name[16]; double secs; float x0, y0, x1, y1; };
static struct phase g_ph[MAXP];
static int g_nph;
static double g_phase_start;
static double g_t0 = -1;
static double g_drain_t = -1;  // end of the previous frame's event drain
static int g_in_frame;         // 1 between drain and the next wait/poll
static double g_prev_drain = -1;

static SDL_Event g_q[16];
static int g_qn, g_qi;
static int g_button_down;
static int g_injected_this_frame;

static double now_ms(clockid_t c) {
    struct timespec ts;
    clock_gettime(c, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void parse(void) {
    const char* s = getenv("SHIM_PHASES");
    if (!s) return;
    char* dup = strdup(s);
    for (char* tok = strtok(dup, ";"); tok && g_nph < MAXP; tok = strtok(NULL, ";")) {
        struct phase* p = &g_ph[g_nph++];
        memset(p, 0, sizeof *p);
        sscanf(tok, "%15[^:]:%lf:%f,%f,%f,%f", p->name, &p->secs, &p->x0, &p->y0, &p->x1, &p->y1);
    }
    free(dup);
}

static SDL_WindowID main_id(void) {
    int n = 0;
    SDL_Window** w = SDL_GetWindows(&n);
    SDL_WindowID id = (w && n > 0) ? SDL_GetWindowID(w[0]) : 0;
    SDL_free(w);
    return id;
}

static void push_motion(float x, float y) {
    SDL_Event e; memset(&e, 0, sizeof e);
    e.type = SDL_EVENT_MOUSE_MOTION; e.motion.windowID = main_id(); e.motion.which = 1;
    e.motion.x = x; e.motion.y = y; e.motion.state = g_button_down ? SDL_BUTTON_LMASK : 0;
    e.motion.timestamp = SDL_GetTicksNS();
    if (g_qn < 16) g_q[g_qn++] = e;
}
static void push_button_ex(float x, float y, bool down, int button, int clicks) {
    SDL_Event e; memset(&e, 0, sizeof e);
    e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.windowID = main_id(); e.button.which = 1; e.button.button = (Uint8)button;
    e.button.down = down; e.button.clicks = (Uint8)clicks; e.button.x = x; e.button.y = y;
    e.button.timestamp = SDL_GetTicksNS();
    if (g_qn < 16) g_q[g_qn++] = e;
    if (button == SDL_BUTTON_LEFT) g_button_down = down;
}
static void push_button(float x, float y, bool down) { push_button_ex(x, y, down, SDL_BUTTON_LEFT, 1); }
static int g_shot_pending;
static int g_shot_index;
static char g_shot_name[64];
static void push_key(SDL_Keycode k, SDL_Scancode sc, bool down) {
    SDL_Event e; memset(&e, 0, sizeof e);
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.windowID = main_id(); e.key.key = k; e.key.scancode = sc; e.key.down = down;
    e.key.timestamp = SDL_GetTicksNS();
    if (g_qn < 16) g_q[g_qn++] = e;
}

static void write_prof(void) {
    const char* out = getenv("SHIM_OUT");
    if (!out || g_ns == 0) return;
    char path[1024]; snprintf(path, sizeof path, "%s.prof", out);
    FILE* f = fopen(path, "w");
    if (!f) return;
    FILE* m = fopen("/proc/self/maps", "r");
    char line[1024];
    while (m && fgets(line, sizeof line, m)) fprintf(f, "M %s", line);
    if (m) fclose(m);
    for (int i = 0; i < g_ns; ++i) {
        fprintf(f, "S %s", g_sphase[i] >= 0 && g_sphase[i] < g_nph ? g_ph[g_sphase[i]].name : "pre");
        for (int d = 0; d < g_depth[i]; ++d) fprintf(f, " %lx", (unsigned long)g_stack[i][d]);
        fputc('\n', f);
    }
    fclose(f);
}

static void write_csv(void) {
    write_prof();
    const char* out = getenv("SHIM_OUT");
    if (!out) return;
    FILE* f = fopen(out, "w");
    if (!f) return;
    fprintf(f, "frame,t_ms,work_ms,interval_ms,thread_cpu_ms,proc_cpu_ms,phase\n");
    for (int i = 0; i < g_frames; ++i)
        fprintf(f, "%d,%.3f,%.4f,%.4f,%.3f,%.3f,%s\n", i, g_t[i], g_work[i], g_int[i], g_tcpu[i], g_pcpu[i],
                g_phase_of[i] >= 0 ? g_ph[g_phase_of[i]].name : "pre");
    fclose(f);
}

static void push_wheel(float x, float y, float dy) {
    SDL_Event e; memset(&e, 0, sizeof e);
    e.type = SDL_EVENT_MOUSE_WHEEL; e.wheel.windowID = main_id(); e.wheel.which = 1;
    e.wheel.y = dy; e.wheel.integer_y = (Sint32)dy; e.wheel.mouse_x = x; e.wheel.mouse_y = y;
    e.wheel.timestamp = SDL_GetTicksNS();
    if (g_qn < 16) g_q[g_qn++] = e;
}
static float g_drag[4]; static int g_drag_step = -1;
static void commands(void) {
    const char* dir = getenv("SHIM_SHOTDIR");
    if (!dir) return;
    if (g_drag_step >= 0) { // a scripted drag in progress: 20 frames
        const float u = (float)g_drag_step / 20.0F;
        if (g_drag_step < 20) { push_motion(g_drag[0] + (g_drag[2] - g_drag[0]) * u, g_drag[1] + (g_drag[3] - g_drag[1]) * u); ++g_drag_step; }
        else { push_motion(g_drag[2], g_drag[3]); push_button(g_drag[2], g_drag[3], false); g_drag_step = -1; }
        return;
    }
    char path[1024]; snprintf(path, sizeof path, "%s/cmd", dir);
    FILE* f = fopen(path, "r");
    if (!f) return;
    char line[256];
    if (fgets(line, sizeof line, f)) {
        // one command per frame; keep the rest
        char rest[8192]; size_t n = fread(rest, 1, sizeof rest - 1, f); rest[n] = 0;
        fclose(f);
        if (n > 0) { FILE* w = fopen(path, "w"); if (w) { fputs(rest, w); fclose(w); } } else unlink(path);
        char op[32] = {0}, name[64] = {0}; float a = 0, b = 0, c = 0, d = 0;
        sscanf(line, "%31s", op);
        if (!strcmp(op, "shot")) { sscanf(line, "%*s %63s", name); g_shot_pending = 1; snprintf(g_shot_name, sizeof g_shot_name, "%s", name); }
        else if (!strcmp(op, "click") || !strcmp(op, "rclick")) {
            sscanf(line, "%*s %f %f", &a, &b);
            const int btn = op[0] == 'r' ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
            push_motion(a, b); push_button_ex(a, b, true, btn, 1); push_button_ex(a, b, false, btn, 1);
        } else if (!strcmp(op, "dbl")) {
            sscanf(line, "%*s %f %f", &a, &b);
            push_motion(a, b); push_button_ex(a, b, true, SDL_BUTTON_LEFT, 1); push_button_ex(a, b, false, SDL_BUTTON_LEFT, 1);
            push_button_ex(a, b, true, SDL_BUTTON_LEFT, 2); push_button_ex(a, b, false, SDL_BUTTON_LEFT, 2);
        } else if (!strcmp(op, "move")) { sscanf(line, "%*s %f %f", &a, &b); push_motion(a, b); }
        else if (!strcmp(op, "wheel")) { sscanf(line, "%*s %f %f %f", &a, &b, &c); push_motion(a, b); push_wheel(a, b, c); }
        else if (!strcmp(op, "drag")) {
            sscanf(line, "%*s %f %f %f %f", &a, &b, &c, &d);
            g_drag[0] = a; g_drag[1] = b; g_drag[2] = c; g_drag[3] = d; g_drag_step = 0;
            push_motion(a, b); push_button(a, b, true);
        } else if (!strcmp(op, "esc")) { push_key(SDLK_ESCAPE, SDL_SCANCODE_ESCAPE, true); push_key(SDLK_ESCAPE, SDL_SCANCODE_ESCAPE, false); }
        else if (!strcmp(op, "space")) { push_key(SDLK_SPACE, SDL_SCANCODE_SPACE, true); push_key(SDLK_SPACE, SDL_SCANCODE_SPACE, false); }
        else if (!strcmp(op, "quit")) { write_csv(); fflush(NULL); _exit(0); }
    } else { fclose(f); unlink(path); }
}

static void phase_logic(double t) {
    if (g_t0 < 0) {
        g_t0 = t; parse(); start_prof();
        const char* ws = getenv("SHIM_WINSIZE"); int ww = 0, wh = 0;
        if (ws && sscanf(ws, "%dx%d", &ww, &wh) == 2) { int n = 0; SDL_Window** w = SDL_GetWindows(&n); if (w && n > 0) SDL_SetWindowSize(w[0], ww, wh); SDL_free(w); }
    }
    commands();
    if (g_nph == 0) return;
    if (g_cur < 0) { g_cur = 0; g_phase_start = t; }
    while (g_cur < g_nph && t - g_phase_start >= g_ph[g_cur].secs * 1e3) {
        if (g_button_down) push_button(g_ph[g_cur].x0, g_ph[g_cur].y0, false);
        g_phase_start += g_ph[g_cur].secs * 1e3;
        ++g_cur;
        if (g_cur < g_nph) {
            struct phase* q = &g_ph[g_cur];
            if (strncmp(q->name, "click", 5) == 0 || strncmp(q->name, "rclick", 6) == 0) {
                const int b = q->name[0] == 'r' ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
                push_motion(q->x0, q->y0);
                push_button_ex(q->x0, q->y0, true, b, 1);
                push_button_ex(q->x0, q->y0, false, b, 1);
            } else if (strncmp(q->name, "dbl", 3) == 0) {
                push_motion(q->x0, q->y0);
                push_button_ex(q->x0, q->y0, true, SDL_BUTTON_LEFT, 1);
                push_button_ex(q->x0, q->y0, false, SDL_BUTTON_LEFT, 1);
                push_button_ex(q->x0, q->y0, true, SDL_BUTTON_LEFT, 2);
                push_button_ex(q->x0, q->y0, false, SDL_BUTTON_LEFT, 2);
            } else if (strncmp(q->name, "move", 4) == 0) {
                push_motion(q->x0, q->y0);
            } else if (strncmp(q->name, "esc", 3) == 0) {
                push_key(SDLK_ESCAPE, SDL_SCANCODE_ESCAPE, true);
                push_key(SDLK_ESCAPE, SDL_SCANCODE_ESCAPE, false);
            } else if (strncmp(q->name, "shot", 4) == 0) {
                g_shot_pending = 1;
                snprintf(g_shot_name, sizeof g_shot_name, "%s", q->name);
            }
        }
        if (g_cur < g_nph && strncmp(g_ph[g_cur].name, "play", 4) == 0) {
            push_key(SDLK_SPACE, SDL_SCANCODE_SPACE, true);
            push_key(SDLK_SPACE, SDL_SCANCODE_SPACE, false);
        }
    }
    if (g_cur >= g_nph || strcmp(g_ph[g_cur].name, "quit") == 0) {
        write_csv();
        fflush(NULL);
        _exit(0);
    }
    struct phase* p = &g_ph[g_cur];
    const double u = fmod((t - g_phase_start) / 1000.0, 1.0);
    const double w = u < 0.5 ? u * 2 : 2 - u * 2; // triangle 0..1..0 per second
    const float x = p->x0 + (p->x1 - p->x0) * (float)w, y = p->y0 + (p->y1 - p->y0) * (float)w;
    if (strncmp(p->name, "drag", 4) == 0) {
        if (!g_button_down) { push_motion(p->x0, p->y0); push_button(p->x0, p->y0, true); }
        else push_motion(x, y);
    } else if (strncmp(p->name, "hover", 5) == 0) {
        push_motion(x, y);
    }
}

// Called at the moment a frame's event queue is drained (the frame's work starts).
static void frame_boundary(double t) {
    if (g_frames == 0) { fprintf(stderr, "SHIM first_frame_monotonic_ms=%.3f\n", t); }
    if (g_frames < MAXF) {
        g_t[g_frames] = t - g_t0;
        g_int[g_frames] = g_prev_drain < 0 ? 0 : t - g_prev_drain;
        g_tcpu[g_frames] = now_ms(CLOCK_THREAD_CPUTIME_ID);
        g_pcpu[g_frames] = now_ms(CLOCK_PROCESS_CPUTIME_ID);
        g_phase_of[g_frames] = g_cur;
        g_work[g_frames] = 0;
    }
    g_prev_drain = t;
    g_drain_t = t;
    g_in_frame = 1;
}

static void frame_end(void) {
    if (g_in_frame && g_frames < MAXF) {
        g_work[g_frames] = now_ms(CLOCK_MONOTONIC) - g_drain_t;
        ++g_frames;
    }
    g_in_frame = 0;
    g_injected_this_frame = 0;
}

bool SDL_PollEvent(SDL_Event* ev) {
    if (!real_poll) real_poll = (poll_fn)dlsym(RTLD_NEXT, "SDL_PollEvent");
    if (!ev) return real_poll(ev);
    if (g_in_frame) frame_end();
    if (g_qi < g_qn) { *ev = g_q[g_qi++]; return true; }
    if (real_poll(ev)) return true;
    g_qn = g_qi = 0;
    if (!g_injected_this_frame) {
        g_injected_this_frame = 1;
        phase_logic(now_ms(CLOCK_MONOTONIC));
        if (g_qn > 0) { *ev = g_q[g_qi++]; return true; }
    }
    frame_boundary(now_ms(CLOCK_MONOTONIC));
    return false;
}

bool SDL_WaitEventTimeout(SDL_Event* ev, Sint32 ms) {
    if (!real_wait) real_wait = (wait_fn)dlsym(RTLD_NEXT, "SDL_WaitEventTimeout");
    if (g_in_frame) frame_end();
    return real_wait(ev, ms);
}

SDL_Window* SDL_GetKeyboardFocus(void) {
    if (!real_focus) real_focus = (focus_fn)dlsym(RTLD_NEXT, "SDL_GetKeyboardFocus");
    if (getenv("SHIM_NOFOCUS")) return NULL;
    SDL_Window* w = real_focus();
    if (!w && getenv("SHIM_FOCUS")) {
        int n = 0;
        SDL_Window** ws = SDL_GetWindows(&n);
        w = (ws && n > 0) ? ws[0] : NULL;
        SDL_free(ws);
    }
    return w;
}

typedef bool (*swap_fn)(SDL_Window*);
static swap_fn real_swap;
typedef void (*readpix_fn)(int, int, int, int, unsigned, unsigned, void*);
bool SDL_GL_SwapWindow(SDL_Window* w) {
    if (!real_swap) real_swap = (swap_fn)dlsym(RTLD_NEXT, "SDL_GL_SwapWindow");
    if (g_shot_pending && SDL_GetWindowID(w) == main_id()) {
        g_shot_pending = 0;
        int pw = 0, ph = 0;
        SDL_GetWindowSizeInPixels(w, &pw, &ph);
        readpix_fn rp = (readpix_fn)SDL_GL_GetProcAddress("glReadPixels");
        unsigned char* buf = malloc((size_t)pw * ph * 3);
        if (rp && buf) {
            rp(0, 0, pw, ph, 0x1907 /*GL_RGB*/, 0x1401 /*GL_UNSIGNED_BYTE*/, buf);
            const char* dir = getenv("SHIM_SHOTDIR");
            char path[1024];
            snprintf(path, sizeof path, "%s/%02d_%s.ppm", dir ? dir : ".", g_shot_index++, g_shot_name);
            FILE* f = fopen(path, "wb");
            if (f) {
                fprintf(f, "P6\n%d %d\n255\n", pw, ph);
                for (int y = ph - 1; y >= 0; --y) fwrite(buf + (size_t)y * pw * 3, 1, (size_t)pw * 3, f);
                fclose(f);
                char done[1024]; snprintf(done, sizeof done, "%s/%s.done", dir ? dir : ".", g_shot_name);
                FILE* dn = fopen(done, "w"); if (dn) fclose(dn);
            }
        }
        free(buf);
    }
    return real_swap(w);
}

__attribute__((destructor)) static void fini(void) { write_csv(); }
