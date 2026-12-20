#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "emu/emu.h"
#include "emu/log.h"
#include "rom_store.h"

#define EXT_SIZE            (512 * 1024)

static const char *TAG = "rom";

static const struct {
    const char *partition;
    uint32_t size;
    int major, minor;               /* (AROS: any version) */
    const char *name;
    const char *ext_partition;      /* its extension ROM's (NULL: none) */
} s_kick[KICK_COUNT] = {
    [KICK_CD32] = { "kick_cd32", 512 * 1024, 40, 60, "CD32 3.1 (40.60)", "cd32_ext" },
    [KICK_CDTV] = { "kick_130", 256 * 1024, 34, 5, "CDTV 1.3 (34.5)", "cdtv_ext" },
    [KICK_12] = { "kick_120", 256 * 1024, 33, 180, "Kickstart 1.2 (33.180)", NULL },
    [KICK_13] = { "kick_130", 256 * 1024, 34, 5, "Kickstart 1.3 (34.5)", NULL },
    [KICK_204] = { "kick_204", 512 * 1024, 37, 175, "Kickstart 2.04 (37.175)", NULL },
    [KICK_205] = { "kick_205_a600", 512 * 1024, 37, 350, "Kickstart 2.05 (37.350)", NULL },
    [KICK_31] = { "kick_310_a600", 512 * 1024, 40, 63, "Kickstart 3.1 (40.63)", NULL },
    [KICK_AROS] = { "kick_aros", 512 * 1024, 0, 0, NULL, "kick_aros_ext" },
    [KICK_30] = { "kick_300_a1200", 512 * 1024, 39, 106, "Kickstart 3.0 (39.106)", NULL },
    [KICK_31_A1200] = { "kick_310_a1200", 512 * 1024, 40, 68, "Kickstart 3.1 (40.68)", NULL },
    [KICK_204_A3000] = { "kick_204_a3000", 512 * 1024, 37, 175, "Kickstart 2.04 (37.175) A3000", NULL },
    [KICK_31_A3000] = { "kick_310_a3000", 512 * 1024, 40, 68, "Kickstart 3.1 (40.68) A3000", NULL },
    [KICK_30_A4000] = { "kick_300_a4000", 512 * 1024, 39, 106, "Kickstart 3.0 (39.106) A4000", NULL },
    [KICK_31_A4000] = { "kick_310_a4000", 512 * 1024, 40, 68, "Kickstart 3.1 (40.68) A4000", NULL },
};

static bool rom_has_bytes(const uint8_t *buf, uint32_t size, const void *pat, size_t len)
{
    const uint8_t *p = pat;
    if (len > size) {
        return false;
    }
    for (uint32_t i = 0; i <= size - len; i++) {
        if (buf[i] == p[0] && memcmp(buf + i, p, len) == 0) {
            return true;
        }
    }
    return false;
}

static bool rom_has_str(const uint8_t *buf, uint32_t size, const char *s)
{
    return rom_has_bytes(buf, size, s, strlen(s));
}

/* That Kickstart, or its extension ROM (AROS's say what they are at $18:
 * "AROS ROM", "AROS EXT"). A3000 2.04 (37.175) and 3.1 (40.68) share version
 * numbers with A500+ and A1200 ROMs: A3000 has scsi.device and no card.resource.
 */
static bool is_rom(kick_t kick, bool ext, const uint8_t *buf, uint32_t size)
{
    if (ext && kick == KICK_CDTV) {
        return !memcmp(buf + 2, "\x4e\xf9\x00\xf0\x00", 5) && (buf[7] == 0xd6 || buf[7] == 0xd2);
    }
    if (kick == KICK_CD32) {
        if (memcmp(buf, "\x11\x14\x4e\xf9\x00\xf8\x00", 7) || buf[7] != (ext ? 2 : 0xd2)) return false;
        return !memcmp(buf + 12, "\x00\x28\x00\x3c", 4);
    }
    int major, minor;
    if (!amiga_kickstart_version(buf, size, &major, &minor)) {
        return false;
    }
    if (kick == KICK_AROS) {
        return memcmp(buf + 0x18, ext ? "AROS EXT" : "AROS ROM", 8) == 0;
    }
    if (ext || major != s_kick[kick].major || minor != s_kick[kick].minor) {
        return false;
    }
    bool a3000_rom = rom_has_str(buf, size, "A3000 bonus");
    bool a4000_rom = rom_has_bytes(buf, size, "\x00\xdd\x20\x20", 4);
    if (kick == KICK_204_A3000 || kick == KICK_31_A3000) {
        return a3000_rom;
    }
    if (kick == KICK_30_A4000 || kick == KICK_31_A4000) {
        return a4000_rom;
    }
    if (kick == KICK_204 || kick == KICK_30 || kick == KICK_31_A1200) {
        return !a3000_rom && !a4000_rom;
    }
    return true;
}

/* Any file in the machine's roms/ folder with that version (the boards also
 * read flash partitions: s_kick's names)
 */
static bool from_folder(kick_t kick, bool ext, uint8_t *buf)
{
    char folder[1200];
    snprintf(folder, sizeof(folder), "%s", emu_rom_dir());
    DIR *dir = opendir(folder);
    if (dir == NULL) {
        return false;
    }
    uint32_t size = ext ? (kick == KICK_CDTV ? EXT_SIZE / 2 : EXT_SIZE) : s_kick[kick].size;
    bool ok = false;
    struct dirent *e;
    while (!ok && (e = readdir(dir)) != NULL) {
        char path[1500];
        struct stat st;
        snprintf(path, sizeof(path), "%s/%s", folder, e->d_name);
        if (e->d_name[0] == '.' || stat(path, &st) != 0 || st.st_size != size) {
            continue;
        }
        FILE *f = fopen(path, "rb");
        if (f == NULL) {
            continue;
        }
        ok = fread(buf, 1, size, f) == size && is_rom(kick, ext, buf, size);
        fclose(f);
        if (ok) {
            if (ext && size < EXT_SIZE) memset(buf + size, 0xff, EXT_SIZE - size);
            EMU_LOGI(TAG, "%s from %s", ext ? "Extension ROM" : "Kickstart", path);
        }
    }
    closedir(dir);
    return ok;
}

bool rom_store_load(kick_t kick, uint8_t *buf, uint32_t *size, const char **name)
{
    if ((unsigned)kick >= KICK_COUNT) {
        return false;
    }
    if (!from_folder(kick, false, buf)) {
        return false;
    }
    *size = s_kick[kick].size;
    *name = s_kick[kick].name;
    if (*name == NULL) {
        static char aros[32];
        int major, minor;
        amiga_kickstart_version(buf, *size, &major, &minor);
        snprintf(aros, sizeof(aros), "AROS (%d.%d)", major, minor);
        *name = aros;
    }
    return true;
}

bool rom_store_has_extension(kick_t kick)
{
    return (unsigned)kick < KICK_COUNT && s_kick[kick].ext_partition != NULL;
}

bool rom_store_load_extension(kick_t kick, uint8_t *buf)
{
    return rom_store_has_extension(kick) && from_folder(kick, true, buf);
}

const char *rom_store_source(void)
{
    return "the data folder";
}
