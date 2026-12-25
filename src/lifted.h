/*
 * lifted.h - what the generated C (work/<game>/gen/) compiles against.
 *
 * The CPU model is pcrecomp's runtime/recomp16/cpu.h, used as-is. Everything
 * the lifted code calls out to -- interrupts, ports, indirect dispatch, the
 * x87 -- is declared here and implemented by the DOS machine in src/.
 * See docs/architecture.md.
 */
#pragma once

#define RECOMP_MEM_HOOK          /* planar VGA: A000 is not plain memory */
#ifndef BSTONE_DEBUG             /* BSTONE_WATCH sees every write */
#define RECOMP_MEM_HOOKED(a) ((uint32_t)(a) - 0xA0000u < 0x10000u)
#endif
#define RECOMP_IRQ               /* loops poll the timer/keyboard/SB */
#include "recomp16/cpu.h"
#include <math.h>

/* ---- x87 (Borland's emulator INTs, decoded as the ops they stand for) ---- */
typedef struct { double st[8]; int top; uint16_t sw, cw; } X87;
extern X87 g_x87;
#define X87_ST(i) g_x87.st[(g_x87.top + (i)) & 7]
static inline void x87_push(double v) { g_x87.top = (g_x87.top - 1) & 7; X87_ST(0) = v; }
static inline void x87_pop(void) { g_x87.top = (g_x87.top + 1) & 7; }
double   x87_rd(CPU *cpu, uint16_t seg, uint16_t off, int kind);
void     x87_wr(CPU *cpu, uint16_t seg, uint16_t off, int kind, double v);
void     x87_cmp(double a, double b);
uint16_t x87_sw(void);
void     x87_arith(int op, double *dst, double src);
void     x87_unhandled(const char *what);
void     x87_emu3e(CPU *cpu, uint8_t fn);

/* ---- hooks tools/lift.py wraps in ---- */

/* A byte store whose opcode the program rewrites (graphics drivers' drawing
 * modes): 88 mov, 00 add, 08 or, 20 and, 28 sub, 30 xor. */
static inline void smc_alu8(CPU *cpu, uint8_t opcode, uint16_t seg, uint16_t off, uint8_t v)
{
    uint8_t m = opcode == 0x88 ? 0 : mem_read8(cpu, seg, off);
    switch (opcode) {
    case 0x88: mem_write8(cpu, seg, off, v); return;       /* mov leaves the flags alone */
    case 0x00: v = flags_add8(cpu, m, v); break;
    case 0x28: v = flags_sub8(cpu, m, v); break;
    case 0x08: v = m | v; flags_logic8(cpu, v); break;
    case 0x20: v = m & v; flags_logic8(cpu, v); break;
    case 0x30: v = m ^ v; flags_logic8(cpu, v); break;
    default: x87_unhandled("patched opcode"); return;
    }
    mem_write8(cpu, seg, off, v);
}

/* ---- services ---- */
void dos_int21(CPU *cpu);
void bios_int10(CPU *cpu);
void bios_int16(CPU *cpu);
void mouse_int33(CPU *cpu);
void int_handler(CPU *cpu, unsigned num);

uint8_t  port_in8(CPU *cpu, uint16_t port);
uint16_t port_in16(CPU *cpu, uint16_t port);
void     port_out8(CPU *cpu, uint16_t port, uint8_t v);
void     port_out16(CPU *cpu, uint16_t port, uint16_t v);

/* ---- indirect control flow ---- */
void recomp_dispatch(CPU *cpu, uint16_t seg, uint16_t off);   /* jmp: no frame */
void dispatch_near(CPU *cpu, uint16_t cs, uint16_t off);      /* call: 2-byte frame pushed */
void dispatch_far(CPU *cpu, uint16_t seg, uint16_t off);      /* call: 4-byte frame pushed */
void recomp_div0(const char *what);
int  cpu_lar(CPU *cpu, uint16_t sel, uint16_t *out);
int  cpu_lsl(CPU *cpu, uint16_t sel, uint16_t *out);

typedef struct { uint32_t addr; void (*fn)(CPU *); } RecompFunc;

/* emitted by tools/lift.py into recomp_dispatch.c */
extern const uint16_t g_load_seg, g_psp_seg;
extern const uint16_t g_entry_cs, g_entry_ip, g_entry_ss, g_entry_sp;
extern const char g_game_id[];
extern const char *const g_blob_name[];     /* the driver file each code blob is */
extern const unsigned g_func_count;
extern const RecompFunc g_funcs[];

#ifndef BSTONE_SELFTEST            /* tests/selftest.c builds without a lift */
#include "recomp_all.h"
#endif
