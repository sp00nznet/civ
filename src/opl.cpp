// opl.cpp - the AdLib: a YM3812 (OPL2), emulated by Aaron Giles' ymfm
// (BSD-3-Clause, third_party/ymfm). A C face over it for audio.c.
//
// The only part of the chip that has to run in step with the guest rather
// than the audio stream is its timers: SD_Startup detects the AdLib by
// starting timer 1 and expecting the status register to show it expired
// ~80 us later. Any armed timer is simply reported expired at the next status
// read, which is all the detection loop can observe.
#include "ymfm_opl.h"
#include <stdint.h>
#include <string.h>

namespace {
struct Iface : ymfm::ymfm_interface {
    bool armed[2] = {false, false};
    void ymfm_set_timer(uint32_t tnum, int32_t duration) override { if (tnum < 2) armed[tnum] = duration >= 0; }
    void expire() {
        for (uint32_t t = 0; t < 2; t++)
            if (armed[t]) { armed[t] = false; m_engine->engine_timer_expired(t); }
    }
};
Iface g_iface;
ymfm::ym3812 *g_chip;

// The chip looks at the keys once a sample, and here no time passes inside the guest's
// interrupts (on a PC each write took a driver some 30 us). A key turned off and on again
// between two samples would never sound again, so a key's second move gets a sample before
// it. The sample is not played: the chip runs 20 us ahead, the sound card and the clock don't.
uint8_t g_reg, g_keys[16], g_moved[16];   // by register B0-BF: the keys down, those moved since the last sample
uint8_t key_bits(uint8_t reg) { return reg >= 0xB0 && reg <= 0xB8 ? 0x20 : reg == 0xBD ? 0x1F : 0; }
}

extern "C" void opl_init(void) { g_chip = new ymfm::ym3812(g_iface); g_chip->reset(); }
extern "C" int opl_sample(void);
extern "C" void opl_write(int data_port, uint8_t v)
{
    if (!data_port) g_reg = v;
    else if (uint8_t bits = key_bits(g_reg)) {
        int i = g_reg & 15;
        if ((v ^ g_keys[i]) & g_moved[i]) opl_sample();
        g_moved[i] |= (v ^ g_keys[i]) & bits;
        g_keys[i] = v & bits;
    }
    g_chip->write(data_port ? 1 : 0, v);
}
extern "C" uint8_t opl_status(void) { g_iface.expire(); return g_chip->read_status(); }

// One sample at the chip's native rate (clock / 72).
extern "C" int opl_sample(void)
{
    ymfm::ym3812::output_data o;
    g_chip->generate(&o);
    memset(g_moved, 0, sizeof g_moved);
    return o.data[0];
}
