/*
 * port3ds.c - Civilization on a Nintendo 3DS: what window.c is on a PC, plus
 * the sound device (built with devkitARM, tools/build3ds.sh). The lifted game
 * and the DOS machine under it are the same code the other builds run.
 *
 * Bottom screen: the game's 320x200 picture 1:1, where the stylus is the mouse
 *                (hold L for the right button), and under it a bar of 20 keys.
 * Top screen:    the same picture filling all 400x240.
 *
 * Pad: d-pad and circle pad move in eight directions, A Enter, B Esc, X Space
 * (no orders), Y W (wait), R F (fortify), ZL I (irrigate), ZR R (road), SELECT
 * Tab, START the system keyboard, SELECT+START quit.
 *
 * Files: sdmc:/3ds/civ/ holds game/ (your copy), saves/, log.txt, and optionally
 * args.txt: more options for src/main.c, which is how the test runs are scripted.
 */
#include "machine.h"
#include "recomp16/platform/font8x8.h"
#include <3ds.h>
#include <citro2d.h>
#include <unistd.h>

#define HOME "sdmc:/3ds/civ/"

u32 __stacksize__ = 8u << 20;                  /* lifted call chains are deep */

int civ_main(int argc, char **argv);

/* ---- the key bar: two rows of ten, 32x20 each ------------------------------------ */

#define SHIFT 0x100
#define TYPE  0x200
static const struct { uint16_t key; const char *label; } bar[20] = {
    {0x30,"City"}, {0x13,"Road"}, {0x17,"Irrig"}, {0x32,"Mine"}, {0x21,"Fort"},
    {0x1F,"Sentry"}, {0x11,"Wait"}, {0x39,"Skip"}, {0x22,"Go to"}, {TYPE,"Type"},
    {0x23,"Home"}, {0x16,"Unload"}, {SHIFT|0x19,"Pillag"}, {SHIFT|0x20,"Disbnd"}, {0x2E,"Center"},
    {0x14,"Show"}, {0x0F,"Tab"}, {0x44,"World"}, {0x01,"Esc"}, {0x1C,"Enter"} };

/* One linear 512x256 image goes to the GPU: the picture at 0,0 and the bar at
 * 0,208. The gap keeps the top screen's filtering off the bar. */
#define TW 512
#define TH 256
#define BAR_Y 208
static uint16_t *lin;
static C3D_Tex tex_sharp, tex_smooth;          /* one texture, sampled two ways */
static C3D_RenderTarget *top, *bot;

static void draw_bar(int pressed)
{
    static int was = -2;
    if (pressed == was) return;
    was = pressed;
    for (int i = 0; i < 20; i++) {
        uint16_t *o = lin + (BAR_Y + i / 10 * 20) * TW + i % 10 * 32, bg = i == pressed ? 0x52AA : 0x2104;
        for (int y = 0; y < 20; y++)
            for (int x = 0; x < 32; x++) o[y * TW + x] = !x || !y || x == 31 || y == 19 ? 0x8410 : bg;
        /* the PC's 8x8 font squeezed to five pixels a letter, as Rogue's 3DS build does */
        const char *s = bar[i].label;
        int n = (int)strlen(s), x0 = 16 - n * 5 / 2;
        for (int c = 0; c < n; c++)
            for (int r = 0; r < 8; r++) {
                uint8_t b = font8x8_cp437[(uint8_t)s[c]][r];
                int bits = (b & 0xC0 ? 8 : 0) | (b & 0x20 ? 4 : 0) | (b & 0x18 ? 2 : 0) | (b & 0x06 ? 1 : 0);
                for (int x = 0; x < 4; x++) if (bits & (8 >> x)) o[(6 + r) * TW + x0 + c * 5 + x] = 0xFFFF;
            }
    }
}

/* ---- the picture -------------------------------------------------------------------- */

static unsigned shown;                         /* pictures since the last line in the log */
static u64 draw_ticks;
static int pressed_key = -1;

void window_picture(const uint32_t *px, int w, int h)
{
    if (!C3D_FrameBegin(C3D_FRAME_NONBLOCK)) { vga_dirty = 1; return; }     /* the GPU is busy: the next one, don't wait */
    u64 t = svcGetSystemTick();
    int step = w > 320 ? 2 : 1;                /* ponytail: 80-column text loses every other pixel; only DOS messages use it */
    for (int y = 0; y < 200 && y * step < h; y++) {
        const uint32_t *s = px + y * step * w;
        uint16_t *d = lin + y * TW;
        for (int x = 0; x < 320; x++, s += step) {
            uint32_t c = *s;
            d[x] = (uint16_t)((c >> 8 & 0xF800) | (c >> 5 & 0x07E0) | (c >> 3 & 0x1F));
        }
        d[320] = d[319];
    }
    memcpy(lin + 200 * TW, lin + 199 * TW, 321 * 2);
    draw_bar(pressed_key);
    GSPGPU_FlushDataCache(lin, TW * TH * 2);
    C3D_SyncDisplayTransfer((u32 *)lin, GX_BUFFER_DIM(TW, TH), (u32 *)tex_sharp.data, GX_BUFFER_DIM(TW, TH),
        GX_TRANSFER_OUT_TILED(1) | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGB565) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565));

    static const Tex3DS_SubTexture pic = { 320, 200, 0, 1, 320.f / TW, 1 - 200.f / TH };
    static const Tex3DS_SubTexture keys = { 320, 40, 0, 1 - (float)BAR_Y / TH, 320.f / TW, 1 - (BAR_Y + 40.f) / TH };
    C2D_TargetClear(top, C2D_Color32(0, 0, 0, 255));
    C2D_SceneBegin(top);
    C2D_DrawImageAt((C2D_Image){ &tex_smooth, &pic }, 0, 0, 0, NULL, 400 / 320.f, 240 / 200.f);
    C2D_TargetClear(bot, C2D_Color32(0, 0, 0, 255));
    C2D_SceneBegin(bot);
    C2D_DrawImageAt((C2D_Image){ &tex_sharp, &pic }, 0, 0, 0, NULL, 1, 1);
    C2D_DrawImageAt((C2D_Image){ &tex_sharp, &keys }, 0, 200, 0, NULL, 1, 1);
    C3D_FrameEnd(0);
    shown++;
    draw_ticks += svcGetSystemTick() - t;
}

/* ---- input, sixty times a second ----------------------------------------------------- */

static void press(int sc, int down)            /* 0xE0xx: an extended key */
{
    if (sc >> 8) kbd_scancode(0xE0);
    kbd_scancode((uint8_t)((sc & 0x7F) | (down ? 0 : 0x80)));
}

/* The system keyboard: what is typed goes in as BIOS keys (a leader's or a city's name). */
static void type_text(void)
{
    static SwkbdState kb;
    char s[24] = "";
    swkbdInit(&kb, SWKBD_TYPE_WESTERN, 2, sizeof s - 1);
    if (swkbdInputText(&kb, s, sizeof s) != SWKBD_BUTTON_CONFIRM) return;
    for (char *p = s; *p; p++) if (*p >= 32 && *p < 127) bios_key_push(0, (uint8_t)*p);
}

static void stats(void)
{
    static u64 last;
    u64 now = svcGetSystemTick();
    if (!last) last = now;
    double s = (now - last) / (double)SYSCLOCK_ARM11;
    if (s < 10) return;
    extern uint64_t polls;
    static uint64_t polls_was;
    fprintf(stderr, "[3ds] %.0f s: %.1f pictures a second, %.2f ms each; %.0f polls a second\n", emu_us() / 1e6, shown / s,
            shown ? draw_ticks * 1000.0 / SYSCLOCK_ARM11 / shown : 0, (polls - polls_was) / s);
    polls_was = polls;
    last = now; shown = 0; draw_ticks = 0;
}

void window_input(void)
{
    static u64 next;
    u64 now = svcGetSystemTick();
    if (now < next) return;
    next = now + SYSCLOCK_ARM11 / 60;
    stats();
    static int beat, bar_was = -1;
    if (++beat % 60 == 0 || pressed_key != bar_was) { vga_dirty = 1; bar_was = pressed_key; }    /* and after the HOME menu */
    if (!aptMainLoop()) { g_quit_req = 1; return; }
    hidScanInput();
    u32 held = hidKeysHeld(), down = hidKeysDown(), up = hidKeysUp();
    if ((held & KEY_SELECT) && (held & KEY_START)) { g_quit_req = 1; return; }

    /* directions: Home, PgUp, End, PgDn are the diagonals; held, they repeat as a PC's keys do */
    static const uint16_t dirs[9] = { 0x47, 0xE048, 0x49, 0xE04B, 0, 0xE04D, 0x4F, 0xE050, 0x51 };
    static int dir;
    static u64 again;
    circlePosition cp;
    hidCircleRead(&cp);
    int x = (held & KEY_DRIGHT || cp.dx > 70) - (held & KEY_DLEFT || cp.dx < -70);
    int y = (held & KEY_DDOWN || cp.dy < -70) - (held & KEY_DUP || cp.dy > 70);
    int d = dirs[(y + 1) * 3 + x + 1];
    if (d != dir) {
        if (dir) press(dir, 0);
        if (d) press(d, 1);
        dir = d; again = now + SYSCLOCK_ARM11 / 2;
    } else if (d && now >= again) { press(d, 1); again = now + SYSCLOCK_ARM11 / 8; }

    static const struct { u32 b; uint8_t sc; } map[] = {
        { KEY_A, 0x1C }, { KEY_B, 0x01 }, { KEY_X, 0x39 }, { KEY_Y, 0x11 }, { KEY_R, 0x21 },
        { KEY_ZL, 0x17 }, { KEY_ZR, 0x13 }, { KEY_SELECT, 0x0F } };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        if ((down | up) & map[i].b) press(map[i].sc, (down & map[i].b) != 0);

    /* the stylus: on the picture it is the mouse, on the bar a key */
    static float mx = .5f, my = .5f;
    static int button, frames, on_bar;
    touchPosition t;
    hidTouchRead(&t);
    if (down & KEY_TOUCH) {
        on_bar = t.py >= 200;
        if (on_bar) {
            pressed_key = (t.py >= 220) * 10 + t.px / 32;
            int k = bar[pressed_key].key;
            if (k == TYPE) type_text();
            else {
                if (k & SHIFT) press(0x2A, 1);
                press(k & 0xFF, 1); press(k & 0xFF, 0);
                if (k & SHIFT) press(0x2A, 0);
            }
        } else { button = held & KEY_L ? 2 : 1; frames = 0; }
    }
    if ((held & KEY_TOUCH) && !on_bar && button) {
        mx = (t.px + .5f) / 320; my = (t.py < 200 ? t.py + .5f : 199.5f) / 200;
        mouse_abs(mx, my, button);
    }
    if (button) frames++;
    if (!(held & KEY_TOUCH)) {
        pressed_key = -1;
        if (button && frames > 5) { button = 0; mouse_abs(mx, my, 0); }     /* a quick tap still lasts 0.1 s: the game polls */
    }
    if ((down & KEY_START) && !(held & KEY_SELECT)) type_text();
}

int window_speed(void) { return 1; }
int window_muted(void) { return 0; }
int window_shot(void) { return 0; }
int window_smooth(int k) { (void)k; return 0; }
void window_settings(void) {}

/* ---- sound --------------------------------------------------------------------------------
 * The FM chip costs a third of this CPU or more, so it runs on a thread of its own, on the New
 * 3DS's third core. The game's thread sends it the chip's register writes, each marked with the
 * sample it falls on, and the rest of the sound (speaker, digitized) already mixed; the thread
 * adds the music and queues the buffers. */

void opl_write(int data_port, uint8_t v);
int  opl_sample(void);

#define WBUF 4
#define WLEN 1024
#define RING 8192                              /* frames, 0.16 s */
#define EVS  4096
static ndspWaveBuf wb[WBUF];
static int16_t *pcm, ring[RING];
static struct { uint32_t at; uint8_t data_port, v; } ev[EVS];
static uint32_t pcm_w, pcm_r, ev_w, ev_r;      /* counts, never wrapped by hand */
static Thread snd;
static volatile int snd_stop;
#define GET(x)    __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define SET(x, v) __atomic_store_n(&(x), v, __ATOMIC_RELEASE)

static void sound_thread(void *arg)
{
    (void)arg;
    for (int i = 0; !snd_stop; i = (i + 1) % WBUF) {
        ndspWaveBuf *b = &wb[i];
        while (!snd_stop && (b->status == NDSP_WBUF_QUEUED || b->status == NDSP_WBUF_PLAYING || GET(pcm_w) - pcm_r < WLEN))
            svcSleepThread(1000000);
        if (snd_stop) break;
        for (int n = 0; n < WLEN; n++, pcm_r++) {
            while (ev_r != GET(ev_w) && (int32_t)(ev[ev_r % EVS].at - pcm_r) <= 0) {
                opl_write(ev[ev_r % EVS].data_port, ev[ev_r % EVS].v);
                SET(ev_r, ev_r + 1);
            }
            int s = ring[pcm_r % RING] + opl_sample();
            b->data_pcm16[n] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
        }
        __atomic_thread_fence(__ATOMIC_RELEASE);
        DSP_FlushDataCache(b->data_pcm16, WLEN * 2);
        ndspChnWaveBufAdd(0, b);
    }
}

void port3ds_audio_open(void)
{
    if (R_FAILED(ndspInit())) { fprintf(stderr, "[3ds] no sound: the DSP firmware is not dumped (sdmc:/3ds/dspfirm.cdc)\n"); return; }
    pcm = linearAlloc(WBUF * WLEN * 2);
    if (!pcm) return;
    ndspChnSetFormat(0, NDSP_FORMAT_MONO_PCM16);
    ndspChnSetRate(0, AUDIO_RATE);
    for (int i = 0; i < WBUF; i++) { wb[i].data_pcm16 = pcm + i * WLEN; wb[i].nsamples = WLEN; wb[i].status = NDSP_WBUF_FREE; }
    snd = threadCreate(sound_thread, NULL, 32 * 1024, 0x2F, 2, false);
    fprintf(stderr, "[3ds] sound on %s\n", snd ? "core 2" : "the game's core: music will be slow");
    if (!snd) snd = threadCreate(sound_thread, NULL, 32 * 1024, 0x2F, -2, false);
}

/* What the game mixed, stereo with both sides alike. Full: drop, don't wait. */
void port3ds_audio(const int16_t *s, int frames)
{
    if (!snd) return;
    uint32_t w = pcm_w, room = RING - (w - GET(pcm_r));
    if ((uint32_t)frames > room) frames = (int)room;
    for (int i = 0; i < frames; i++) ring[w++ % RING] = s[i * 2];
    SET(pcm_w, w);
}

/* The chip's timers are only used to detect it (opl.cpp): kept here, where the game looks. */
static uint8_t opl_reg, opl_timer, opl_stat;

void port3ds_opl_write(int data_port, uint8_t v)
{
    if (!data_port) opl_reg = v;
    else if (opl_reg == 4) { if (v & 0x80) opl_stat = 0; else opl_timer = v; }
    if (!snd) return;
    while (ev_w - GET(ev_r) >= EVS) svcSleepThread(1000000);
    ev[ev_w % EVS].at = pcm_w; ev[ev_w % EVS].data_port = (uint8_t)data_port; ev[ev_w % EVS].v = v;
    SET(ev_w, ev_w + 1);
}

uint8_t port3ds_opl_status(void)
{
    if ((opl_timer & 0x41) == 0x01) opl_stat |= 0xC0;
    if ((opl_timer & 0x22) == 0x02) opl_stat |= 0xA0;
    return (uint8_t)(opl_stat | 6);            /* 6: how an OPL2 differs from an OPL3 */
}

static void sound_close(void)
{
    if (!snd) return;
    snd_stop = 1;
    threadJoin(snd, U64_MAX);
    ndspExit();
}

/* ---- start ------------------------------------------------------------------------------ */

static void no_game(void)
{
    consoleInit(GFX_BOTTOM, NULL);
    printf("Civilization\n\nNo game found.\n\nPut your own copy of the DOS game in\n" HOME "game/\n\nSTART to quit.");
    while (aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & KEY_START) break;
        gspWaitForVBlank();
    }
}

int main(void)
{
    osSetSpeedupEnable(true);                  /* New 3DS: 804 MHz and the L2 cache */
    gfxInitDefault();
    mkdir("sdmc:/3ds", 0777);
    mkdir(HOME, 0777);
    chdir(HOME);
    if (access("game/fonts.cv", R_OK) != 0) { no_game(); gfxExit(); return 1; }
    if (freopen("log.txt", "w", stderr)) setvbuf(stderr, NULL, _IOLBF, 1024);

    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(64);
    C2D_Prepare();
    top = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    bot = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    lin = linearAlloc(TW * TH * 2);
    if (!lin || !top || !bot || !C3D_TexInit(&tex_sharp, TW, TH, GPU_RGB565)) fatal("no memory for the screens");
    memset(lin, 0, TW * TH * 2);
    C3D_TexSetFilter(&tex_sharp, GPU_NEAREST, GPU_NEAREST);
    tex_smooth = tex_sharp;
    C3D_TexSetFilter(&tex_smooth, GPU_LINEAR, GPU_LINEAR);

    /* the game's start-up questions: VGA, AdLib, mouse. A --keys in args.txt replaces this. */
    static char buf[4096], *av[64] = { "civ", "--data", "game", "--save", "saves", "--keys", "1000:1,2000:4,3000:1" };
    int ac = 7;
    FILE *f = fopen("args.txt", "r");
    if (f) {
        buf[fread(buf, 1, sizeof buf - 1, f)] = 0;
        fclose(f);
        for (char *t = strtok(buf, " \t\r\n"); t && ac < 63; t = strtok(NULL, " \t\r\n")) av[ac++] = t;
    }
    int rc = civ_main(ac, av);
    fprintf(stderr, "[3ds] exit %d\n", rc);
    sound_close();
    C2D_Fini(); C3D_Fini(); gfxExit();
    return rc;
}
