/*
 * The SD card launcher (gpgpu_sd.h).
 *
 * The ELF files on the card are the same A9 executables that
 * `fpga programs:<p>:run` sends over the UART (<p>_a9.elf): linked at
 * GPGPU_PROGRAM_BASE, started through the loader's jump and returning to the
 * monitor through the boot record. Only their loadable segments are read.
 */
#include "gpgpu_sd.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ff.h"
#include "gpgpu_boot.h"
#include "gpgpu_loader.h"
#include "xil_cache.h"
#include "xil_printf.h"
#include "xiltimer.h"
#include "xcortexa9_config.h"
#include "xuartps_hw.h"
#include "sleep.h"

#define SD_MANIFEST  "0:/apps.txt"
#define SD_MENU      "0:/menu.elf"
#define SD_MAX_APPS  16U
#define SD_NAME      40U   /* file names on the card */
#define SD_TEXT      96U   /* title, info, args */
#define SD_CHUNK     (4U * 1024U * 1024U)  /* a data file is read in pieces of this, for the progress */

typedef struct {
    char title[SD_TEXT];
    char info[SD_TEXT];
    char elf[SD_NAME];
    char args[SD_TEXT];
    char data[SD_NAME];  /* "" for none */
    u32 data_address;
} sd_app_t;

static FATFS fs;
static int mounted;
static sd_app_t apps[SD_MAX_APPS];
static u32 app_count;
static u32 last_choice;
static int last_status;

/* The data file in DDR: its name, where, how long, and a sample of its words,
 * to notice that something else has written over it since. */
static struct {
    char name[SD_NAME];
    u32 address, bytes, sample;
} resident;

/* ---- Small helpers ---------------------------------------------------------- */

static char *strip(char *s)
{
    while (isspace((unsigned char)*s))
        s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1]))
        *--end = '\0';
    return s;
}

static void copy(char *dst, const char *src, u32 size)
{
    strncpy(dst, src, size - 1U);
    dst[size - 1U] = '\0';
}

static void path_of(char *path, u32 size, const char *name)
{
    snprintf(path, size, "0:/%s", name);
}

static u32 time_ms(void)
{
    XTime now;
    XTime_GetTime(&now);
    return (u32)(now / ((u64)XGet_CpuFreq() / 2000U));
}

/* FNV-1a over one word in 4096 of [address, address + bytes). */
static u32 sample(u32 address, u32 bytes)
{
    const volatile u32 *w = (const volatile u32 *)(UINTPTR)address;
    u32 h = 2166136261U;
    for (u32 i = 0; i < bytes / 4U; i += 4096U)
        h = (h ^ w[i]) * 16777619U;
    return h;
}

/* ---- The manifest ----------------------------------------------------------- */

/*
 *   # comment
 *   [app]
 *   title = Chat with SmolLM2-135M
 *   info  = 135M parameters, int8, every layer on the GPU
 *   elf   = llm.elf
 *   args  = 256 - 0 - 0 1
 *   data  = smollm2.bin @ 0x08000000
 */
static int read_manifest(void)
{
    static char manifest[8192];
    static FIL file;
    UINT got = 0;
    sd_app_t *app = NULL;
    u32 number = 0;

    app_count = 0;
    if (f_open(&file, SD_MANIFEST, FA_READ) != FR_OK) {
        xil_printf("SD: no %s\r\n", SD_MANIFEST);
        return -1;
    }
    /* f_gets needs FF_USE_STRFUNC, which the BSP may leave out: read it whole. */
    if (f_read(&file, manifest, sizeof manifest - 1U, &got) != FR_OK) {
        xil_printf("SD: cannot read %s\r\n", SD_MANIFEST);
        f_close(&file);
        return -1;
    }
    f_close(&file);
    manifest[got] = '\0';
    for (char *line = manifest, *next; line != NULL; line = next) {
        next = strchr(line, '\n');
        if (next != NULL)
            *next++ = '\0';
        number++;
        char *text = strip(line);
        if (*text == '\0' || *text == '#')
            continue;
        if (strcmp(text, "[app]") == 0) {
            if (app_count == SD_MAX_APPS) {
                xil_printf("SD: apps.txt: more than %u programs; the rest are left out\r\n", SD_MAX_APPS);
                app = NULL;
                break;
            }
            app = &apps[app_count++];
            memset(app, 0, sizeof *app);
            continue;
        }
        char *equals = strchr(text, '=');
        if (app == NULL || equals == NULL) {
            xil_printf("SD: apps.txt line %u ignored: %s\r\n", number, text);
            continue;
        }
        *equals = '\0';
        char *key = strip(text), *value = strip(equals + 1);
        if (strcmp(key, "title") == 0) {
            copy(app->title, value, sizeof app->title);
        } else if (strcmp(key, "info") == 0) {
            copy(app->info, value, sizeof app->info);
        } else if (strcmp(key, "elf") == 0) {
            copy(app->elf, value, sizeof app->elf);
        } else if (strcmp(key, "args") == 0) {
            copy(app->args, value, sizeof app->args);
        } else if (strcmp(key, "data") == 0) {
            char *at = strchr(value, '@');
            if (at == NULL) {
                xil_printf("SD: apps.txt line %u: data = <file> @ <address>\r\n", number);
                continue;
            }
            *at = '\0';
            copy(app->data, strip(value), sizeof app->data);
            app->data_address = (u32)strtoul(strip(at + 1), NULL, 0);
        } else {
            xil_printf("SD: apps.txt line %u: unknown key %s\r\n", number, key);
        }
    }

    /* Drop the blocks without a program. */
    u32 kept = 0;
    for (u32 i = 0; i < app_count; i++) {
        if (apps[i].elf[0] == '\0') {
            xil_printf("SD: apps.txt: a program without elf = is left out\r\n");
            continue;
        }
        if (apps[i].title[0] == '\0')
            copy(apps[i].title, apps[i].elf, sizeof apps[i].title);
        apps[kept++] = apps[i];
    }
    app_count = kept;
    return (int)app_count;
}

int gpgpu_sd_init(void)
{
    if (!mounted) {
        FRESULT result = f_mount(&fs, "0:/", 1);
        if (result != FR_OK) {
            xil_printf("SD: no card (f_mount %d)\r\n", (int)result);
            return -1;
        }
        mounted = 1;
    }
    int count = read_manifest();
    if (count >= 0)
        xil_printf("SD: %d programs in %s\r\n", count, SD_MANIFEST);
    return count;
}

void gpgpu_sd_list(void)
{
    for (u32 i = 0; i < app_count; i++) {
        xil_printf("  %u  %s  (%s %s", i, apps[i].title, apps[i].elf, apps[i].args);
        if (apps[i].data[0] != '\0')
            xil_printf("; %s at 0x%08x", apps[i].data, apps[i].data_address);
        xil_printf(")\r\n");
    }
}

/* ---- Loading ---------------------------------------------------------------- */

#define EI_NIDENT 16
typedef struct {
    u8 ident[EI_NIDENT];
    u16 type, machine;
    u32 version, entry, phoff, shoff, flags;
    u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} elf32_header_t;

typedef struct {
    u32 type, offset, vaddr, paddr, filesz, memsz, flags, align;
} elf32_program_header_t;

#define PT_LOAD 1U
#define EM_ARM  40U

static int read_at(FIL *file, u32 offset, void *buffer, u32 bytes)
{
    UINT got = 0;
    if (f_lseek(file, offset) != FR_OK || f_read(file, buffer, bytes, &got) != FR_OK || got != bytes)
        return -1;
    return 0;
}

/* Write the loadable segments of an A9 executable into the program region
 * and tell the loader its entry. */
static int load_elf(const char *name)
{
    char path[SD_NAME + 4];
    static FIL file;
    elf32_header_t header;
    u32 start = time_ms(), total = 0;

    gpgpu_loader_set_entry(0U);
    path_of(path, sizeof path, name);
    if (f_open(&file, path, FA_READ) != FR_OK) {
        xil_printf("SD: cannot open %s\r\n", path);
        return -1;
    }
    if (read_at(&file, 0, &header, sizeof header) != 0 || memcmp(header.ident, "\177ELF", 4) != 0 ||
        header.ident[4] != 1U || header.machine != EM_ARM || header.phentsize != sizeof(elf32_program_header_t)) {
        xil_printf("SD: %s is not a 32-bit ARM ELF\r\n", path);
        f_close(&file);
        return -1;
    }
    for (u32 i = 0; i < header.phnum; i++) {
        elf32_program_header_t segment;
        if (read_at(&file, header.phoff + i * sizeof segment, &segment, sizeof segment) != 0) {
            xil_printf("SD: %s: cannot read program header %u\r\n", path, i);
            f_close(&file);
            return -1;
        }
        if (segment.type != PT_LOAD || segment.memsz == 0U)
            continue;
        if (!gpgpu_loader_in_program(segment.paddr, segment.memsz) || segment.filesz > segment.memsz) {
            xil_printf("SD: %s: segment at 0x%08x, %u bytes, is outside the program region 0x%08x-0x%08x\r\n",
                       path, segment.paddr, segment.memsz, GPGPU_PROGRAM_BASE, GPGPU_PROGRAM_END);
            f_close(&file);
            return -1;
        }
        u8 *destination = (u8 *)(UINTPTR)segment.paddr;
        if (segment.filesz != 0U && read_at(&file, segment.offset, destination, segment.filesz) != 0) {
            xil_printf("SD: %s: cannot read segment %u\r\n", path, i);
            f_close(&file);
            return -1;
        }
        memset(destination + segment.filesz, 0, segment.memsz - segment.filesz);
        total += segment.memsz;
    }
    f_close(&file);

    /* The program's code and data may overlap a resident data file. */
    if (resident.name[0] != '\0' && sample(resident.address, resident.bytes) != resident.sample)
        resident.name[0] = '\0';

    gpgpu_loader_set_entry(header.entry);
    xil_printf("SD: %s, %u bytes in %u ms, entry 0x%08x\r\n", name, total, time_ms() - start, header.entry);
    return 0;
}

/* Read a data file into DDR at `address`, unless it is still there. The A9's
 * caches are written back before the program starts (the loader's jump), so
 * the GPU sees what was read through them. */
static int load_data(const char *name, u32 address)
{
    char path[SD_NAME + 4];
    static FIL file;
    UINT got;
    u32 start = time_ms();

    if (strcmp(resident.name, name) == 0 && resident.address == address &&
        sample(resident.address, resident.bytes) == resident.sample) {
        xil_printf("SD: %s is already at 0x%08x\r\n", name, address);
        return 0;
    }
    resident.name[0] = '\0';

    path_of(path, sizeof path, name);
    if (f_open(&file, path, FA_READ) != FR_OK) {
        xil_printf("SD: cannot open %s\r\n", path);
        return -1;
    }
    const u32 bytes = (u32)f_size(&file);
    /* Data goes to DDR above the program region: GMEM, past the framebuffers. */
    if (address < GPGPU_GMEM_BASE || bytes > GPGPU_GMEM_BASE + GPGPU_GMEM_SIZE - address) {
        xil_printf("SD: %s (%u bytes) at 0x%08x does not fit GMEM 0x%08x-0x%08x\r\n", name, bytes, address,
                   GPGPU_GMEM_BASE, GPGPU_GMEM_BASE + GPGPU_GMEM_SIZE);
        f_close(&file);
        return -1;
    }
    xil_printf("SD: loading %s, %u MiB, to 0x%08x ", name, bytes >> 20, address);
    for (u32 done = 0; done < bytes; done += got) {
        u32 piece = bytes - done < SD_CHUNK ? bytes - done : SD_CHUNK;
        if (f_read(&file, (u8 *)(UINTPTR)(address + done), piece, &got) != FR_OK || got != piece) {
            xil_printf("\r\nSD: %s: read failed at byte %u\r\n", name, done);
            f_close(&file);
            return -1;
        }
        xil_printf(".");
    }
    f_close(&file);
    Xil_DCacheFlush();

    u32 elapsed = time_ms() - start;
    xil_printf("\r\nSD: %s in %u ms (%u KiB/s)\r\n", name, elapsed,
               elapsed ? (u32)(((u64)bytes * 1000U / 1024U) / elapsed) : 0U);
    copy(resident.name, name, sizeof resident.name);
    resident.address = address;
    resident.bytes = bytes;
    resident.sample = sample(address, bytes);
    return 0;
}

/* Split `text` at spaces into argv after argv[0]. */
static u32 split(char *text, char **argv, u32 argc, u32 max)
{
    for (char *token = strtok(text, " \t"); token != NULL && argc < max; token = strtok(NULL, " \t"))
        argv[argc++] = token;
    return argc;
}

int gpgpu_sd_run(u32 n)
{
    static char name[SD_NAME], args[SD_TEXT];
    char *argv[GPGPU_BOOT_MAX_ARGS];

    if (n >= app_count) {
        xil_printf("SD: no program %u (0..%u)\r\n", n, app_count ? app_count - 1U : 0U);
        return -1;
    }
    const sd_app_t *app = &apps[n];
    xil_printf("\r\nSD: === %s ===\r\n", app->title);
    if (app->data[0] != '\0' && load_data(app->data, app->data_address) != 0)
        return -1;
    if (load_elf(app->elf) != 0)
        return -1;

    /* argv[0] is the program's name: its file name without .elf. */
    copy(name, app->elf, sizeof name);
    char *dot = strrchr(name, '.');
    if (dot != NULL)
        *dot = '\0';
    copy(args, app->args, sizeof args);
    argv[0] = name;
    u32 argc = split(args, argv, 1U, GPGPU_BOOT_MAX_ARGS);
    return gpgpu_loader_run_argv(argc, argv);
}

/* ---- The menu --------------------------------------------------------------- */

/* menu.elf's arguments: sel=<n>, status=<last program's status>, clock_note,
 * then one "title|info" per program. */
static int run_menu(void)
{
    static char strings[SD_MAX_APPS][2U * SD_TEXT + 2U];
    static char selection[16], status[24];
    char *argv[GPGPU_BOOT_MAX_ARGS];
    u32 argc = 0;

    if (load_elf("menu.elf") != 0)
        return -1;
    snprintf(selection, sizeof selection, "sel=%u", (unsigned)last_choice);
    snprintf(status, sizeof status, "status=%d", last_status);
    argv[argc++] = "menu";
    argv[argc++] = selection;
    argv[argc++] = status;
    for (u32 i = 0; i < app_count && argc < GPGPU_BOOT_MAX_ARGS; i++) {
        snprintf(strings[i], sizeof strings[i], "%s|%s", apps[i].title, apps[i].info);
        argv[argc++] = strings[i];
    }
    return gpgpu_loader_run_argv(argc, argv);
}

void gpgpu_sd_menu(void)
{
    if (app_count == 0U && gpgpu_sd_init() <= 0) {
        xil_printf("SD: nothing to run\r\n");
        return;
    }
    for (;;) {
        int choice = run_menu();
        if (choice == GPGPU_SD_MENU_MONITOR) {
            xil_printf("SD: menu left for the monitor; `menu` returns to it\r\n");
            return;
        }
        if (choice < (int)GPGPU_SD_MENU_RUN || choice >= (int)(GPGPU_SD_MENU_RUN + app_count)) {
            xil_printf("SD: the menu failed (status %d); `menu` starts it again\r\n", choice);
            return;
        }
        last_choice = (u32)choice - GPGPU_SD_MENU_RUN;
        last_status = gpgpu_sd_run(last_choice);
        xil_printf("SD: %s returned %d\r\n", apps[last_choice].title, last_status);
    }
}
