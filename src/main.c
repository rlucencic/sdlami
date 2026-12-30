/*
 * Amiga 500, 2000, 600 and 1200 emulator with SDL 3.
 *
 * The Pi's side (window, sound, keyboard, setup screen, web page, console,
 * settings, the data folder) is the shared runtime in ../sdlemu, the
 * machine esp32ami's; this file plugs the Amiga into it, as esp32ami's
 * main/main.c does on the boards (and mostly is that file): memory,
 * Kickstart, settings, drives (floppies, a hard disk), the clock,
 * keyboard, mouse, joystick and touch, sound, status, console commands.
 */
#include <errno.h>
#include "emu/host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include "emu/log.h"
#include "emu/console.h"
#include "emu/emu.h"
#include "emu/net.h"
#include "amifiles_js.h"
#include "amiga.h"
#include "rom_store.h"
#include "settings.h"

static const char *TAG = "main";

static amiga_config_t s_cfg;
static uint8_t *s_kick_image, *s_ext_image;     /* the ROMs as loaded: amiga_init() swaps them into s_cfg's */
static const char *s_kick_name;

/* ---- Paula serial port over TCP: 127.0.0.1:2330 (Serial) and 127.0.0.1:2334 (MIDI) ---- */
static struct {
    emu_socket_t listen, client;
    uint16_t port;
    bool opened;
} s_ser_tcp[2] = {
    { EMU_NO_SOCKET, EMU_NO_SOCKET, 2330, false },
    { EMU_NO_SOCKET, EMU_NO_SOCKET, 2334, false },
};

static void serial_out(int ch)
{
    uint8_t b = (uint8_t)ch;
    for (int i = 0; i < 2; i++) {
        if (s_ser_tcp[i].client != EMU_NO_SOCKET) {
            (void)emu_net_send(s_ser_tcp[i].client, &b, 1);
        }
    }
}

static void serial_poll(void)
{
    for (int i = 0; i < 2; i++) {
        if (!s_ser_tcp[i].opened) {
            s_ser_tcp[i].opened = true;
            emu_socket_t fd = emu_net_listen(false, s_ser_tcp[i].port, 1);
            if (fd != EMU_NO_SOCKET) {
                emu_net_nonblocking(fd);
                s_ser_tcp[i].listen = fd;
            }
        }
        if (s_ser_tcp[i].listen != EMU_NO_SOCKET && s_ser_tcp[i].client == EMU_NO_SOCKET) {
            emu_socket_t c = emu_net_accept(s_ser_tcp[i].listen);
            if (c != EMU_NO_SOCKET) {
                emu_net_nonblocking(c);
                s_ser_tcp[i].client = c;
            }
        }
        if (s_ser_tcp[i].client != EMU_NO_SOCKET) {
            uint8_t buf[64];
            int n = emu_net_recv(s_ser_tcp[i].client, buf, sizeof(buf));
            if (n == 0 || n == -1) {
                emu_net_close(s_ser_tcp[i].client);
                s_ser_tcp[i].client = EMU_NO_SOCKET;
            } else {
                for (int k = 0; k < n; k++) {
                    amiga_serial_receive(buf[k]);
                }
            }
        }
    }
}

static void run_frame(void)
{
    serial_poll();
    amiga_run_frame();
}

/* ---- The battery-backed clock: its offset kept in NVS, from core 0 ---- */

static volatile int64_t s_rtc_offset;
static volatile bool s_rtc_dirty;

static void rtc_changed(int64_t offset)
{
    s_rtc_offset = offset;
    s_rtc_dirty = true;
}

/* The core's host-build write watch (esp32ami's AMI_WATCH), which it
 * reaches only when one is set: never here
 */
void ami_host_watch_hit(uint32_t addr, int bytes, uint32_t value)
{
    (void)addr;
    (void)bytes;
    (void)value;
}

/* ---- Memory: the most of each kind, first thing at power-on ---- */

#define CHIP_MAX        (2 * 1024 * 1024)
#define SLOW_MAX        (512 * 1024)
#define FAST_MAX        (8 * 1024 * 1024)
#define MB_FAST_MAX     (16 * 1024 * 1024)
#define Z3_FAST_MAX     (64 * 1024 * 1024)
#define RTG_VRAM_SIZE   (4 * 1024 * 1024)

static void reserve_memory(void)
{
    settings_load();
    s_rtc_offset = settings_load_rtc();
    s_cfg.chip = malloc(CHIP_MAX);              /* (16-byte aligned) */
    s_cfg.slow = malloc(SLOW_MAX);              /* (16-byte aligned) */
    s_cfg.fast = malloc(FAST_MAX);              /* (16-byte aligned) */
    s_cfg.mb_fast = malloc(MB_FAST_MAX);
    s_cfg.rom = malloc(ROM_MAX_SIZE);
    s_kick_image = malloc(ROM_MAX_SIZE);
    s_cfg.ext_rom = malloc(ROM_MAX_SIZE);
    s_ext_image = malloc(ROM_MAX_SIZE);
    s_cfg.opcode_tables = malloc(AMIGA_OPCODE_TABLES_SIZE);
    s_cfg.picture = calloc(1, amiga_picture_size());
    EMU_LOGI(TAG, "memory %s", s_cfg.chip && s_cfg.slow && s_cfg.fast && s_cfg.mb_fast && s_cfg.rom && s_kick_image &&
             s_cfg.opcode_tables && s_cfg.picture ? "ok" : "MISSING");
}

/* ---- Starting ---- */

static bool nv_loaded[2];

static void nv_path(int model, char path[1400])
{
    disks_path(path, 1400, model == AMIGA_CD32 ? "cd32.eeprom" : "cdtv.sram");
}

static bool load_nv(int model)
{
    if (model < AMIGA_CD32 || nv_loaded[model == AMIGA_CDTV]) return true;
    char path[1400];
    nv_path(model, path);
    size_t size;
    uint8_t *data = amiga_console_nv(model, &size);
    FILE *f = fopen(path, "rb");
    if (f) {
        bool ok = fread(data, 1, size, f) == size && fgetc(f) == EOF && !ferror(f);
        fclose(f);
        if (!ok) return false;
    } else if (errno == ENOENT) {
        memset(data, model == AMIGA_CD32 ? 0xff : 0, size);
    } else {
        return false;
    }
    nv_loaded[model == AMIGA_CDTV] = true;
    return true;
}

static void save_nv(void *arg)
{
    (void)arg;
    for (int model = AMIGA_CD32; model <= AMIGA_CDTV; model++) {
        if (!nv_loaded[model == AMIGA_CDTV] || !amiga_console_dirty(model)) continue;
        char path[1400], tmp[1410];
        nv_path(model, path);
        snprintf(tmp, sizeof(tmp), "%s.tmp", path);
        size_t size;
        uint8_t *data = amiga_console_nv(model, &size);
        FILE *f = fopen(tmp, "wb");
        bool ok = f && fwrite(data, 1, size, f) == size;
        if (f && fclose(f)) ok = false;
        if (ok && emu_rename(tmp, path)) amiga_console_saved(model);
        else EMU_LOGW(TAG, "Cannot save %s", path);
    }
}

static uint8_t pad_keys[8] = { [6] = 0x28, [7] = 0x2c };

static bool start(void)
{
    if (!s_cfg.chip || !s_cfg.slow || !s_cfg.fast || !s_cfg.rom || !s_kick_image || !s_cfg.picture) {
        emu_set_message("Not enough memory for the Amiga.");
        return false;
    }
    uint32_t size;
    bool ext = rom_store_has_extension(settings.kick);
    /* (into copies of their own, not straight into the working copies as on
     * the boards, which are short of PSRAM: a ROM that fails to load on a
     * Restart leaves the running machine's whole) */
    if (!rom_store_load(settings.kick, s_kick_image, &size, &s_kick_name) ||
        (ext && (!s_ext_image || !s_cfg.ext_rom || !rom_store_load_extension(settings.kick, s_ext_image)))) {
        static char text[1400];
        static const char *const names[KICK_COUNT] = {
            "Kickstart 1.3 (34.5)", "Kickstart 2.04 (37.175)", "Kickstart 2.05 (37.350)", "Kickstart 3.1 (40.63)",
            "Kickstart 1.2 (33.180)", "AROS ROM and its extension ROM", "Kickstart 3.0 (39.106) for the A1200",
            "Kickstart 3.1 (40.68) for the A1200", "Kickstart 2.04 (37.175) for the A3000",
            "Kickstart 3.1 (40.68) for the A3000", "Kickstart 3.0 (39.106) for the A4000",
            "Kickstart 3.1 (40.68) for the A4000",
            "CD32 3.1 and extension ROM", "Kickstart 1.3 and CDTV extension ROM",
        };
        snprintf(text, sizeof(text), "No %s: copy it into %s (any name: found by its version).",
                 names[settings.kick], emu_rom_dir());
        emu_set_message(text);
        return false;
    }
    s_cfg.extension = ext ? s_ext_image : NULL;
    s_cfg.model = settings.model;
    pad_keys[6] = settings.model == AMIGA_CD32 ? 0 : 0x28;
    s_cfg.chip_size = settings.chip_kb * 1024u;
    s_cfg.slow_size = settings.slow_kb * 1024u;
    if (settings.model == AMIGA_A3000 || settings.model == AMIGA_A4000) {
        s_cfg.fast_size = 0;
        s_cfg.mb_fast_size = settings.fast_kb * 1024u;
        s_cfg.z3_fast_size = (uint32_t)settings.z3_mb * 1024u * 1024u;
        if (s_cfg.z3_fast_size && !s_cfg.z3_fast) {
            s_cfg.z3_fast = malloc(Z3_FAST_MAX);
            if (!s_cfg.z3_fast) {
                s_cfg.z3_fast_size = 0;
            }
        }
        s_cfg.cpu_mhz = (settings.model == AMIGA_A3000 && settings.cpu == 1) ? 16 : 25;
        s_cfg.fpu = settings.model == AMIGA_A3000 ? (settings.cpu == 1 ? 1 : 2) : 0;
        s_cfg.cpu_type = (settings.model == AMIGA_A4000 && settings.cpu == 1) ? 1 : 0;
        if (settings.rtg) {
            if (!s_cfg.rtg_vram) {
                s_cfg.rtg_vram = calloc(1, RTG_VRAM_SIZE);
            }
        } else {
            free(s_cfg.rtg_vram);
            s_cfg.rtg_vram = NULL;
        }
    } else {
        s_cfg.fast_size = settings.fast_kb * 1024u;
        s_cfg.mb_fast_size = 0;
        s_cfg.z3_fast_size = 0;
        s_cfg.cpu_mhz = 0;
        s_cfg.fpu = 0;
        s_cfg.cpu_type = 0;
        free(s_cfg.rtg_vram);
        s_cfg.rtg_vram = NULL;
    }
    s_cfg.ecs = settings.model >= AMIGA_A600 || settings.chip_kb > 512 || settings.kick == KICK_204;
    s_cfg.ntsc = settings.ntsc;
    s_cfg.kickstart = s_kick_image;
    s_cfg.kickstart_size = size;
    s_cfg.rtc_offset = s_rtc_offset;
    s_cfg.rtc_changed = rtc_changed;
    s_cfg.rtc_before_2000 = settings.before_2000;
    s_cfg.serial = serial_out;
    if (!load_nv(settings.model)) {
        emu_set_message("Cannot read console save memory. Check the file size and permissions.");
        return false;
    }
    if (!amiga_init(&s_cfg)) {
        emu_set_message("The Amiga could not be set up: see the log.");
        return false;
    }
    return true;
}

/* Super-hires (ECS) frames: their pixels one to one on the panel, the
 * standard display window's 1280 (from lores pixel $81 on: the overscan at
 * the sides cut), all the lines, centred (the overscan above and below in
 * view)
 */
#define SHRES_FIRST     (4 * (0x81 - 108))
/* The Tab5's panel width: super-hires frames show 1280 columns one to one
 * there (the user's call), and so they keep that shape in the Pi's window
 */
#define BOARD_LCD_H_RES 1280

static void screen_mode(emu_screen_t *mode)
{
    mode->width = amiga_screen_width();
    mode->height = amiga_screen_height();
    mode->hz = amiga_screen_hz();
    if (amiga_rtg_active()) {
        mode->src_w = mode->width;
        mode->src_x = 0;
        mode->view_w = mode->width;
        mode->view_h = mode->height;
        return;
    }
    if (mode->width > AMIGA_SCREEN_WIDTH) {
        mode->src_w = mode->width - SHRES_FIRST < BOARD_LCD_H_RES ? mode->width - SHRES_FIRST : BOARD_LCD_H_RES;
        mode->src_x = SHRES_FIRST;
        mode->view_w = mode->src_w;
        mode->view_h = mode->height;
    }
}

static bool halted(void)
{
    amiga_status_t st;
    amiga_get_status(&st);
    return st.halted;
}

/* ---- Keyboard, mouse, joystick, touch ----
 *
 * Keys by position (a US/UK keyboard onto the Amiga's): F11 is Help, the
 * Windows/Command keys are the Amiga keys, Caps Lock toggles as the
 * Amiga's does. F12 makes the cursor keys and the numeric keypad (8 4 6 2,
 * 0 fire) the joystick in port 2, Alt its fire button. Gamepads (the
 * runtime's) are that joystick too (A fire, B the second button).
 */
#define K(code)     ((code) | 0x80)
static const uint8_t usage_to_amiga[0x68] = {
    [0x04] = K(0x20), [0x05] = K(0x35), [0x06] = K(0x33), [0x07] = K(0x22),     /* a b c d */
    [0x08] = K(0x12), [0x09] = K(0x23), [0x0A] = K(0x24), [0x0B] = K(0x25),     /* e f g h */
    [0x0C] = K(0x17), [0x0D] = K(0x26), [0x0E] = K(0x27), [0x0F] = K(0x28),     /* i j k l */
    [0x10] = K(0x37), [0x11] = K(0x36), [0x12] = K(0x18), [0x13] = K(0x19),     /* m n o p */
    [0x14] = K(0x10), [0x15] = K(0x13), [0x16] = K(0x21), [0x17] = K(0x14),     /* q r s t */
    [0x18] = K(0x16), [0x19] = K(0x34), [0x1A] = K(0x11), [0x1B] = K(0x32),     /* u v w x */
    [0x1C] = K(0x15), [0x1D] = K(0x31),                                         /* y z */
    [0x1E] = K(0x01), [0x1F] = K(0x02), [0x20] = K(0x03), [0x21] = K(0x04),     /* 1 2 3 4 */
    [0x22] = K(0x05), [0x23] = K(0x06), [0x24] = K(0x07), [0x25] = K(0x08),     /* 5 6 7 8 */
    [0x26] = K(0x09), [0x27] = K(0x0A),                                         /* 9 0 */
    [0x28] = K(0x44),       /* Return */
    [0x29] = K(0x45),       /* Esc */
    [0x2A] = K(0x41),       /* Backspace */
    [0x2B] = K(0x42),       /* Tab */
    [0x2C] = K(0x40),       /* Space */
    [0x2D] = K(0x0B),       /* - */
    [0x2E] = K(0x0C),       /* = */
    [0x2F] = K(0x1A),       /* [ */
    [0x30] = K(0x1B),       /* ] */
    [0x31] = K(0x0D),       /* \ */
    [0x32] = K(0x2B),       /* non-US # (next to Return) */
    [0x33] = K(0x29),       /* ; */
    [0x34] = K(0x2A),       /* ' */
    [0x35] = K(0x00),       /* ` */
    [0x36] = K(0x38),       /* , */
    [0x37] = K(0x39),       /* . */
    [0x38] = K(0x3A),       /* / */
    [0x3A] = K(0x50), [0x3B] = K(0x51), [0x3C] = K(0x52), [0x3D] = K(0x53),     /* F1-F4 */
    [0x3E] = K(0x54), [0x3F] = K(0x55), [0x40] = K(0x56), [0x41] = K(0x57),     /* F5-F8 */
    [0x42] = K(0x58), [0x43] = K(0x59),                                         /* F9 F10 */
    [0x44] = K(0x5F),       /* F11 -> Help */
    [0x4C] = K(0x46),       /* Delete -> Del */
    [0x4F] = K(0x4E),       /* Right */
    [0x50] = K(0x4F),       /* Left */
    [0x51] = K(0x4D),       /* Down */
    [0x52] = K(0x4C),       /* Up */
    [0x53] = K(0x5A),       /* Num Lock -> keypad ( */
    [0x54] = K(0x5C),       /* keypad / */
    [0x55] = K(0x5D),       /* keypad * */
    [0x56] = K(0x4A),       /* keypad - */
    [0x57] = K(0x5E),       /* keypad + */
    [0x58] = K(0x43),       /* keypad Enter */
    [0x59] = K(0x1D), [0x5A] = K(0x1E), [0x5B] = K(0x1F),                       /* keypad 1 2 3 */
    [0x5C] = K(0x2D), [0x5D] = K(0x2E), [0x5E] = K(0x2F),                       /* keypad 4 5 6 */
    [0x5F] = K(0x3D), [0x60] = K(0x3E), [0x61] = K(0x3F),                       /* keypad 7 8 9 */
    [0x62] = K(0x0F),       /* keypad 0 */
    [0x63] = K(0x3C),       /* keypad . */
#ifdef __APPLE__
    [0x64] = K(0x00),       /* Apple ISO ` ~ (left of Z) */
#else
    [0x64] = K(0x30),       /* non-US \ (the ISO key left of Z) */
#endif
    [0x67] = K(0x5B),       /* keypad = -> keypad ) */
};

/* Modifiers $E0-$E7: LCtrl LShift LAlt LGUI RCtrl RShift RAlt RGUI (one Ctrl) */
static const uint8_t modifier_to_amiga[8] = { 0x63, 0x60, 0x64, 0x66, 0x63, 0x61, 0x65, 0x67 };

static uint8_t s_modifiers;
static bool s_caps;
static bool s_joy_keys;             /* F12: cursor keys and keypad are the joystick */
static uint16_t s_joy_bits, s_joy_gamepads[EMU_PADS];

static uint16_t s_pad_state;

static void joystick_update(void)
{
    uint16_t b = s_joy_bits;
    for (int i = 0; i < EMU_PADS; i++) {
        b |= s_joy_gamepads[i];
    }
    __atomic_store_n(&s_pad_state, b, __ATOMIC_RELAXED);
    amiga_joystick(b);
}

static void gamepad(int pad, const emu_pad_t *p)
{
    if (s_cfg.model == AMIGA_CD32) {
        uint8_t f = p->physical;
        s_joy_gamepads[pad] = (p->buttons & 15) |
            (f & EMU_PAD_SOUTH ? AMIGA_JOY_FIRE : 0) | (f & EMU_PAD_EAST ? AMIGA_JOY_FIRE2 : 0) |
            (f & EMU_PAD_WEST ? AMIGA_JOY_GREEN : 0) | (f & EMU_PAD_NORTH ? AMIGA_JOY_YELLOW : 0) |
            (f & EMU_PAD_LB ? AMIGA_JOY_REVERSE : 0) | (f & EMU_PAD_RB ? AMIGA_JOY_FORWARD : 0) |
            (f & EMU_PAD_START ? AMIGA_JOY_PLAY : 0);
        joystick_update();
        return;
    }
    s_joy_gamepads[pad] = (uint8_t)((p->buttons & EMU_PAD_UP ? AMIGA_JOY_UP : 0) |
                                    (p->buttons & EMU_PAD_DOWN ? AMIGA_JOY_DOWN : 0) |
                                    (p->buttons & EMU_PAD_LEFT ? AMIGA_JOY_LEFT : 0) |
                                    (p->buttons & EMU_PAD_RIGHT ? AMIGA_JOY_RIGHT : 0) |
                                    (p->buttons & EMU_PAD_FIRE ? AMIGA_JOY_FIRE : 0) |
                                    (p->buttons & EMU_PAD_FIRE2 ? AMIGA_JOY_FIRE2 : 0));
    joystick_update();
}

static bool joystick_key(uint8_t usage, bool pressed)
{
    uint16_t b = 0;
    if (s_cfg.model == AMIGA_CD32 && usage >= 0x54 && usage <= 0x58) {
        static const uint16_t extra[] = { AMIGA_JOY_REVERSE, AMIGA_JOY_FORWARD, AMIGA_JOY_YELLOW,
                                          AMIGA_JOY_GREEN, AMIGA_JOY_PLAY };
        b = extra[usage - 0x54];
    } else if (s_cfg.model == AMIGA_CD32 && usage == 0x63) {
        b = AMIGA_JOY_FIRE2;
    } else switch (usage) {
    case 0x4F: case 0x5E: b = AMIGA_JOY_RIGHT; break;
    case 0x50: case 0x5C: b = AMIGA_JOY_LEFT; break;
    case 0x51: case 0x5A: b = AMIGA_JOY_DOWN; break;
    case 0x52: case 0x60: b = AMIGA_JOY_UP; break;
    case 0x5F: b = AMIGA_JOY_UP | AMIGA_JOY_LEFT; break;
    case 0x61: b = AMIGA_JOY_UP | AMIGA_JOY_RIGHT; break;
    case 0x59: b = AMIGA_JOY_DOWN | AMIGA_JOY_LEFT; break;
    case 0x5B: b = AMIGA_JOY_DOWN | AMIGA_JOY_RIGHT; break;
    case 0x62: case 0x5D: b = AMIGA_JOY_FIRE; break;
    default: return false;
    }
    s_joy_bits = pressed ? s_joy_bits | b : s_joy_bits & ~b;
    joystick_update();
    return true;
}

static void hid_key(uint8_t usage, bool pressed)
{
    if (usage >= 0xE0 && usage <= 0xE7) {
        int bit = usage - 0xE0;
        if (s_joy_keys && (bit == 2 || bit == 6)) {
            /* Alt is fire while the keys are the joystick */
            s_joy_bits = pressed ? s_joy_bits | AMIGA_JOY_FIRE : s_joy_bits & ~AMIGA_JOY_FIRE;
            joystick_update();
            return;
        }
        uint8_t code = modifier_to_amiga[bit];
        uint8_t mask = 0;
        for (int i = 0; i < 8; i++) {
            mask |= modifier_to_amiga[i] == code ? 1u << i : 0;
        }
        bool was = (s_modifiers & mask) != 0;
        s_modifiers = pressed ? s_modifiers | (1u << bit) : s_modifiers & ~(1u << bit);
        bool now = (s_modifiers & mask) != 0;
        if (was != now) {
            amiga_key(code, now);
        }
        return;
    }
    if (usage == 0x45) {            /* F12: keys <-> joystick */
        if (pressed) {
            s_joy_keys = !s_joy_keys;
            s_joy_bits = 0;
            joystick_update();
            EMU_LOGI(TAG, "cursor keys and keypad: %s", s_joy_keys ? "joystick" : "keys");
        }
        return;
    }
    if (usage == 0x39) {            /* Caps Lock: down while it's on */
        if (pressed) {
            s_caps = !s_caps;
            amiga_key(0x62, s_caps);
        }
        return;
    }
    if (s_joy_keys && joystick_key(usage, pressed)) {
        return;
    }
    if (usage < sizeof(usage_to_amiga) && usage_to_amiga[usage]) {
        amiga_key(usage_to_amiga[usage] & 0x7F, pressed);
    }
}

static uint8_t s_mouse_buttons;

static void hid_mouse(int dx, int dy, uint8_t buttons)
{
    s_mouse_buttons = buttons & 7;
    amiga_mouse(dx, dy, s_mouse_buttons);
}

/* The touch screen as a touchpad (the runtime's): its moves in the
 * picture's pixels, Workbench's hires pixels and half lines (a super-hires
 * frame's: two a hires one), a count each. A tap clicks the left button,
 * the long press holds the right one (the menus: move to an item, let go
 * to choose it).
 */
static void touchpad(int dx, int dy, uint8_t buttons)
{
    static int odd;                 /* a super-hires pixel left over */
    if (amiga_screen_width() > AMIGA_SCREEN_WIDTH) {
        odd += dx;
        dx = odd / 2;
        odd -= dx * 2;
    }
    amiga_mouse(dx, dy, buttons);
}

/* ---- Setup screen choices ---- */

enum { CHOICE_MODEL, CHOICE_CPU, CHOICE_KICK, CHOICE_CHIP, CHOICE_SLOW, CHOICE_FAST, CHOICE_Z3, CHOICE_RTG, CHOICE_VIDEO, CHOICE_CLOCK, CHOICES };

static const char *const model_names[] = { "A500", "A2000", "A600", "A1200", "A3000", "A4000", "CD32", "CDTV", "" };
static const char *const cpu_names_68000[] = { "68000\n7 MHz", "" };
static const char *const cpu_names_a1200[] = { "68EC020\n14 MHz", "" };
static const char *const cpu_names_a3000[] = { "68030 25 MHz\n+ 68882 FPU", "68030 16 MHz\n+ 68881 FPU", "" };
static const char *const cpu_names_a4000[] = { "68040\n25 MHz", "68EC030\n25 MHz", "" };
static const char *const kick_names_a500[] = { "1.2", "1.3", "2.04", "3.1", "AROS", "" };
static const uint8_t kicks_a500[] = { KICK_12, KICK_13, KICK_204, KICK_31, KICK_AROS };
static const char *const kick_names_a600[] = { "2.05", "3.1", "AROS", "" };
static const uint8_t kicks_a600[] = { KICK_205, KICK_31, KICK_AROS };
static const char *const kick_names_cd32[] = { "3.1", "" };
static const char *const kick_names_cdtv[] = { "1.3", "" };
static const char *const chip_names_cdtv[] = { "1 MB", "" };
static const char *const kick_names_a1200[] = { "3.0", "3.1", "AROS", "" };
static const uint8_t kicks_a1200[] = { KICK_30, KICK_31_A1200, KICK_AROS };
static const char *const kick_names_a3000[] = { "2.04", "3.1", "AROS", "" };
static const uint8_t kicks_a3000[] = { KICK_204_A3000, KICK_31_A3000, KICK_AROS };
static const char *const kick_names_a4000[] = { "3.0", "3.1", "AROS", "" };
static const uint8_t kicks_a4000[] = { KICK_30_A4000, KICK_31_A4000, KICK_AROS };
static const char *const chip_names[] = { "512 KB", "1 MB", "" };
static const char *const chip_names_a600[] = { "512 KB", "1 MB", "2 MB", "" };
static const char *const chip_names_a1200[] = { "2 MB", "" };
static const char *const chip_names_a3000[] = { "1 MB", "2 MB", "" };
static const uint16_t chip_sizes[] = { 512, 1024, 2048 };
/* The A500's trapdoor RAM (the A501 card) at $C00000: on the chip bus but
 * not for the chips, "slow RAM"; fast RAM (the 68000's own) is an
 * autoconfig board
 */
static const char *const slow_names[] = { "None", "512 KB trapdoor\n(at $C00000)", "" };
static const char *const slow_names_a600[] = { "None", "" };
static const char *const fast_names[] = { "None", "1 MB", "2 MB", "4 MB", "8 MB", "" };
static const uint16_t fast_sizes[] = { 0, 1024, 2048, 4096, 8192 };
static const char *const fast_names_a3000[] = { "None", "2 MB", "4 MB", "8 MB", "16 MB", "" };
static const uint16_t fast_sizes_a3000[] = { 0, 2048, 4096, 8192, 16384 };
static const char *const z3_names_none[] = { "None", "" };
static const char *const z3_names_a3000[] = { "None", "16 MB", "32 MB", "64 MB", "" };
static const uint8_t z3_sizes_a3000[] = { 0, 16, 32, 64 };
static const char *const rtg_names_none[] = { "None", "" };
static const char *const rtg_names_a3000[] = { "None", "Piccolo SD64\n4 MB Zorro III", "" };
static const char *const video_names[] = { "PAL\n50 Hz", "NTSC\n60 Hz", "" };
/* The clock's year: the year now, or the last one before 2000 with its
 * calendar (the core's rtc_before_2000: 2026 as 1998) for systems that
 * take no later year (Amix: "date: bad conversion" at boot). The buttons'
 * second lines name the years (clock_names())
 */
static char s_clock_now[32], s_clock_before[32];
static const char *s_clock_names[] = { s_clock_now, s_clock_before, "" };

/* Models without trapdoor slow RAM: A600, A1200, A3000, A4000 */
static bool gayle_model(void)
{
    return settings.model >= AMIGA_CD32 || settings.model == AMIGA_A600 || settings.model == AMIGA_A1200 ||
           settings.model == AMIGA_A3000 || settings.model == AMIGA_A4000;
}

static bool cpu32_model(void)
{
    return settings.model == AMIGA_A3000 || settings.model == AMIGA_A4000;
}

static int model_get(void)
{
    return settings.model;
}

static void model_set(int i)
{
    if (i >= AMIGA_A500 && i <= AMIGA_CDTV && i != settings.model) {
        settings_model_defaults(i);
        settings_save();
    }
}

/* The model's Kickstarts, the setup row's buttons in order */
static const uint8_t *kicks(int *n)
{
    static const uint8_t cd32[] = { KICK_CD32 }, cdtv[] = { KICK_CDTV };
    switch (settings.model) {
    case AMIGA_CD32: *n = 1; return cd32;
    case AMIGA_CDTV: *n = 1; return cdtv;
    case AMIGA_A600:
        *n = sizeof(kicks_a600);
        return kicks_a600;
    case AMIGA_A1200:
        *n = sizeof(kicks_a1200);
        return kicks_a1200;
    case AMIGA_A3000:
        *n = sizeof(kicks_a3000);
        return kicks_a3000;
    case AMIGA_A4000:
        *n = sizeof(kicks_a4000);
        return kicks_a4000;
    default:
        *n = sizeof(kicks_a500);
        return kicks_a500;
    }
}

/* The model's chip RAM sizes (the row's buttons): slice of chip_sizes */
static const uint16_t *chips(int *n)
{
    if (settings.model == AMIGA_A3000) {
        *n = 2;
        return chip_sizes + 1;
    }
    if (settings.model >= AMIGA_CD32) {
        *n = 1;
        return chip_sizes + (settings.model == AMIGA_CD32 ? 2 : 1);
    }
    *n = settings.model == AMIGA_A600 ? 3 : (settings.model == AMIGA_A1200 || settings.model == AMIGA_A4000) ? 1 : 2;
    return (settings.model == AMIGA_A1200 || settings.model == AMIGA_A4000) ? chip_sizes + 2 : chip_sizes;
}

static int kick_get(void)
{
    int n;
    const uint8_t *k = kicks(&n);
    for (int i = 0; i < n; i++) {
        if (k[i] == settings.kick) {
            return i;
        }
    }
    return 0;
}

static void kick_set(int i)
{
    int n;
    const uint8_t *k = kicks(&n);
    if (i >= 0 && i < n) {
        settings.kick = k[i];
        settings_save();
    }
}

static int chip_get(void)
{
    int n;
    const uint16_t *sizes = chips(&n);
    for (int i = 0; i < n; i++) {
        if (sizes[i] == settings.chip_kb) {
            return i;
        }
    }
    return 0;
}

static void chip_set(int i)
{
    int n;
    const uint16_t *sizes = chips(&n);
    if (i >= 0 && i < n && settings_chip_ok(settings.model, sizes[i])) {
        settings.chip_kb = sizes[i];
        settings_save();
    }
}

static int slow_get(void)
{
    return settings.slow_kb ? 1 : 0;
}

static void slow_set(int i)
{
    if (i == 0 || (i == 1 && settings_slow_ok(settings.model, 512))) {
        settings.slow_kb = i ? 512 : 0;
        settings_save();
    }
}

static int fast_get(void)
{
    const uint16_t *sizes = cpu32_model() ? fast_sizes_a3000 : fast_sizes;
    for (int i = 0; i < 5; i++) {
        if (sizes[i] == settings.fast_kb) {
            return i;
        }
    }
    return 0;
}

static void fast_set(int i)
{
    const uint16_t *sizes = cpu32_model() ? fast_sizes_a3000 : fast_sizes;
    if (i >= 0 && i < 5) {
        settings.fast_kb = sizes[i];
        settings_save();
    }
}

static int z3_get(void)
{
    if (!cpu32_model()) {
        return 0;
    }
    for (int i = 0; i < 4; i++) {
        if (z3_sizes_a3000[i] == settings.z3_mb) {
            return i;
        }
    }
    return 0;
}

static void z3_set(int i)
{
    if (cpu32_model() && i >= 0 && i < 4) {
        settings.z3_mb = z3_sizes_a3000[i];
        settings_save();
    }
}

static int cpu_get(void)
{
    return cpu32_model() ? settings.cpu : 0;
}

static void cpu_set(int i)
{
    if (cpu32_model() && (i == 0 || i == 1)) {
        settings.cpu = (uint8_t)i;
        settings_save();
    }
}

static const char *const *clock_names(void)
{
    time_t t = time(NULL) + (time_t)s_rtc_offset;
    struct tm tm;
    int y = localtime_r(&t, &tm) ? tm.tm_year + 1900 : 2000;
    int before = y >= 2000 ? y - 28 * ((y - 2000) / 28 + 1) : y;
    snprintf(s_clock_now, sizeof(s_clock_now), "The year now\n%d", y);
    snprintf(s_clock_before, sizeof(s_clock_before), "Before 2000\n%d", before);
    return s_clock_names;
}

static int clock_get(void)
{
    return settings.before_2000;
}

static void clock_set(int i)
{
    if (i == 0 || i == 1) {
        settings.before_2000 = (uint8_t)i;
        settings_save();
    }
}

static int rtg_get(void)
{
    return cpu32_model() ? settings.rtg : 0;
}

static void rtg_set(int i)
{
    if (cpu32_model() && (i == 0 || i == 1)) {
        settings.rtg = (uint8_t)i;
        settings_save();
    }
}

static int video_get(void)
{
    return settings.ntsc;
}

static void video_set(int i)
{
    if (i == 0 || i == 1) {
        settings.ntsc = (uint8_t)i;
        settings_save();
    }
}

static const emu_choice_t choices[CHOICES] = {
    { "Model", model_names, model_get, model_set, false },
    { "CPU", cpu_names_68000, cpu_get, cpu_set, false },
    { "Kickstart", kick_names_a500, kick_get, kick_set, false },
    { "Chip RAM", chip_names, chip_get, chip_set, false },
    { "Slow RAM", slow_names, slow_get, slow_set, false },
    { "Fast RAM", fast_names, fast_get, fast_set, false },
    { "Z3 Fast RAM", z3_names_none, z3_get, z3_set, false },
    { "RTG Graphics", rtg_names_none, rtg_get, rtg_set, false },
    { "Video", video_names, video_get, video_set, false },
    { "Clock year", s_clock_names, clock_get, clock_set, false },
};

/* The Kickstart and memory rows follow the model */
static const char *const *choice_names(int i)
{
    switch (i) {
    case CHOICE_CPU:
        if (settings.model == AMIGA_CD32) return cpu_names_a1200;
        return settings.model == AMIGA_A1200   ? cpu_names_a1200
               : settings.model == AMIGA_A3000 ? cpu_names_a3000
               : settings.model == AMIGA_A4000 ? cpu_names_a4000
                                               : cpu_names_68000;
    case CHOICE_KICK:
        if (settings.model == AMIGA_CD32) return kick_names_cd32;
        if (settings.model == AMIGA_CDTV) return kick_names_cdtv;
        return settings.model == AMIGA_A600    ? kick_names_a600
               : settings.model == AMIGA_A1200 ? kick_names_a1200
               : settings.model == AMIGA_A3000 ? kick_names_a3000
               : settings.model == AMIGA_A4000 ? kick_names_a4000
                                               : kick_names_a500;
    case CHOICE_CHIP:
        if (settings.model == AMIGA_CD32) return chip_names_a1200;
        if (settings.model == AMIGA_CDTV) return chip_names_cdtv;
        return settings.model == AMIGA_A600    ? chip_names_a600
               : settings.model == AMIGA_A1200 ? chip_names_a1200
               : settings.model == AMIGA_A3000 ? chip_names_a3000
               : settings.model == AMIGA_A4000 ? chip_names_a1200
                                               : chip_names;
    case CHOICE_SLOW:
        return gayle_model() ? slow_names_a600 : slow_names;
    case CHOICE_FAST:
        return cpu32_model() ? fast_names_a3000 : fast_names;
    case CHOICE_Z3:
        return cpu32_model() ? z3_names_a3000 : z3_names_none;
    case CHOICE_RTG:
        return cpu32_model() ? rtg_names_a3000 : rtg_names_none;
    case CHOICE_CLOCK:
        return clock_names();
    default:
        return NULL;
    }
}

/* ---- Drives: DF0:, DF1: (ADF, written tracks to the card), DH0:, DH1:
 * (HDF: our hard disk board with 1.3 and 2.04; with 2.05 and 3.1 Gayle's
 * IDE takes DH0:, the board DH1:) ---- */

#define CD_DRIVE        (AMIGA_FLOPPIES + AMIGA_HARD_DISKS)
#define DRIVES          (CD_DRIVE + 1)

static const char *const extensions[] = { ".adf", ".ipf", ".rp9", ".hdf", ".iso", ".bin", ".cue", ".tap", NULL };
static const char *const drive_names[DRIVES] = { "DF0:", "DF1:", "DH0:", "DH1:", "CD0:" };
/* (hard disks in whole cylinders of 16 x 63 blocks) */
#define HD_MB(n)        ((uint32_t)(n) * 1048576u / 516096u * 516096u)
static const disks_size_t sizes[] = {
    { 901120, "880 KB" },
    { HD_MB(20), "20 MB hard disk (formatted on the Amiga)" },
    { HD_MB(50), "50 MB hard disk (formatted on the Amiga)" },
    { HD_MB(100), "100 MB hard disk (formatted on the Amiga)" },
};

static bool has_ext(const char *name, const char *ext)
{
    size_t n = strlen(name), e = strlen(ext);
    return n > e && strcasecmp(name + n - e, ext) == 0;
}

/* Hard disk images (and RP9s with one) for DH0:, the rest for the floppies;
 * CD0: takes CD images, and on the A3000 a tape (.tap: the SCSI tape drive,
 * Amix's installation tape)
 */
static bool disk_accepts(int drive, const char *name)
{
    bool cd = has_ext(name, ".iso") || has_ext(name, ".bin") || has_ext(name, ".cue") || has_ext(name, ".tap");
    if (cd || drive == CD_DRIVE) return cd && drive == CD_DRIVE;
    bool hd = drive >= AMIGA_FLOPPIES;
    if (has_ext(name, ".rp9")) {
        char path[1400];
        disks_path(path, sizeof(path), name);     /* (a name from the command line is a path) */
        return amiga_rp9_hard_disk(path) == hd;
    }
    return has_ext(name, ".hdf") == hd;
}

static bool disk_takes_blank(int drive)
{
    return drive != CD_DRIVE;
}

static uint32_t disk_default_size(int drive)
{
    return drive >= AMIGA_FLOPPIES ? HD_MB(50) : 901120;
}

static const char *disk_extension_for(uint32_t bytes)
{
    return bytes > 901120 ? ".hdf" : ".adf";
}

/* The machine an RP9 in a boot drive (DF0:, DH0:) names, read as it goes
 * in: the setup screen and the web page offer it (disk_offer())
 */
static amiga_rp9_machine_t s_wants[AMIGA_FLOPPIES + AMIGA_HARD_DISKS];
static bool s_has_wants[AMIGA_FLOPPIES + AMIGA_HARD_DISKS];

static bool disk_insert(int drive, const char *path)
{
    if (drive == CD_DRIVE) {
        amiga_cd_eject();
        amiga_tape_eject();
        return has_ext(path, ".tap") ? amiga_tape_insert(path) : amiga_cd_insert(path);
    }
    bool ok = drive >= AMIGA_FLOPPIES ? amiga_hd_insert(drive - AMIGA_FLOPPIES, path)
                                      : amiga_floppy_insert(drive, path);
    s_has_wants[drive] = ok && (drive == 0 || drive == AMIGA_FLOPPIES) && has_ext(path, ".rp9") &&
                         amiga_rp9_machine(path, &s_wants[drive]);
    return ok;
}

/* An RP9 package with several floppies in DF0: and DF1: at once: each
 * drive gets a disk of its own (amiga_floppy_insert()); in two hard disk
 * drives the unpacked image would be one file */
static bool disk_shared(int drive, int other, const char *path)
{
    return drive < AMIGA_FLOPPIES && other < AMIGA_FLOPPIES && has_ext(path, ".rp9") &&
           amiga_rp9_floppies(path) > 1;
}

static void disk_eject(int drive)
{
    if (drive == CD_DRIVE) {
        amiga_cd_eject();
        amiga_tape_eject();
        return;
    }
    s_has_wants[drive] = false;
    if (drive >= AMIGA_FLOPPIES) {
        amiga_hd_eject(drive - AMIGA_FLOPPIES);
    } else {
        amiga_floppy_eject(drive);
    }
}

/* A Kickstart version (130, 310, ...) as one of this model's choices */
static int kick_for(int model, int version)
{
    if (model == AMIGA_A3000) {
        return version < 300 ? KICK_204_A3000 : KICK_31_A3000;
    }
    if (model == AMIGA_A4000) {
        return version < 310 ? KICK_30_A4000 : KICK_31_A4000;
    }
    if (model == AMIGA_A1200) {
        return version == 300 ? KICK_30 : KICK_31_A1200;
    }
    if (model == AMIGA_A600) {
        return version >= 300 ? KICK_31 : KICK_205;
    }
    return version <= 120 ? KICK_12 : version < 200 ? KICK_13 : version < 300 ? KICK_204 : KICK_31;
}

static const char *ram_text(char *buf, size_t len, int kb)
{
    snprintf(buf, len, kb >= 1024 ? "%d MB" : "%d KB", kb >= 1024 ? kb / 1024 : kb);
    return buf;
}

/* "Ants wants an A500+: 1 MB chip RAM, 1 MB fast RAM, Kickstart 1.3" while
 * the settings are otherwise
 */
static const char *disk_offer(int drive)
{
    if (drive == CD_DRIVE) return NULL;
    static char text[AMIGA_FLOPPIES + AMIGA_HARD_DISKS][160];
    const amiga_rp9_machine_t *w = &s_wants[drive];
    if (!s_has_wants[drive] || (settings.model == w->model && settings.kick == kick_for(w->model, w->kickstart) &&
                                settings.chip_kb == w->chip_kb && settings.slow_kb == w->slow_kb &&
                                settings.fast_kb == w->fast_kb && settings.z3_mb == w->z3_mb)) {
        return NULL;
    }
    char chip[16], t[16], slow[32] = "", fast[32] = "", z3[32] = "";
    ram_text(chip, sizeof(chip), w->chip_kb);
    if (w->slow_kb) {
        snprintf(slow, sizeof(slow), ", %s slow RAM", ram_text(t, sizeof(t), w->slow_kb));
    }
    if (w->fast_kb) {
        snprintf(fast, sizeof(fast), ", %s fast RAM", ram_text(t, sizeof(t), w->fast_kb));
    }
    if (w->z3_mb) {
        snprintf(z3, sizeof(z3), ", %d MB Z3 RAM", w->z3_mb);
    }
    const char *name = strcmp(w->system, "a-500plus") == 0 ? "A500+" : model_names[w->model];
    snprintf(text[drive], sizeof(text[drive]), "%.60s wants an %s: %s chip RAM%s%s%s, Kickstart %d.%d", w->title, name,
             chip, slow, fast, z3, w->kickstart / 100, w->kickstart % 100 / 10);
    return text[drive];
}

/* The settings the package names (the caller restarts the machine) */
static void disk_take_offer(int drive)
{
    if (drive == CD_DRIVE) return;
    const amiga_rp9_machine_t *w = &s_wants[drive];
    if (!s_has_wants[drive]) {
        return;
    }
    settings_model_defaults(w->model);
    int kick = kick_for(w->model, w->kickstart);
    if (settings_kick_ok(w->model, kick)) {
        settings.kick = (uint8_t)kick;
    }
    if (settings_chip_ok(w->model, w->chip_kb)) {
        settings.chip_kb = (uint16_t)w->chip_kb;
    }
    if (settings_slow_ok(w->model, w->slow_kb)) {
        settings.slow_kb = (uint16_t)w->slow_kb;
    }
    if (settings_fast_ok(w->model, w->fast_kb)) {
        settings.fast_kb = (uint16_t)w->fast_kb;
    }
    if (settings_z3_ok(w->model, w->z3_mb)) {
        settings.z3_mb = (uint8_t)w->z3_mb;
    }
    settings_save();
    EMU_LOGI(TAG, "set up as %s wants", w->title);
}

static const char *disk_path(int drive)
{
    if (drive == CD_DRIVE) return amiga_cd_path();
    return drive >= AMIGA_FLOPPIES ? amiga_hd_path(drive - AMIGA_FLOPPIES) : amiga_floppy_path(drive);
}

static bool disk_write_protected(int drive)
{
    if (drive == CD_DRIVE) return true;
    return drive >= AMIGA_FLOPPIES ? amiga_hd_write_protected(drive - AMIGA_FLOPPIES)
                                   : amiga_floppy_write_protected(drive);
}

static bool disk_create(const char *path, uint32_t bytes)
{
    return bytes > 901120 ? amiga_hd_create(path, bytes) : amiga_floppy_create(path);
}

/* A package deleted or replaced: its unpacked disks go too
 * (".<name>.rp9.<n>.adf", ".<name>.rp9.hdf")
 */
static void disk_removed(const char *path)
{
    if (!has_ext(path, ".rp9")) {
        return;
    }
    const char *slash = strrchr(path, '/');
    int dir = slash ? (int)(slash - path + 1) : 0;
    const char *base = slash ? slash + 1 : path;
    char copy[256];
    for (int n = 1; n <= 8; n++) {
        snprintf(copy, sizeof(copy), "%.*s.%s.%d.adf", dir, path, base, n);
        remove(copy);
    }
    snprintf(copy, sizeof(copy), "%.*s.%s.hdf", dir, path, base);
    remove(copy);
}

static const disks_config_t disks = {
    .folder = "amiga",
    .extensions = extensions,
    .description = "Disks (.ADF, .HDF), CD images (.ISO, .BIN, .CUE), games (.RP9) and A3000 tapes (.TAP)",
    .title = "Disks",
    .button = "Disks",
    .nvs_namespace = "amifloppy",
    .drives = DRIVES,
    .drive_names = drive_names,
    .new_prefix = "BLANK",
    .new_extension = ".adf",
    .sizes = sizes,
    .size_count = sizeof(sizes) / sizeof(sizes[0]),
    .max_upload = 900ull * 1024 * 1024,
    .insert = disk_insert,
    .eject = disk_eject,
    .path = disk_path,
    .write_protected = disk_write_protected,
    .create = disk_create,
    .removed = disk_removed,
    .accepts = disk_accepts,
    .offer = disk_offer,
    .take_offer = disk_take_offer,
    .takes_blank = disk_takes_blank,
    .default_size = disk_default_size,
    .extension_for = disk_extension_for,
    .shared = disk_shared,
};

static void flush(void *arg)
{
    (void)arg;
    amiga_floppy_flush();
}

static void every_second(void);

static void shutdown(void)
{
    amiga_cd_eject();
    save_nv(NULL);
    every_second();             /* the clock's offset */
    amiga_floppy_flush();
}

/* The clock's new offset to the settings; written tracks to the file once
 * the disk has been still for 2 s
 */
static void every_second(void)
{
    if (amiga_console_dirty(AMIGA_CD32) || amiga_console_dirty(AMIGA_CDTV)) emu_paused(save_nv, NULL);
    if (s_rtc_dirty) {
        s_rtc_dirty = false;
        settings_save_rtc(s_rtc_offset);
    }
    static int dirty_for;
    if (amiga_floppy_dirty()) {
        if (++dirty_for >= 2) {
            emu_paused(flush, NULL);
            dirty_for = 0;
        }
    } else {
        dirty_for = 0;
    }
}

/* ---- Status ---- */

static const char *const models[] = { "Amiga 500", "Amiga 2000", "Amiga 600", "Amiga 1200", "Amiga 3000", "Amiga 4000", "Amiga CD32", "Commodore CDTV" };

/* A register's set bits by the HRM's names ("PORTS, VERTB"), the names of
 * bits 0-14
 */
static void bit_names(char *buf, size_t len, uint16_t v, const char *const names[15])
{
    size_t n = 0;
    buf[0] = '\0';
    for (int b = 0; b < 15 && n < len; b++) {
        if ((v & (1u << b)) && names[b]) {
            n += (size_t)snprintf(buf + n, len - n, "%s%s", n ? ", " : "", names[b]);
        }
    }
}

/* INTENA's and INTREQ's bits (the four audio ones as AUD0-3 when all set) */
static void int_names(char *buf, size_t len, uint16_t v)
{
    static const char *const names[15] = {
        "TBE", "DSKBLK", "SOFT", "PORTS", "COPER", "VERTB", "BLIT", "AUD0", "AUD1", "AUD2", "AUD3",
        "RBF", "DSKSYN", "EXTER", NULL,
    };
    static const char *const all_audio[15] = {
        "TBE", "DSKBLK", "SOFT", "PORTS", "COPER", "VERTB", "BLIT", "AUD0-3", NULL, NULL, NULL,
        "RBF", "DSKSYN", "EXTER", NULL,
    };
    bit_names(buf, len, v, (v & 0x0780) == 0x0780 ? all_audio : names);
}

/* Bytes as base64 (n a multiple of 3), NUL-terminated: its length */
static size_t base64(char *out, const uint8_t *in, size_t n)
{
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i + 2 < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (uint32_t)in[i + 1] << 8 | in[i + 2];
        out[o++] = digits[(v >> 18) & 63];
        out[o++] = digits[(v >> 12) & 63];
        out[o++] = digits[(v >> 6) & 63];
        out[o++] = digits[v & 63];
    }
    out[o] = '\0';
    return o;
}

/* The machine card's rows: the state now (the core's plain copies) */
static void status_rows(emu_json_t *j)
{
    char text[400];
    amiga_chips_t c;
    amiga_get_chips(&c);
    bool aga = s_cfg.model == AMIGA_A1200 || s_cfg.model == AMIGA_CD32 || s_cfg.model == AMIGA_A4000;

    /* System: the CPU and its clock (the crystal's: PAL 28.37516 MHz, NTSC 28.63636), RAM */
    int n;
    if (s_cfg.model == AMIGA_A4000 && s_cfg.cpu_type == 1) {
        n = snprintf(text, sizeof(text), "%s: a 68EC030 at 25 MHz (cache %s), %u MB chip RAM",
                     models[s_cfg.model], (c.cacr & 1) ? "on" : "off", (unsigned)(s_cfg.chip_size >> 20));
    } else if (s_cfg.model == AMIGA_A4000) {
        n = snprintf(text, sizeof(text), "%s: a 68040 at %d MHz (cache %s), %u MB chip RAM",
                     models[s_cfg.model], s_cfg.cpu_mhz ? s_cfg.cpu_mhz : 25,
                     (c.cacr & 0x8000u) ? "on" : "off", (unsigned)(s_cfg.chip_size >> 20));
    } else if (s_cfg.model == AMIGA_A3000) {
        n = snprintf(text, sizeof(text), "%s: a 68030 at %d MHz + 6888%d FPU (cache %s), %u MB chip RAM",
                     models[s_cfg.model], s_cfg.cpu_mhz ? s_cfg.cpu_mhz : 25, s_cfg.fpu == 1 ? 1 : 2,
                     (c.cacr & 1) ? "on" : "off", (unsigned)(s_cfg.chip_size >> 20));
    } else if (aga) {
        n = snprintf(text, sizeof(text), "%s: a 68EC020 at %s MHz (cache %s), %u MB chip RAM",
                     models[s_cfg.model], s_cfg.ntsc ? "14.32" : "14.19",
                     (c.cacr & 1) ? ((c.cacr & 2) ? "on, frozen" : "on") : "off",
                     (unsigned)(s_cfg.chip_size >> 20));
    } else {
        n = snprintf(text, sizeof(text), "%s: a 68000 at %s MHz, %u KB chip RAM", models[s_cfg.model],
                     s_cfg.ntsc ? "7.16" : "7.09", (unsigned)(s_cfg.chip_size >> 10));
    }
    if (s_cfg.slow_size) {
        n += snprintf(text + n, sizeof(text) - n, ", %u KB slow RAM", (unsigned)(s_cfg.slow_size >> 10));
    }
    if (s_cfg.mb_fast_size) {
        n += snprintf(text + n, sizeof(text) - n, ", %u MB 32-bit fast RAM", (unsigned)(s_cfg.mb_fast_size >> 20));
    }
    if (s_cfg.fast_size) {
        snprintf(text + n, sizeof(text) - n, ", %u MB fast RAM", (unsigned)(s_cfg.fast_size >> 20));
    }
    emu_json_row(j, "System", text);

    snprintf(text, sizeof(text), "%s from %s: %s%s", s_kick_name ? s_kick_name : "-",
             rom_store_source() ? rom_store_source() : "-",
             s_cfg.kickstart_size > 256 * 1024 ? "512 KB at $F80000" : "256 KB at $FC0000 (and $F80000)",
             c.ext_rom ? ", its extension at $E00000" : "");
    emu_json_row(j, "Kickstart", text);

    /* Memory: the RAM's map now (autoconfig places the fast RAM; the
     * overlay puts the ROM over chip RAM's start after a reset)
     */
    n = snprintf(text, sizeof(text), "Chip RAM $000000-$%06lX%s", (unsigned long)(s_cfg.chip_size - 1),
                 c.ovl ? " (the ROM over its start: OVL)" : "");
    if (s_cfg.slow_size) {
        n += snprintf(text + n, sizeof(text) - n, ", slow RAM $C00000-$%06lX",
                      (unsigned long)(0xC00000 + s_cfg.slow_size - 1));
    }
    if (s_cfg.mb_fast_size && c.mb_fast_base) {
        n += snprintf(text + n, sizeof(text) - n, ", 32-bit fast RAM $%08lX-$%08lX", (unsigned long)c.mb_fast_base,
                      (unsigned long)(c.mb_fast_base + s_cfg.mb_fast_size - 1));
    }
    if (s_cfg.z3_fast_size && c.z3_base) {
        n += snprintf(text + n, sizeof(text) - n, ", Z3 fast RAM $%08lX-$%08lX", (unsigned long)c.z3_base,
                      (unsigned long)(c.z3_base + s_cfg.z3_fast_size - 1));
    } else if (s_cfg.z3_fast_size) {
        n += snprintf(text + n, sizeof(text) - n, ", Z3 fast RAM not configured yet");
    }
    if (s_cfg.fast_size && c.fast_base) {
        n += snprintf(text + n, sizeof(text) - n, ", fast RAM $%06lX-$%06lX", (unsigned long)c.fast_base,
                      (unsigned long)(c.fast_base + s_cfg.fast_size - 1));
    } else if (s_cfg.fast_size) {
        n += snprintf(text + n, sizeof(text) - n, ", fast RAM not configured yet");
    }
    emu_json_row(j, "Memory", text);

    /* Free memory by Kickstart's lists */
    amiga_mem_free_t mem[3];
    if (amiga_mem_free(&mem[0], &mem[1], &mem[2])) {
        static const char *const labels[] = { "Free chip RAM", "Free slow RAM", "Free fast RAM" };
        const uint32_t sizes[] = { s_cfg.chip_size, s_cfg.slow_size,
                                   s_cfg.fast_size + s_cfg.mb_fast_size + s_cfg.z3_fast_size };
        for (int k = 0; k < 3; k++) {
            if (!mem[k].found || sizes[k] == 0 || mem[k].free > sizes[k]) {
                continue;               /* (a program that took over the memory: its lists gone) */
            }
            bool mb = sizes[k] >= 1024 * 1024;
            int len = snprintf(text, sizeof(text), "%lu KB of %lu %s", (unsigned long)(mem[k].free / 1024),
                               (unsigned long)(mb ? sizes[k] >> 20 : sizes[k] >> 10), mb ? "MB" : "KB");
            if (mem[k].largest && mem[k].largest / 1024 < mem[k].free / 1024) {
                snprintf(text + len, sizeof(text) - len, " <span class=\"dim\">(largest block %lu KB)</span>",
                         (unsigned long)(mem[k].largest / 1024));
            }
            int used = 100 - (int)((uint64_t)mem[k].free * 100 / sizes[k]);
            emu_json_row_bar(j, labels[k], text, used < 0 ? 0 : used);
        }
    }

    /* Chipset: Agnus's and Denise's IDs as programs read them */
    unsigned agnus = c.agnus_id;
    if (aga) {
        n = snprintf(text, sizeof(text), "AGA: Alice (VPOSR ID $%02X), Lisa (DENISEID $%02X)", agnus,
                     c.denise_id & 0xFF);
    } else if (s_cfg.ecs) {
        n = snprintf(text, sizeof(text), "ECS: Super Agnus %s (VPOSR ID $%02X), Super Denise 8373 (DENISEID $%02X)",
                     s_cfg.model == AMIGA_A600 ? "8375" : "8372", agnus, c.denise_id & 0xFF);
    } else {
        n = snprintf(text, sizeof(text), "OCS: Agnus %s (VPOSR ID $%02X), Denise 8362 (no DENISEID)",
                     s_cfg.ntsc ? "8370" : "8371", agnus);
    }
    if (c.ntsc_beam != s_cfg.ntsc) {
        snprintf(text + n, sizeof(text) - n, "; the beam %s by BEAMCON0", c.ntsc_beam ? "NTSC" : "PAL");
    }
    emu_json_row(j, "Chipset", text);

    /* Screen: the mode most lines of the last frame have */
    static amiga_screen_t scr;      /* (~160 bytes: off the web server's stack) */
    amiga_get_screen(&scr);
    char sprites[32] = "", what[48];
    for (int i = 0, k = 0; i < 8; i++) {
        if (scr.sprites & (1u << i)) {
            int last = i;
            while (last < 7 && (scr.sprites & (2u << last))) {
                last++;
            }
            k += last > i + 1 ? snprintf(sprites + k, sizeof(sprites) - k, "%s%d-%d", k ? ", " : "", i, last)
                              : snprintf(sprites + k, sizeof(sprites) - k, "%s%d", k ? ", " : "", i);
            i = last > i + 1 ? last : i;
        }
    }
    if (scr.planes == 0) {
        n = snprintf(text, sizeof(text), "No bitplanes (the background colour only)");
    } else {
        uint16_t con0 = scr.bplcon0;
        bool shres = con0 & 0x0040, hires = con0 & 0x8000, lace = con0 & 0x0004;
        bool ham = con0 & 0x0800, dpf = con0 & 0x0400;
        if (ham) {
            snprintf(what, sizeof(what), scr.planes == 8 ? "HAM8: 262144 colours" : "HAM: 4096 colours");
        } else if (dpf) {
            snprintf(what, sizeof(what), "dual playfield, %u + %u colours", (1u << ((scr.planes + 1) / 2)) - 1,
                     (1u << (scr.planes / 2)) - 1);
        } else if (scr.planes == 6 && !(aga && (scr.bplcon2 & 0x0200))) {
            snprintf(what, sizeof(what), "extra half-brite: 64 colours");
        } else {
            snprintf(what, sizeof(what), "%u colours", 1u << scr.planes);
        }
        n = snprintf(text, sizeof(text), "%s%s, %d bitplane%s, %s: %d × %d (BPLCON0 $%04X%s",
                     shres ? "Super-hires" : hires ? "Hires" : "Lores", lace ? " interlaced" : "", scr.planes,
                     scr.planes == 1 ? "" : "s", what, scr.width, scr.lines * (lace ? 2 : 1), con0,
                     aga && (scr.fmode & 3) ? ", FMODE " : ")");
        if (aga && (scr.fmode & 3)) {
            n += snprintf(text + n, sizeof(text) - n, "$%04X)", scr.fmode);
        }
        if (scr.modes > 1) {
            n += snprintf(text + n, sizeof(text) - n, ", %d modes on screen", scr.modes);
        }
    }
    snprintf(text + n, sizeof(text) - n, "; %s%s; the copper list at $%06lX",
             !sprites[0] ? "no sprites" : (scr.sprites & (scr.sprites - 1)) ? "sprites " : "sprite ", sprites,
             (unsigned long)c.cop1lc);
    emu_json_row(j, "Screen", text);

    /* Palette: the first 32 colour registers as a strip, a 32 x 1 BMP (as
     * CSS swatches 32 colours took ~500 bytes; the whole reply has 4 KB,
     * esp32emu's STATUS_SIZE)
     */
    static const char start[] = "<img style=width:100%;height:1.2em;image-rendering:pixelated "
                                "src=data:image/bmp;base64,";
    uint8_t bmp[54 + 32 * 3] = {
        'B', 'M', sizeof(bmp), 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0,          /* the file: its size, the pixels' offset */
        40, 0, 0, 0, 32, 0, 0, 0, 1, 0, 0, 0, 1, 0, 24, 0,                  /* 32 x 1, 24 bits a pixel */
    };
    for (int i = 0; i < 32; i++) {
        bmp[54 + 3 * i] = (uint8_t)scr.color[i];                           /* B, G, R */
        bmp[55 + 3 * i] = (uint8_t)(scr.color[i] >> 8);
        bmp[56 + 3 * i] = (uint8_t)(scr.color[i] >> 16);
    }
    static char strip[64 + sizeof(start) + 4 * sizeof(bmp) / 3];     /* (no '=': unquoted) */
    n = snprintf(strip, sizeof(strip), "%s%s", aga ? "Colours 0-31 of 256 (24-bit)" : "The 32 colours (of 4096)",
                 start);
    n += (int)base64(strip + n, bmp, sizeof(bmp));
    snprintf(strip + n, sizeof(strip) - n, ">");
    emu_json_row(j, "Palette", strip);

    /* DMA (DMACON's channels, DMAEN their master switch), interrupts by
     * the HRM's names
     */
    char names[120];
    if (c.dmacon & 0x0200) {
        static const struct { uint16_t bit; const char *name; } dma[] = {
            { 0x0100, "bitplanes" }, { 0x0080, "copper" }, { 0x0040, "blitter" }, { 0x0400, " (nasty)" },
            { 0x0020, "sprites" }, { 0x0010, "disk" },
        };
        n = 0;
        for (size_t i = 0; i < sizeof(dma) / sizeof(dma[0]); i++) {
            if ((c.dmacon & dma[i].bit) && (dma[i].bit != 0x0400 || (c.dmacon & 0x0040))) {
                n += snprintf(names + n, sizeof(names) - n, "%s%s", n && dma[i].bit != 0x0400 ? ", " : "",
                              dma[i].name);
            }
        }
        if (c.dmacon & 0x000F) {
            n += snprintf(names + n, sizeof(names) - n, "%saudio", n ? ", " : "");
            for (int ch = 0; ch < 4; ch++) {
                if (c.dmacon & (1u << ch)) {
                    n += snprintf(names + n, sizeof(names) - n, " %d", ch);
                }
            }
        }
        snprintf(text, sizeof(text), "On: %s (DMACON $%04X)", n ? names : "no channel", c.dmacon);
    } else {
        snprintf(text, sizeof(text), "Off (DMACON $%04X)", c.dmacon);
    }
    emu_json_row(j, "DMA", text);
    if (c.intena & 0x4000) {
        int_names(names, sizeof(names), c.intena);
        n = snprintf(text, sizeof(text), "On: %s (INTENA $%04X)", names[0] ? names : "none", c.intena);
        /* (the requests at the level the 68000 is asked for) */
        static const uint16_t levels[7] = { 0, 0x0007, 0x0008, 0x0070, 0x0780, 0x1800, 0x2000 };
        uint16_t due = c.intena & c.intreq & levels[c.ipl >= 0 && c.ipl < 7 ? c.ipl : 0];
        if (due) {
            int_names(names, sizeof(names), due);
            snprintf(text + n, sizeof(text) - n, "; %s due (level %d)", names, c.ipl);
        }
    } else {
        snprintf(text, sizeof(text), "Off (INTENA $%04X)", c.intena);
    }
    emu_json_row(j, "Interrupts", text);

    /* Sound: Paula's channels now */
    amiga_sound_t snd;
    amiga_get_sound(&snd);
    n = 0;
    text[0] = '\0';
    for (int ch = 0; ch < 4 && n < (int)sizeof(text); ch++) {
        if (!snd.ch[ch].dma && !snd.ch[ch].playing) {
            continue;
        }
        const char *sep = n ? "; " : "";
        if (snd.ch[ch].attached && ch < 3) {
            n += snprintf(text + n, sizeof(text) - n, "%s%d: %s of %d", sep, ch,
                          snd.ch[ch].attached == 3 ? "the volume and period" :
                          snd.ch[ch].attached == 1 ? "the volume" : "the period", ch + 1);
        } else if (snd.ch[ch].attached) {
            n += snprintf(text + n, sizeof(text) - n, "%s%d: attached, silent", sep, ch);
        } else {
            n += snprintf(text + n, sizeof(text) - n, "%s%d: %lu Hz, volume %u", sep, ch,
                          (unsigned long)(snd.clock / snd.ch[ch].period), snd.ch[ch].volume);
        }
    }
    if (n < (int)sizeof(text)) {
        snprintf(text + n, sizeof(text) - n, "%sthe LED filter %s", n ? "; " : "Paula silent; ",
                 c.led ? "on" : "off");
    }
    emu_json_row(j, "Sound", text);

    snprintf(text, sizeof(text), "By position; F11 Help, Windows keys Amiga; Caps Lock %s; F12: joystick keys "
             "(cursor keys, keypad, Alt fire) %s; gamepads the joystick in port 2", s_caps ? "on" : "off",
             s_joy_keys ? "on" : "off");
    emu_json_row(j, "Keyboard", text);

    /* Expansions: our hard disk board (Zorro II, autoconfig's; the fast
     * RAM board's place is in Memory), Gayle, the clock
     */
    n = 0;
    if (c.hd_base) {
        n = snprintf(text, sizeof(text), "The esp32ami hard disk board at $%06lX", (unsigned long)c.hd_base);
    }
    if (c.a4000_ide) {
        n += snprintf(text + n, sizeof(text) - n, "%sA4000 IDE at $DD2020; Ramsey $%02X, Fat Gary",
                      n ? "; " : "", c.ramsey_rev);
    } else if (c.gayle) {
        n += snprintf(text + n, sizeof(text) - n, "%sGayle (ID $%02X): IDE at $DA0000", n ? "; " : "", c.gayle_id);
    }
    if (c.sdmac) {
        n += snprintf(text + n, sizeof(text) - n, "%sSuperDMAC + WD33C93A SCSI at $DD0000; Ramsey $%02X, Fat Gary",
                      n ? "; " : "", c.ramsey_rev);
    }
    if (c.rtg_vram_base || c.rtg_reg_base) {
        int rw = 0, rh = 0, rb = 0;
        if (amiga_rtg_mode(&rw, &rh, &rb)) {
            n += snprintf(text + n, sizeof(text) - n, "%sPiccolo SD64 RTG (%dx%dx%d, VRAM $%08lX)",
                          n ? "; " : "", rw, rh, rb, (unsigned long)c.rtg_vram_base);
        } else {
            n += snprintf(text + n, sizeof(text) - n, "%sPiccolo SD64 RTG (pass-through, VRAM $%08lX)",
                          n ? "; " : "", (unsigned long)c.rtg_vram_base);
        }
    }
    snprintf(text + n, sizeof(text) - n, "%s clock (%s) at $DC0000%s", n ? "; the" : "The",
             s_cfg.model == AMIGA_A3000 || s_cfg.model == AMIGA_A4000 ? "RP5C01A" : "MSM6242B",
             s_cfg.rtc_before_2000 ? ", its years from 2000 shown before 2000 (28 years back)" : "");
    emu_json_row(j, "Expansions", text);
}

static void status(emu_json_t *j, int section)
{
    char text[160];
    if (section == EMU_STATUS_DRIVES) {
        amiga_floppy_status_t fs;
        amiga_floppy_status(&fs);
        for (int d = 0; d < AMIGA_FLOPPIES; d++) {
            const char *name = disks_name(d);
            if (fs.disks[d]) {
                snprintf(text, sizeof(text), "disk %u of %u, cylinder %u (the same package again: its next disk)",
                         (unsigned)fs.disk[d], (unsigned)fs.disks[d], (unsigned)fs.cylinder[d]);
            } else {
                snprintf(text, sizeof(text), "cylinder %u", (unsigned)fs.cylinder[d]);
            }
            uint64_t free_bytes = 0, size = 0;
            amiga_disk_space(d, &free_bytes, &size);
            emu_json_drive_space(j, drive_names[d], name, amiga_floppy_write_protected(d), fs.light == d, fs.reads[d],
                                 fs.writes[d], name ? text : NULL, free_bytes, size);
        }
        amiga_hd_status_t hs;
        amiga_hd_get_status(&hs);
        bool ide = settings.kick == KICK_205 || settings.kick == KICK_31 || settings.kick == KICK_AROS ||
                   settings.kick == KICK_30 || settings.kick == KICK_31_A1200;
        for (int h = 0; h < AMIGA_HARD_DISKS; h++) {
            const char *name = disks_name(AMIGA_FLOPPIES + h), *how = amiga_hd_detail(h);
            const char *by = s_cfg.model == AMIGA_A3000   ? "SCSI on SuperDMAC"
                             : s_cfg.model == AMIGA_A4000 ? "A4000 IDE"
                             : settings.kick == KICK_12   ? "Kickstart 1.2 can't boot from a hard disk (1.3 can)"
                             : ide && h == 0              ? "IDE on Gayle"
                                                          : "the esp32ami hard disk board";
            snprintf(text, sizeof(text), "%s%s%s", by, how ? ": " : "", how ? how : "");
            uint64_t free_bytes = 0, size = 0;
            amiga_disk_space(AMIGA_FLOPPIES + h, &free_bytes, &size);
            emu_json_drive_space(j, drive_names[AMIGA_FLOPPIES + h], name, amiga_hd_write_protected(h), hs.light == h,
                                 hs.reads[h], hs.writes[h], name ? text : NULL, free_bytes, size);
        }
        if (amiga_tape_path()) {
            snprintf(text, sizeof(text), "a tape in the SCSI tape drive (ID 4)");
            emu_json_drive(j, drive_names[CD_DRIVE], disks_name(CD_DRIVE), true, false, amiga_tape_reads(), 0, text);
            return;
        }
        snprintf(text, sizeof(text), "%u tracks, audio %s, sector %u", amiga_cd_tracks(),
                 amiga_cd_state(), amiga_cd_position());
        emu_json_drive(j, drive_names[CD_DRIVE], disks_name(CD_DRIVE), true,
                       !strcmp(amiga_cd_state(), "playing"), amiga_cd_reads(), 0, amiga_cd_path() ? text : NULL);
        return;
    }
    if (section == EMU_STATUS_ROWS) {
        status_rows(j);
    }
}

/* ---- Console ---- */

static void console_info(char *buf, size_t len)
{
    amiga_status_t st;
    amiga_get_status(&st);
    snprintf(buf, len, "frames %lu PC $%06lX SR %04X INTENA %04X INTREQ %04X DMACON %04X%s",
             (unsigned long)st.frames, (unsigned long)st.pc, st.sr, st.intena, st.intreq, st.dmacon,
             st.halted ? " halted" : "");
    if (s_cfg.model == AMIGA_CD32 && len) {
        size_t used = strlen(buf);
        snprintf(buf + used, len - used, " pad %03X", __atomic_load_n(&s_pad_state, __ATOMIC_RELAXED));
    }
    if (amiga_cd_path() && len) {
        size_t used = strlen(buf);
        snprintf(buf + used, len - used, " CD sectors %lu tracks %u audio %s LBA %u",
                 (unsigned long)amiga_cd_reads(), amiga_cd_tracks(), amiga_cd_state(), amiga_cd_position());
    }
}

static void cd_command(void *arg)
{
    const char *cmd = arg;
    unsigned n;
    char extra;
    bool ok = true;
    if (s_cfg.model < AMIGA_CD32 || !amiga_cd_path()) {
        emu_console_printf("Insert a CD in a CD32 or CDTV first.\n");
        return;
    }
    if (sscanf(cmd, "play %u %c", &n, &extra) == 1) ok = amiga_cd_play(n);
    else if (sscanf(cmd, "seek %u %c", &n, &extra) == 1) ok = amiga_cd_seek(n);
    else if (!strcmp(cmd, "pause")) amiga_cd_pause(true);
    else if (!strcmp(cmd, "resume")) amiga_cd_pause(false);
    else if (!strcmp(cmd, "stop")) amiga_cd_stop();
    else {
        emu_console_printf("cd play <track> | seek <LBA> | pause | resume | stop\n");
        return;
    }
    if (!ok) emu_console_printf("Invalid audio track or sector.\n");
}

/*   k <hex>            tap Amiga key <hex> (e.g. 44 Return, 40 Space)
 *   K <hex> <0|1>      key down (1) or up (0)
 *   T <text>           type text (US keymap; "\n" for Return)
 *   m <dx> <dy> <btn>  move the mouse; buttons 1 left, 2 right, 4 middle
 *   j <hex>            the joystick: 1 up, 2 down, 4 left, 8 right, 10 fire
 *   R <model> <kick> [chip KB] [slow KB] [fast KB]   restart as model 0 A500,
 *                      1 A2000, 2 A600, 3 A1200 with Kickstart 0 1.3, 1 2.04,
 *                      2 2.05, 3 3.1, 4 1.2, 5 AROS, 6 3.0 (A1200), 7 3.1
 *                      (A1200)
 */
static bool console_command(const char *line)
{
    if (!strncmp(line, "cd ", 3)) {
        if (!emu_paused(cd_command, (void *)(line + 3))) emu_console_printf("Machine busy.\n");
        return true;
    }
    switch (line[0]) {
    case 'k': {
        unsigned code = strtoul(line + 1, NULL, 16);
        amiga_key((uint8_t)code, true);
        usleep((80) * 1000);
        amiga_key((uint8_t)code, false);
        return true;
    }
    case 'T': {
        char text[256];
        size_t n = 0;
        for (const char *p = line[1] == ' ' ? line + 2 : line + 1; *p && n < sizeof(text) - 1; p++) {
            if (p[0] == '\\' && p[1] == 'n') {
                text[n++] = '\n';
                p++;
            } else {
                text[n++] = *p;
            }
        }
        text[n] = '\0';
        amiga_type(text);
        return true;
    }
    case 'K': {
        unsigned code = 0, down = 0;
        if (sscanf(line + 1, "%x %u", &code, &down) == 2) {
            amiga_key((uint8_t)code, down != 0);
        }
        return true;
    }
    case 'm': {
        int dx = 0, dy = 0, buttons = 0;
        sscanf(line + 1, "%d %d %d", &dx, &dy, &buttons);
        while (dx || dy) {
            int sx = dx > 100 ? 100 : dx < -100 ? -100 : dx;
            int sy = dy > 100 ? 100 : dy < -100 ? -100 : dy;
            amiga_mouse(sx, sy, (uint8_t)buttons);
            dx -= sx;
            dy -= sy;
            usleep((25) * 1000);
        }
        amiga_mouse(0, 0, (uint8_t)buttons);
        return true;
    }
    case 'j':
        amiga_joystick((uint16_t)strtoul(line + 1, NULL, 16));
        return true;
    case 'R': {
        int model = 0, kick = 0, chip = 0, slow = -1, fast = -1;
        int n = sscanf(line + 1, "%d %d %d %d %d", &model, &kick, &chip, &slow, &fast);
        if (n >= 2 && model >= AMIGA_A500 && model <= AMIGA_CDTV && settings_kick_ok(model, kick)) {
            settings_model_defaults(model);
            settings.kick = (uint8_t)kick;
            if (n >= 3 && settings_chip_ok(model, chip)) {
                settings.chip_kb = (uint16_t)chip;
            }
            if (n >= 4 && settings_slow_ok(model, slow)) {
                settings.slow_kb = (uint16_t)slow;
            }
            if (n >= 5 && settings_fast_ok(model, fast)) {
                settings.fast_kb = (uint16_t)fast;
            }
            settings_save();
            emu_restart();
        }
        return true;
    }
    default:
        return false;
    }
}

/* ---- The machine ---- */

/* esp32ami's main/web/amifiles.js, built in (amifiles_js.h): DMS archives
 * and gzipped images unpacked in the browser
 */

static const emu_machine_t machine = {
    .name = "Amiga",
    .short_name = "Amiga",
    .view_width = 800,          /* 4:3: 960 x 720 on the Tab5 */
    .scale = EMU_SCALE_SMOOTH,
    .reserve_memory = reserve_memory,
    .start = start,
    .reset = amiga_reset,
    .run_frame = run_frame,
    .halted = halted,
    .screen_mode = screen_mode,
    .screen_signature = amiga_screen_signature,
    .render_line = amiga_render_line_rgb565,
    .audio_hz = AMIGA_AUDIO_HZ,
    .audio_enable = amiga_audio_enable,
    .audio_render = amiga_audio_render,
    .audio_pending = amiga_audio_pending,
    .hid_key = hid_key,
    .hid_mouse = hid_mouse,
    .touchpad = touchpad,
    .gamepad = gamepad,
    .gamepad_keys = pad_keys,
    .choices = choices,
    .choice_count = CHOICES,
    .choice_names = choice_names,
    .disks = &disks,
    .web_script = (const char *)amifiles_js,
    .web_script_end = (const char *)amifiles_js + AMIFILES_JS_SIZE,
    .status = status,
    .console_info = console_info,
    .console_command = console_command,
    .typing = amiga_typing,
    .every_second = every_second,
    .shutdown = shutdown,
};

int main(int argc, char **argv)
{
    return emu_main(&machine, argc, argv);
}
