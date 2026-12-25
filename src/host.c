/*
 * host.c - the modern machine's side: audio (waveOut on Windows, SDL2 on Linux
 * and macOS), scripted input, recording, and the frames for window.c -- or, with
 * --headless, no window or sound: frames are composed offscreen and, with
 * --record, piped to ffmpeg with the audio muxed in at the end. Headless never
 * touches the desktop, so it works over RDP and from CI (repo rules, section 13).
 *
 * Scripted input (--keys "ms:KEY,...") presses and releases keys at fixed
 * points in emulated time, which is how the harness walks the menus.
 */
#include "machine.h"
#include <ctype.h>
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#endif

#define FRAME_MAX (1280 * 960)
static uint32_t frame[FRAME_MAX];
static uint32_t big[FRAME_MAX];
static int fw = 320, fh = 200;

/* What is on screen now: the VGA picture. */
static void compose(void)
{
    vga_compose(frame, &fw, &fh);
}

/* ---- recording ------------------------------------------------------------ */

#define REC_FPS 35
static FILE *rec_video, *rec_audio;
static uint64_t rec_frames, rec_samples;
static char rec_vpath[512], rec_apath[512];

static void wav_header(FILE *f, uint32_t frames)
{
    uint32_t data = frames * 4, riff = 36 + data, rate = AUDIO_RATE, br = AUDIO_RATE * 4, fmt = 16;
    uint16_t pcm = 1, ch = 2, ba = 4, bits = 16;
    fseek(f, 0, SEEK_SET);
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    fwrite(&fmt, 4, 1, f); fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&rate, 4, 1, f);
    fwrite(&br, 4, 1, f); fwrite(&ba, 2, 1, f); fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
}

static int rec_w = 640, rec_h = 400;

static void rec_open(void)
{
    snprintf(rec_vpath, sizeof rec_vpath, "%s.video.mp4", g_opt.record);
    snprintf(rec_apath, sizeof rec_apath, "%s.audio.wav", g_opt.record);
    char cmd[1200];
    snprintf(cmd, sizeof cmd,
             "ffmpeg -y -loglevel error -f rawvideo -pixel_format bgra -video_size %dx%d "
             "-framerate %d -i - -vf scale=%d:%d:flags=neighbor -c:v libx264 -pix_fmt yuv420p "
             "-crf 18 \"%s\"", rec_w, rec_h, REC_FPS, rec_w < 1280 ? 1280 : rec_w,
             (rec_w < 1280 ? 1280 : rec_w) * 3 / 4, rec_vpath);
    rec_video = _popen(cmd, "wb");
    if (!rec_video) fatal("cannot start ffmpeg (is it on PATH?)");
    rec_audio = fopen(rec_apath, "wb");
    if (rec_audio) wav_header(rec_audio, 0);
}

static void rec_close(void)
{
    if (!rec_video) return;
    _pclose(rec_video);
    rec_video = NULL;
    if (rec_audio) { wav_header(rec_audio, (uint32_t)rec_samples); fclose(rec_audio); rec_audio = NULL; }
    char cmd[1600];
    snprintf(cmd, sizeof cmd, "ffmpeg -y -loglevel error -i \"%s\" -i \"%s\" -c:v copy -c:a aac -b:a 192k -shortest \"%s\"",
             rec_vpath, rec_apath, g_opt.record);
    if (system(cmd) == 0) { remove(rec_vpath); remove(rec_apath); }
    fprintf(stderr, "[rec] %s: %llu frames\n", g_opt.record, (unsigned long long)rec_frames);
}

/* Every frame to the encoder at one size, whatever mode the game is in */
static const uint32_t *as_rec(void)
{
    if (fw == rec_w && fh == rec_h) return frame;
    for (int y = 0; y < rec_h; y++)
        for (int x = 0; x < rec_w; x++)
            big[y * rec_w + x] = frame[(y * fh / rec_h) * fw + x * fw / rec_w];
    return big;
}

static FILE *wav_out;
static uint64_t wav_samples;

void host_snapshot(const char *path);

/* --shot-at "ms:file,...": frames at fixed points in emulated time, for the
 * conformance harness (tools/conformance.py) */
static void shots_due(uint64_t now)
{
    static const char *p;
    static int init;
    if (!init) { init = 1; p = g_opt.shots; }
    while (p && *p) {
        double ms; char path[260]; int n = 0;
        if (sscanf(p, "%lf:%259[^,]%n", &ms, path, &n) < 2) { p = NULL; return; }
        if (now < (uint64_t)(ms * PIT_HZ / 1000.0)) return;
        host_snapshot(path);
        p += n; if (*p == ',') p++;
    }
}

/* ---- scripted keys ----------------------------------------------------------- */

typedef struct { uint64_t at; uint8_t sc; uint8_t up; int16_t x, y; } KeyEv;   /* sc 0: a click at x,y */
static KeyEv kev[16384];
static int nkev, kev_i;

static int key_by_name(const char *s)
{
    static const struct { const char *n; int sc; } t[] = {
        {"ESC",1},{"ENTER",0x1C},{"SPACE",0x39},{"UP",0x48|0x100},{"DOWN",0x50|0x100},
        {"LEFT",0x4B|0x100},{"RIGHT",0x4D|0x100},{"CTRL",0x1D},{"ALT",0x38},{"SHIFT",0x2A},
        {"TAB",0x0F},{"BKSP",0x0E},{"Y",0x15},{"N",0x31},{"F1",0x3B},{"F2",0x3C},{"F3",0x3D},
        {"F10",0x44},{"1",2},{"2",3},{"3",4},{"4",5},{"5",6},{"6",7},{"7",8},{"8",9},{"9",10},{"0",11},
        {"Q",0x10},{"W",0x11},{"E",0x12},{"R",0x13},{"T",0x14},{"U",0x16},{"I",0x17},{"O",0x18},{"P",0x19},
        {"A",0x1E},{"S",0x1F},{"D",0x20},{"F",0x21},{"G",0x22},{"H",0x23},{"J",0x24},{"K",0x25},{"L",0x26},
        {"Z",0x2C},{"X",0x2D},{"C",0x2E},{"V",0x2F},{"B",0x30},{"M",0x32},{NULL,0}};
    for (int i = 0; t[i].n; i++) if (!_stricmp(s, t[i].n)) return t[i].sc;
    return (int)strtol(s, NULL, 16);
}

static void keys_parse(void)
{
    const char *p = g_opt.keys;
    static char file[65536];                    /* --keys @FILE: the list in a file */
    if (p && *p == '@') {
        FILE *f = fopen(p + 1, "rb");
        size_t n = f ? fread(file, 1, sizeof file - 1, f) : 0;
        if (f) fclose(f); else fprintf(stderr, "--keys: cannot read %s\n", p + 1);
        while (n && (file[n - 1] == '\n' || file[n - 1] == '\r' || file[n - 1] == ' ')) n--;
        file[n] = 0; p = file;
    }
    while (p && *p && nkev < 16380) {
        char name[32]; double ms; int hold = 120, n = 0;
        if (sscanf(p, "%lf:%31[^,]%n", &ms, name, &n) < 2) break;
        char *h = strchr(name, '+');            /* KEY+holdms */
        if (h) { *h = 0; hold = atoi(h + 1); }
        uint64_t at = (uint64_t)(ms * PIT_HZ / 1000.0);
        int cx, cy;
        if (sscanf(name, "CLICK@%d;%d", &cx, &cy) == 2) {   /* left click at game coordinates */
            kev[nkev++] = (KeyEv){ at, 0, 0, (int16_t)cx, (int16_t)cy };
            kev[nkev++] = (KeyEv){ at + (uint64_t)(hold * PIT_HZ / 1000.0), 0, 1, (int16_t)cx, (int16_t)cy };
            p += n; if (*p == ',') p++;
            continue;
        }
        if (sscanf(name, "MOVE@%d;%d", &cx, &cy) == 2) {    /* pointer there, no button */
            kev[nkev++] = (KeyEv){ at, 0, 1, (int16_t)cx, (int16_t)cy };
            p += n; if (*p == ',') p++;
            continue;
        }
        int sc = key_by_name(name);
        kev[nkev++] = (KeyEv){ at, (uint8_t)sc, 0, 0, 0 };
        kev[nkev++] = (KeyEv){ at + (uint64_t)(hold * PIT_HZ / 1000.0), (uint8_t)sc, 1, 0, 0 };
        p += n; if (*p == ',') p++;
    }
    /* sort by time (insertion; small) */
    for (int i = 1; i < nkev; i++)
        for (int j = i; j > 0 && kev[j].at < kev[j - 1].at; j--) { KeyEv t = kev[j]; kev[j] = kev[j - 1]; kev[j - 1] = t; }
}

static int ext_of(int sc) { return sc == 0x48 || sc == 0x50 || sc == 0x4B || sc == 0x4D; }

static void keys_due(void)
{
    while (kev_i < nkev && kev[kev_i].at <= pit_now()) {
        int sc = kev[kev_i].sc;
        if (!sc) { mouse_set(kev[kev_i].x, kev[kev_i].y, kev[kev_i].up ? 0 : 1); kev_i++; continue; }
        if (ext_of(sc)) kbd_scancode(0xE0);
        kbd_scancode((uint8_t)(sc | (kev[kev_i].up ? 0x80 : 0)));
        kev_i++;
    }
}

/* ---- sound ----------------------------------------------------------------- */

volatile int g_quit_req;                       /* the window closed (main.c) */

/* The settings menu: the current frame to screenshots/<game>-NNN.bmp */
static void screenshot_key(void)
{
    char p[256];
    _mkdir("screenshots");
    for (int n = 0; n < 1000; n++) {
        snprintf(p, sizeof p, "screenshots/%s-%03d.bmp", g_game_id, n);
        FILE *f = fopen(p, "rb");
        if (!f) { host_snapshot(p); return; }
        fclose(f);
    }
}

#ifdef _WIN32
/* waveOut: a ring the main thread fills and a few buffers cycling under it */
#define WBUF 8
#define WLEN 1024
static HWAVEOUT wout;
static WAVEHDR whdr[WBUF];
static int16_t wdata[WBUF][WLEN * 2];
static int wfill, wcur;

static void wave_open(void)
{
    WAVEFORMATEX f = { WAVE_FORMAT_PCM, 2, AUDIO_RATE, AUDIO_RATE * 4, 4, 16, 0 };
    if (waveOutOpen(&wout, WAVE_MAPPER, &f, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) { wout = NULL; return; }
    for (int i = 0; i < WBUF; i++) {
        whdr[i].lpData = (LPSTR)wdata[i]; whdr[i].dwBufferLength = WLEN * 4;
        waveOutPrepareHeader(wout, &whdr[i], sizeof whdr[i]);
        whdr[i].dwFlags |= WHDR_DONE;
    }
}

static void wave_push(const int16_t *s, int frames)
{
    while (frames > 0) {
        WAVEHDR *h = &whdr[wcur];
        if (!(h->dwFlags & WHDR_DONE)) return;       /* all queued: drop rather than block */
        int n = WLEN - wfill; if (n > frames) n = frames;
        memcpy(&wdata[wcur][wfill * 2], s, n * 4);
        wfill += n; s += n * 2; frames -= n;
        if (wfill == WLEN) {
            h->dwFlags &= ~WHDR_DONE;
            waveOutWrite(wout, h, sizeof *h);
            wfill = 0; wcur = (wcur + 1) % WBUF;
        }
    }
}

#elif defined(__3DS__)
void port3ds_audio_open(void);
void port3ds_audio(const int16_t *s, int frames);

#else
#include <SDL.h>
static SDL_AudioDeviceID adev;

static void sdl_audio_open(void)
{
    SDL_AudioSpec want = { 0 };
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return;
    want.freq = AUDIO_RATE; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 1024;
    adev = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
    if (adev) SDL_PauseAudioDevice(adev, 0);
}
#endif

void host_audio(const int16_t *s, int frames)
{
    if (rec_audio) { fwrite(s, 4, frames, rec_audio); rec_samples += frames; }
    if (wav_out) { fwrite(s, 4, frames, wav_out); wav_samples += frames; }
    if (window_muted()) return;
#ifdef _WIN32
    if (wout) wave_push(s, frames);
#elif defined(__3DS__)
    port3ds_audio(s, frames);
#else
    /* all queued (about 0.2 s): drop rather than block, as waveOut does */
    if (adev && SDL_GetQueuedAudioSize(adev) < 8 * 1024 * 4) SDL_QueueAudio(adev, s, (uint32_t)frames * 4);
#endif
}

void host_init(void)
{
    keys_parse();
    if (g_opt.record) rec_open();
    if (g_opt.wav && (wav_out = fopen(g_opt.wav, "wb")) != NULL) wav_header(wav_out, 0);
    if (g_opt.headless || g_opt.mute) return;
#ifdef _WIN32
    wave_open();
#elif defined(__3DS__)
    port3ds_audio_open();
#else
    sdl_audio_open();
#endif
}

void host_frame(void)
{
    static uint64_t last_present;
    keys_due();
    uint64_t now = pit_now();
    shots_due(now);
    if (g_opt.seconds > 0 && now >= (uint64_t)(g_opt.seconds * PIT_HZ)) dos_exit(0);
    if (rec_video) {
        uint64_t per = (uint64_t)(PIT_HZ / REC_FPS);
        if ((rec_frames + 1) * per <= now) {
            compose();
            const uint32_t *f = as_rec();
            while ((rec_frames + 1) * per <= now) { fwrite(f, 4, (size_t)rec_w * rec_h, rec_video); rec_frames++; }
        }
    }
    if (g_opt.headless) return;
    if (g_quit_req) dos_exit(0);
    window_input();
    /* by the wall clock: at 4x speed the window still wants 70 pictures a second */
    uint64_t us = host_us();
    if (us - last_present < 1000000 / 70) return;
    last_present = us;
    if (window_shot()) screenshot_key();
    if (!vga_dirty && vga_mode() == 0x13) return;    /* text blinks */
    vga_dirty = 0;
    compose();
    window_picture(frame, fw, fh);
}

/* The last thing on screen, as a BMP -- a run nobody watched still says where
 * it got to. */
void host_snapshot(const char *path)
{
    compose();
    FILE *f = fopen(path, "wb");
    if (!f) return;
    uint32_t sz = 54 + fw * fh * 4, off = 54, hs = 40, zero = 0, img = fw * fh * 4;
    int32_t w = fw, h = -fh; uint16_t planes = 1, bpp = 32;
    fwrite("BM", 1, 2, f); fwrite(&sz, 4, 1, f); fwrite(&zero, 4, 1, f); fwrite(&off, 4, 1, f);
    fwrite(&hs, 4, 1, f); fwrite(&w, 4, 1, f); fwrite(&h, 4, 1, f); fwrite(&planes, 2, 1, f);
    fwrite(&bpp, 2, 1, f); fwrite(&zero, 4, 1, f); fwrite(&img, 4, 1, f);
    fwrite(&zero, 4, 1, f); fwrite(&zero, 4, 1, f); fwrite(&zero, 4, 1, f); fwrite(&zero, 4, 1, f);
    fwrite(frame, 4, fw * fh, f);
    fclose(f);
}

void host_picture(void) { compose(); window_picture(frame, fw, fh); }

void host_shutdown(void)
{
    rec_close();
    if (wav_out) { wav_header(wav_out, (uint32_t)wav_samples); fclose(wav_out); wav_out = NULL; }
#ifdef _WIN32
    if (wout) { waveOutReset(wout); waveOutClose(wout); }
#elif !defined(__3DS__)
    if (adev) SDL_CloseAudioDevice(adev);
#endif
}
