#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "amiga.h"

/* The Kickstarts (rom_store.c finds them) */
typedef enum {
    KICK_13,                /* 1.3 (34.5): A500, A2000 */
    KICK_204,               /* 2.04 (37.175): A500+ */
    KICK_205,               /* 2.05 (37.350): A600 */
    KICK_31,                /* 3.1 (40.63): A500, A600, A2000 */
    KICK_12,                /* 1.2 (33.180): A500, A2000 */
    KICK_AROS,              /* AROS (free, with its extension ROM): every model */
    KICK_30,                /* 3.0 (39.106): A1200 */
    KICK_31_A1200,          /* 3.1 (40.68): A1200 */
    KICK_204_A3000,         /* 2.04 (37.175): A3000 */
    KICK_31_A3000,          /* 3.1 (40.68): A3000 */
    KICK_30_A4000,          /* 3.0 (39.106): A4000 */
    KICK_31_A4000,          /* 3.1 (40.68): A4000 */
    KICK_CD32,
    KICK_CDTV,
    KICK_COUNT,
} kick_t;

/* Machine settings kept in NVS (namespace "ami") */
typedef struct {
    uint8_t model;          /* amiga_model_t */
    uint8_t kick;           /* kick_t */
    uint16_t chip_kb;       /* 512, 1024, 2048 (2 MB: the A600; the A1200's) */
    uint16_t slow_kb;       /* 0 or 512: the A500's and A2000's trapdoor RAM at $C00000 */
    uint16_t fast_kb;       /* 0, 1024 ... 8192 (or 16384 MB fast on A3000) */
    uint8_t z3_mb;          /* 0, 16, 32, 64: Zorro III fast RAM (A3000/A4000) */
    uint8_t cpu;            /* A3000: 0 25 MHz + 68882, 1 16 MHz + 68881; A4000: 0 68040, 1 68EC030 */
    uint8_t ntsc;
    uint8_t before_2000;    /* 1: the clock shows years from 2000 before 2000, same calendar (Amix) */
    uint8_t rtg;            /* 1: Piccolo SD64 (4 MB Zorro III RTG, A3000/A4000) */
} settings_t;

extern settings_t settings;

void settings_load(void);
void settings_save(void);

/* Does this model take that Kickstart / chip RAM / slow RAM? */
bool settings_kick_ok(int model, int kick);
bool settings_chip_ok(int model, int kb);
bool settings_slow_ok(int model, int kb);
bool settings_fast_ok(int model, int kb);
bool settings_z3_ok(int model, int mb);
/* A model's defaults */
void settings_model_defaults(int model);

/* The battery-backed clock's offset from the board's time (seconds) */
int64_t settings_load_rtc(void);
void settings_save_rtc(int64_t offset);
