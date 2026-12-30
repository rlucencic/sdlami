#include <stdio.h>
#include "emu/log.h"
#include "emu/nvs.h"
#include "settings.h"

#define NAMESPACE   "ami"

static const char *TAG = "settings";

settings_t settings;

bool settings_kick_ok(int model, int kick)
{
    if (model == AMIGA_CD32) return kick == KICK_CD32;
    if (model == AMIGA_CDTV) return kick == KICK_CDTV;
    if (model == AMIGA_A600) {
        return kick == KICK_205 || kick == KICK_31 || kick == KICK_AROS;
    }
    if (model == AMIGA_A1200) {
        return kick == KICK_30 || kick == KICK_31_A1200 || kick == KICK_AROS;
    }
    if (model == AMIGA_A3000) {
        return kick == KICK_204_A3000 || kick == KICK_31_A3000 || kick == KICK_AROS;
    }
    if (model == AMIGA_A4000) {
        return kick == KICK_30_A4000 || kick == KICK_31_A4000 || kick == KICK_AROS;
    }
    return kick == KICK_12 || kick == KICK_13 || kick == KICK_204 || kick == KICK_31 || kick == KICK_AROS;
}

bool settings_chip_ok(int model, int kb)
{
    if (model == AMIGA_CDTV) return kb == 1024;
    if (model == AMIGA_A1200 || model == AMIGA_CD32 || model == AMIGA_A4000) {
        return kb == 2048;
    }
    if (model == AMIGA_A3000) {
        return kb == 1024 || kb == 2048;
    }
    return kb == 512 || kb == 1024 || (kb == 2048 && model == AMIGA_A600);
}

bool settings_slow_ok(int model, int kb)
{
    return kb == 0 || (kb == 512 && model < AMIGA_CD32 && model != AMIGA_A600 && model != AMIGA_A1200 &&
                       model != AMIGA_A3000 && model != AMIGA_A4000);
}

bool settings_fast_ok(int model, int kb)
{
    if (model == AMIGA_A3000 || model == AMIGA_A4000) {
        return kb == 0 || kb == 2048 || kb == 4096 || kb == 8192 || kb == 16384;
    }
    return kb == 0 || kb == 1024 || kb == 2048 || kb == 4096 || kb == 8192;
}

bool settings_z3_ok(int model, int mb)
{
    if (model == AMIGA_A3000 || model == AMIGA_A4000) {
        return mb == 0 || mb == 16 || mb == 32 || mb == 64;
    }
    return mb == 0;
}

void settings_model_defaults(int model)
{
    settings.model = (uint8_t)model;
    settings.z3_mb = 0;
    settings.cpu = 0;
    settings.rtg = 0;
    switch (model) {
    case AMIGA_CD32:
    case AMIGA_CDTV:
        settings.kick = model == AMIGA_CD32 ? KICK_CD32 : KICK_CDTV;
        settings.chip_kb = model == AMIGA_CD32 ? 2048 : 1024;
        settings.slow_kb = settings.fast_kb = 0;
        break;
    case AMIGA_A2000:
        settings.kick = KICK_13;
        settings.chip_kb = 1024;
        settings.slow_kb = 0;
        settings.fast_kb = 2048;
        break;
    case AMIGA_A600:
        settings.kick = KICK_205;
        settings.chip_kb = 1024;
        settings.slow_kb = 0;
        settings.fast_kb = 0;
        break;
    case AMIGA_A1200:
        settings.kick = KICK_31_A1200;
        settings.chip_kb = 2048;
        settings.slow_kb = 0;
        settings.fast_kb = 0;
        break;
    case AMIGA_A3000:
        settings.kick = KICK_31_A3000;
        settings.chip_kb = 2048;
        settings.slow_kb = 0;
        settings.fast_kb = 4096;
        break;
    case AMIGA_A4000:
        settings.kick = KICK_31_A4000;
        settings.chip_kb = 2048;
        settings.slow_kb = 0;
        settings.fast_kb = 16384;
        break;
    default:
        settings.kick = KICK_13;
        settings.chip_kb = 512;
        settings.slow_kb = 512;
        settings.fast_kb = 0;
        break;
    }
}

void settings_load(void)
{
    settings_model_defaults(AMIGA_A500);
    settings.ntsc = 0;
    settings.before_2000 = 0;

    nvs_handle_t h;
    if (nvs_open(NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint8_t u8;
    uint16_t u16;
    if (nvs_get_u8(h, "model", &u8) == ESP_OK && u8 <= AMIGA_CDTV) {
        settings_model_defaults(u8);
    }
    if (nvs_get_u8(h, "kick", &u8) == ESP_OK && settings_kick_ok(settings.model, u8)) {
        settings.kick = u8;
    }
    if (nvs_get_u16(h, "chip_kb", &u16) == ESP_OK && settings_chip_ok(settings.model, u16)) {
        settings.chip_kb = u16;
    }
    if (nvs_get_u16(h, "slow_kb", &u16) == ESP_OK && settings_slow_ok(settings.model, u16)) {
        settings.slow_kb = u16;
    }
    if (nvs_get_u16(h, "fast_kb", &u16) == ESP_OK && settings_fast_ok(settings.model, u16)) {
        settings.fast_kb = u16;
    }
    if (nvs_get_u8(h, "z3_mb", &u8) == ESP_OK && settings_z3_ok(settings.model, u8)) {
        settings.z3_mb = u8;
    }
    if (nvs_get_u8(h, "cpu", &u8) == ESP_OK && (u8 == 0 || (u8 == 1 && (settings.model == AMIGA_A3000 || settings.model == AMIGA_A4000)))) {
        settings.cpu = u8;
    }
    if (nvs_get_u8(h, "ntsc", &u8) == ESP_OK && u8 <= 1) {
        settings.ntsc = u8;
    }
    if (nvs_get_u8(h, "before_2000", &u8) == ESP_OK && u8 <= 1) {
        settings.before_2000 = u8;
    }
    if (nvs_get_u8(h, "rtg", &u8) == ESP_OK && (u8 == 0 || (u8 == 1 && (settings.model == AMIGA_A3000 || settings.model == AMIGA_A4000)))) {
        settings.rtg = u8;
    }
    nvs_close(h);
}

int64_t settings_load_rtc(void)
{
    int64_t v = 0;
    nvs_handle_t h;
    if (nvs_open(NAMESPACE, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_i64(h, "rtc_ofs", &v);
        nvs_close(h);
    }
    return v;
}

void settings_save_rtc(int64_t offset)
{
    nvs_handle_t h;
    if (nvs_open(NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i64(h, "rtc_ofs", offset);
        nvs_commit(h);
        nvs_close(h);
    }
}

void settings_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        EMU_LOGW(TAG, "can't open NVS");
        return;
    }
    nvs_set_u8(h, "model", settings.model);
    nvs_set_u8(h, "kick", settings.kick);
    nvs_set_u16(h, "chip_kb", settings.chip_kb);
    nvs_set_u16(h, "slow_kb", settings.slow_kb);
    nvs_set_u16(h, "fast_kb", settings.fast_kb);
    nvs_set_u8(h, "z3_mb", settings.z3_mb);
    nvs_set_u8(h, "cpu", settings.cpu);
    nvs_set_u8(h, "ntsc", settings.ntsc);
    nvs_set_u8(h, "before_2000", settings.before_2000);
    nvs_set_u8(h, "rtg", settings.rtg);
    nvs_commit(h);
    nvs_close(h);
}
