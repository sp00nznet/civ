/*
 * window.c - the player's window: pcrecomp's presenter (runtime/present) shows
 * the game's picture on the main thread and hands back keys, mouse and pad,
 * while the game runs on a thread of its own (main.c). What passes between
 * them is one picture and one queue of input, both under one lock.
 *
 * Civ's own additions, in the settings menu: smoothed pixel art (Scale2x,
 * once or twice), game speed, a screenshot. F9 and F10 are the game's (score,
 * world map), so the menu opens with Ctrl+Shift+F10 or a right-click on the
 * bars. `present_title` is here; nothing here runs with --headless.
 */
#include "machine.h"
#include "present/present.h"
#include "present/scale2x.h"
#ifdef _WIN32
#include <windows.h>
static CRITICAL_SECTION lock;
#define LOCK()   EnterCriticalSection(&lock)
#define UNLOCK() LeaveCriticalSection(&lock)
#else
#include <pthread.h>
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK()   pthread_mutex_lock(&lock)
#define UNLOCK() pthread_mutex_unlock(&lock)
#endif

/* ---- the picture: the game's thread leaves it, the window's takes it --------- */

#define PIC_MAX (1280 * 960)
static uint32_t shared[PIC_MAX];
static int sw, sh, fresh;
static int smooth = 1;                         /* 1 as drawn, 2 or 4: Scale2x once or twice */

void window_picture(const uint32_t *px, int w, int h)
{
    if (w * h > PIC_MAX) return;
    LOCK();
    memcpy(shared, px, (size_t)w * h * 4);
    sw = w; sh = h; fresh = 1;
    UNLOCK();
}

static int civ_frame(present_frame *f)
{
    static uint32_t one[PIC_MAX], two[PIC_MAX], four[PIC_MAX];
    static int w, h, k, done;
    LOCK();
    if (fresh) { memcpy(one, shared, (size_t)sw * sh * 4); w = sw; h = sh; fresh = 0; done = 0; }
    UNLOCK();
    if (!w) return 0;
    if (!done || k != smooth) {
        done = 1; k = smooth;
        if (k > 1 && w * h * 4 <= PIC_MAX) scale2x(one, w, h, two);
        if (k > 2 && w * h * 16 <= PIC_MAX) scale2x(two, w * 2, h * 2, four);
    }
    int m = k > 2 && w * h * 16 <= PIC_MAX ? 4 : k > 1 && w * h * 4 <= PIC_MAX ? 2 : 1;
    memset(f, 0, sizeof *f);
    f->px = m == 4 ? four : m == 2 ? two : one;
    f->w = w * m; f->h = h * m; f->bpp = 32;
    f->aspect_w = 4; f->aspect_h = 3;           /* 320x200 filled a 4:3 monitor */
    return 1;
}

/* ---- input: queued here, taken by the game's thread in host_frame ------------- */

typedef struct { uint8_t kind, code; float x, y; } In;   /* kind 0: a scancode byte; 1: the mouse */
static In q[256];
static unsigned qh, qt;
static float mouse_x = .5f, mouse_y = .5f;
static int mouse_b;

static void put(In e)
{
    LOCK();
    In *last = &q[(qt - 1) & 255];
    if (e.kind && qh != qt && last->kind && last->code == e.code) *last = e;   /* only the newest place matters */
    else if (qt - qh < 256) q[qt++ & 255] = e;
    UNLOCK();
}

void window_input(void)
{
    for (;;) {
        In e;
        LOCK();
        int any = qh != qt;
        if (any) e = q[qh++ & 255];
        UNLOCK();
        if (!any) return;
        if (e.kind) mouse_abs(e.x, e.y, e.code); else kbd_scancode(e.code);
    }
}

static void press(int sc, int down)             /* 0xE0xx: an extended key */
{
    if (sc >> 8) put((In){ 0, 0xE0 });
    put((In){ 0, (uint8_t)((sc & 0x7F) | (down ? 0 : 0x80)) });
}

static void civ_key(int sc, int down)
{
    static uint8_t held[256];
    int i = (sc & 0x7F) | (sc >> 8 ? 0x80 : 0);
    if (held[i] == down) return;                /* the game does its own repeat */
    held[i] = (uint8_t)down;
    press(sc, down);
}

static void civ_mouse(int x, int y, int buttons)
{
    int m = smooth;
    LOCK(); int w = sw * m, h = sh * m; UNLOCK();
    if (!w) return;
    mouse_x = (x + .5f) / w; mouse_y = (y + .5f) / h; mouse_b = buttons;
    if (mouse_x > .9999f) mouse_x = .9999f;
    if (mouse_y > .9999f) mouse_y = .9999f;
    put((In){ 1, (uint8_t)buttons, mouse_x, mouse_y });
}

/* The pad as Civ's keys. The left stick and the d-pad move in eight directions
 * (Home, PgUp, End, PgDn are the diagonals), the right stick is the mouse. */
static void civ_tick(void)
{
    static const uint16_t dir[9] = { 0x47, 0xE048, 0x49, 0xE04B, 0, 0xE04D, 0x4F, 0xE050, 0x51 };
    static const struct { unsigned b; uint8_t sc; } map[] = {
        { PRESENT_PAD_A, 0x1C }, { PRESENT_PAD_B, 0x01 }, { PRESENT_PAD_START, 0x01 },   /* Enter, Esc */
        { PRESENT_PAD_X, 0x39 }, { PRESENT_PAD_Y, 0x30 },       /* Space: no orders; B: found a city */
        { PRESENT_PAD_LB, 0x21 }, { PRESENT_PAD_RB, 0x11 },     /* F: fortify; W: wait */
        { PRESENT_PAD_BACK, 0x0F } };
    static unsigned was;
    static int at, lt, rt, click;
    present_pad p;
    present_pad_read(&p);                       /* all zero: none, or the window is behind */
    int x = (p.buttons & PRESENT_PAD_RIGHT || p.lx > .5f) - (p.buttons & PRESENT_PAD_LEFT || p.lx < -.5f);
    int y = (p.buttons & PRESENT_PAD_DOWN || p.ly > .5f) - (p.buttons & PRESENT_PAD_UP || p.ly < -.5f);
    int d = dir[(y + 1) * 3 + x + 1];
    if (d != at) { if (at) press(at, 0); if (d) press(d, 1); at = d; }
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        if ((p.buttons ^ was) & map[i].b) press(map[i].sc, (p.buttons & map[i].b) != 0);
    was = p.buttons;
    if ((p.lt > .5f) != lt) press(0x17, lt = p.lt > .5f);       /* I: irrigate */
    if ((p.rt > .5f) != rt) press(0x13, rt = p.rt > .5f);       /* R: road */
    int c = (p.buttons & PRESENT_PAD_RSTICK) != 0, moved = p.rx * p.rx + p.ry * p.ry > .06f;
    if (moved || c != click) {
        if (moved) { mouse_x += p.rx * .012f; mouse_y += p.ry * .016f; }
        mouse_x = mouse_x < 0 ? 0 : mouse_x > .9999f ? .9999f : mouse_x;
        mouse_y = mouse_y < 0 ? 0 : mouse_y > .9999f ? .9999f : mouse_y;
        if (c != click) mouse_b = c;
        click = c;
        put((In){ 1, (uint8_t)mouse_b, mouse_x, mouse_y });
    }
}

/* ---- the settings menu ---------------------------------------------------------- */

enum { M_SMOOTH1 = 1, M_SMOOTH2, M_SMOOTH4, M_SPEED1, M_SPEED2, M_SPEED4, M_SHOT };
static volatile int speed = 1, want_shot;
int window_speed(void) { return speed; }
int window_shot(void) { int s = want_shot; want_shot = 0; return s; }

static void civ_menu(void *m)
{
    static const struct { int id; const char *s; } it[] = {
        { M_SMOOTH1, "Pixel art: as drawn" }, { M_SMOOTH2, "Pixel art: smoothed 2x" }, { M_SMOOTH4, "Pixel art: smoothed 4x" },
        { M_SPEED1, "Speed: normal" }, { M_SPEED2, "Speed: 2x, no sound" }, { M_SPEED4, "Speed: 4x, no sound" },
        { M_SHOT, "Save a screenshot" } };
    for (int i = 0; i < 7; i++) {
        int on = it[i].id == (smooth == 4 ? M_SMOOTH4 : smooth == 2 ? M_SMOOTH2 : M_SMOOTH1)
              || it[i].id == (speed == 4 ? M_SPEED4 : speed == 2 ? M_SPEED2 : M_SPEED1);
#ifdef _WIN32
        if (it[i].id == M_SPEED1 || it[i].id == M_SHOT) AppendMenuA((HMENU)m, MF_SEPARATOR, 0, NULL);
        AppendMenuA((HMENU)m, MF_STRING | (on ? MF_CHECKED : 0), it[i].id, it[i].s);
#else
        char b[64];
        snprintf(b, sizeof b, "%s%s", it[i].s, on ? " *" : "");
        present_menu_add(m, it[i].id, b);
#endif
    }
}

static void civ_command(int id)
{
    if (id >= M_SMOOTH1 && id <= M_SMOOTH4) { smooth = 1 << (id - M_SMOOTH1); present_ini_set_int("game", "smooth", smooth); }
    else if (id >= M_SPEED1 && id <= M_SPEED4) speed = 1 << (id - M_SPEED1);     /* not kept: a new run is at 1x */
    else if (id == M_SHOT) want_shot = 1;
}

static volatile int muted;
int window_muted(void) { return muted || speed > 1; }
static void civ_mute(int on) { muted = on; }

static const char *civ_note(void) { return speed == 4 ? "4x" : speed == 2 ? "2x" : NULL; }

present_hooks present_title = {
    .name = "Civilization", .game_keys = PRESENT_KEY_F9 | PRESENT_KEY_F10,
    .frame = civ_frame, .key = civ_key, .mouse = civ_mouse, .tick = civ_tick,
    .menu = civ_menu, .command = civ_command, .note = civ_note, .mute = civ_mute,
};

void window_settings(void)                      /* before the command line is read */
{
#ifdef _WIN32
    InitializeCriticalSection(&lock);
#endif
    present_load_settings();
    int s = present_ini_int("game", "smooth", 1);
    smooth = s == 2 || s == 4 ? s : 1;
}

/* --smooth 1|2|4 */
int window_smooth(int k) { if (k != 1 && k != 2 && k != 4) return 0; smooth = k; return 1; }
