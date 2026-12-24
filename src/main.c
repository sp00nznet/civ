/*
 * main.c - boot the lifted game on the DOS machine.
 *
 *   civ [options] [-- game arguments]
 *
 *   --data DIR        the game's files (default: original/<game>)
 *   --save DIR        CONFIG and saved games (default: saves/<game>)
 *   --headless        no window, no audio device; time is deterministic
 *   --realtime        headless, but run on the wall clock
 *   --record OUT.mp4  record video + audio through ffmpeg (implies nothing else;
 *                     combine with --headless for an unattended capture)
 *   --seconds N       quit after N seconds of emulated time
 *   --keys LIST       scripted input: "ms:KEY[+holdms],..." e.g. "4000:ENTER,6000:ESC"
 *                     (@FILE reads the list from a file, e.g. @tools/wc1_mission1.keys)
 *   --mute            silence
 *   --scale MODE      sharp, smooth, crt, nearest or integer (F12 cycles)
 *   --look natural|vivid, --fullscreen, --windowed, --vsync 0|1, --gdi
 *   --smooth 1|2|4    the pixel art as drawn, or smoothed with Scale2x
 *   --trace           log DOS calls to stderr
 *   --shot FILE.bmp   write the last frame at exit
 *   --shot-at LIST    frames at emulated times: "ms:file.bmp,..."
 *   --present-test D  at exit, the last frame through every scaling, as D/*.bmp (no window)
 *   --wav OUT.wav     write the audio (no ffmpeg needed)
 */
#include "machine.h"
#ifndef __3DS__
#include "present/present.h"
#else
#define main civ_main             /* port3ds.c has the real one */
#define present_arg(c, v, i) 0
#define present_test(d) 0
#endif
#include <setjmp.h>
#include <stdarg.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#elif !defined(__3DS__)
#include <pthread.h>
#endif

Options g_opt;
extern jmp_buf g_exit_jmp;
extern int g_exit_code;
void host_snapshot(const char *path);

void trace(const char *fmt, ...)
{
    if (!g_opt.trace) return;
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
}

void fatal(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "error: "); vfprintf(stderr, fmt, ap); fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}

static void mkdirs(const char *p)
{
    char b[512]; snprintf(b, sizeof b, "%s", p);
    for (char *s = b + 1; *s; s++)
        if (*s == '/' || *s == '\\') { char c = *s; *s = 0; _mkdir(b); *s = c; }
    _mkdir(b);
}

static const char *shot, *present_dir;
static int run_game(void);

/* The game's thread, beside the window's. Lifted call chains are deep. */
#define GAME_STACK (64u << 20)
#ifdef _WIN32
static DWORD WINAPI game_thread(LPVOID a) { (void)a; run_game(); present_close(); return 0; }
#elif !defined(__3DS__)
static void *game_thread(void *a) { (void)a; run_game(); present_close(); return NULL; }
#endif

int main(int argc, char **argv)
{
    static char data[512], save[512], tail[256];
    window_settings();
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = (i + 1 < argc) ? argv[i + 1] : NULL;
        if (!strcmp(a, "--data") && v) { g_opt.datadir = v; i++; }
        else if (!strcmp(a, "--save") && v) { g_opt.savedir = v; i++; }
        else if (!strcmp(a, "--headless")) g_opt.headless = 1;
        else if (!strcmp(a, "--record") && v) { g_opt.record = v; i++; }
        else if (!strcmp(a, "--seconds") && v) { g_opt.seconds = atof(v); i++; }
        else if (!strcmp(a, "--keys") && v) { g_opt.keys = v; i++; }
        else if (!strcmp(a, "--shot-at") && v) { g_opt.shots = v; i++; }
        else if (!strcmp(a, "--wav") && v) { g_opt.wav = v; i++; }
        else if (!strcmp(a, "--mute")) g_opt.mute = 1;
        else if (!strcmp(a, "--trace")) g_opt.trace = 1;
        else if (!strcmp(a, "--smooth") && v && window_smooth(atoi(v))) i++;
        else if (!strcmp(a, "--present-test") && v) { present_dir = v; i++; }
        else if (!strcmp(a, "--realtime")) g_opt.realtime = 1;
        else if (!strcmp(a, "--shot") && v) { shot = v; i++; }
        else if (!strcmp(a, "--")) {
            for (i++; i < argc; i++) {
                if (tail[0]) strncat(tail, " ", sizeof tail - strlen(tail) - 1);
                strncat(tail, argv[i], sizeof tail - strlen(tail) - 1);
            }
        } else if (!present_arg(argc, argv, &i)) { fprintf(stderr, "unknown option %s (see the top of src/main.c)\n", a); return 2; }
    }
    if (!g_opt.datadir) { snprintf(data, sizeof data, "game"); g_opt.datadir = data; }
    if (!g_opt.savedir) { snprintf(save, sizeof save, "saves"); g_opt.savedir = save; }
    g_opt.args = tail;
    mkdirs(g_opt.savedir);
    if (g_opt.headless) return run_game();
#ifdef __3DS__
    return run_game();                          /* one thread, with port3ds.c's stack */
#elif defined(_WIN32)
    HANDLE t = CreateThread(NULL, GAME_STACK, game_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!t) fatal("cannot start the game's thread");
    present_run();
    g_quit_req = 1;
    WaitForSingleObject(t, 5000);               /* it leaves at its next frame */
#else
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, GAME_STACK);
    if (pthread_create(&t, &at, game_thread, NULL)) fatal("cannot start the game's thread");
    present_run();
    g_quit_req = 1;
    pthread_join(t, NULL);
#endif
    return g_exit_code;
}

static int run_game(void)
{
    if (cpu_alloc_mem(&g_cpu) != 0) return 1;
    vga_init();
    audio_init();
    machine_init();
    host_init();
    dos_boot(&g_cpu);
    vga_start();

    if (!setjmp(g_exit_jmp)) {
        uint32_t entry = (uint32_t)g_entry_cs * 16 + g_entry_ip;
        for (unsigned i = 0; i < g_func_count; i++)
            if (g_funcs[i].addr == entry) { g_funcs[i].fn(&g_cpu); break; }
        fprintf(stderr, "[dos] the program returned without exiting\n");
    }
    machine_report();
    if (g_opt.trace) {                  /* text screen at exit: where a Quit() message lands */
        for (int r = 0; r < 25; r++) {
            char line[81]; int n = 0;
            for (int x = 0; x < 80; x++) { uint8_t ch = g_cpu.mem[0xB8000 + (r * 80 + x) * 2]; line[n++] = ch >= 32 && ch < 127 ? ch : ' '; }
            while (n && line[n - 1] == ' ') n--;
            line[n] = 0; if (n) fprintf(stderr, "[text] %s\n", line);
        }
    }
    { void vgaprof_report(void); vgaprof_report(); }
    if (shot) host_snapshot(shot);
    if (present_dir) {
        host_picture();
        if (present_test(present_dir)) g_exit_code = 1;
    }
    if (getenv("CIV_MEMDUMP")) {         /* debugging: conventional memory at exit */
        FILE *f = fopen(getenv("CIV_MEMDUMP"), "wb");
        if (f) { fwrite(g_cpu.mem, 1, 0x100000, f); fclose(f); }
    }
    host_shutdown();
    return g_exit_code;
}
