/*
 * The IIgs core with no session, window or FujiNet around it. The argument
 * picks one aspect (boot memory speed restart input bram).
 * Exits 77 (SKIP) in a build with no IIgs ROM.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "iigs_host.h"
#include "iigs_roms.h"

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail = 1; printf("FAIL %d: ", __LINE__); \
                           printf(__VA_ARGS__); putchar('\n'); } } while (0)

static iigshost_config g_cfg;
static int g_w, g_h;
static uint32_t g_px[IIGSHOST_BORDER_WIDTH * IIGSHOST_BORDER_HEIGHT];

static void on_frame(const uint32_t *px, int w, int h, void *user)
{
    (void)user;
    g_w = w;
    g_h = h;
    memcpy(g_px, px, (size_t)w * h * 4);
}

static void frames(int n) { while (n--) iigshost_core_run_frame(); }

static void start(void)
{
    if (!iigshost_core_start(&g_cfg)) {
        printf("FAIL: start: %s\n", iigshost_last_error());
        exit(1);
    }
}

/* Row of the 40-column text screen, or both columns' worth in 80. */
static int screen_has(const char *want)
{
    int r, c;
    for (r = 0; r < 24; r++) {
        char line[81], row40[41];
        const uint32_t base = 0x400 + (r & 7) * 0x80 + (r >> 3) * 0x28;
        for (c = 0; c < 40; c++) {
            uint8_t m, a;
            iigshost_read_mem(0xe00000 + base + c, &m, 1);
            iigshost_read_mem(0xe10000 + base + c, &a, 1);
            m &= 0x7f; a &= 0x7f;
            row40[c] = line[2 * c + 1] = m < 32 ? m + 64 : m;
            line[2 * c] = a < 32 ? a + 64 : a;
        }
        line[80] = row40[40] = 0;
        if (strstr(line, want) || strstr(row40, want)) return 1;
    }
    return 0;
}

static uint32_t peek(uint32_t addr, int n)
{
    uint8_t b[4] = { 0 };
    iigshost_read_mem(addr, b, n);
    return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
}

/* To the BASIC prompt: with no disk to boot the ROM waits for a Control-Reset. */
static void to_basic(void)
{
    int i;
    for (i = 0; i < 900 && !screen_has("Check startup device!"); i += 10) frames(10);
    CHECK(i < 900, "no \"Check startup device!\"");
    iigshost_ctrl_reset();
    frames(60);
}

/* Machine code into $300 and run, as a user would: through BASIC. */
static void call300(const uint8_t *code, int n, int wait)
{
    iigshost_write_mem(0x300, code, n);
    iigshost_paste("CALL 768\r");
    frames(wait);
}

static void test_boot(void)
{
    int i, lit = 0;
    start();
    to_basic();
    CHECK(g_w == 560 && g_h == 400, "frame %dx%d", g_w, g_h);
    for (i = 0; i < g_w * g_h; i++) lit += (g_px[i] & 0xffffff) == 0xffffff;
    CHECK(lit > 200 && lit < 20000, "%d white pixels", lit);
    CHECK(iigshost_rom_version() == 1, "ROM %d", iigshost_rom_version());
    iigshost_set_border(1);
    frames(2);
    CHECK(g_w == IIGSHOST_OLD_BORDER_WIDTH && g_h == IIGSHOST_BORDER_HEIGHT, "border %dx%d", g_w, g_h);
    /* Super hi-res on: the picture widens */
    iigshost_write_mem(0x300, (const uint8_t[]){ 0xa9, 0xc1, 0x8d, 0x29, 0xc0, 0x60 }, 6);
    iigshost_paste("CALL 768\r");
    frames(30);
    CHECK(g_w == IIGSHOST_BORDER_WIDTH && g_h == IIGSHOST_BORDER_HEIGHT, "SHR %dx%d", g_w, g_h);
    iigshost_write_mem(0x301, (const uint8_t[]){ 0x01 }, 1);
    iigshost_paste("CALL 768\r");
    frames(30);
    CHECK(g_w == IIGSHOST_OLD_BORDER_WIDTH, "after SHR %dx%d", g_w, g_h);
    iigshost_paste("PRINT 6*7\r");
    frames(60);
    CHECK(screen_has("42"), "BASIC did not answer");
    iigshost_ctrl_reset();
    frames(60);
    iigshost_paste("PRINT 6*8\r");
    frames(60);
    CHECK(screen_has("48"), "no BASIC after Ctrl-Reset");
    iigshost_power_cycle();
    to_basic();
    CHECK(!screen_has("48"), "a power cycle kept the screen");
    iigshost_core_stop();
}

/* TotalMem, as the Memory Manager counted it: the fast RAM and the 128K of slow.
 * With an 8 MB card ROM 01 stops at bank $7F, as on the real one. */
static void test_memory(void)
{
    static const uint8_t code[] = {
        0x18, 0xfb, 0xc2, 0x30,             /* CLC XCE REP #$30 */
        0xf4, 0, 0, 0xf4, 0, 0,             /* PEA 0 PEA 0 */
        0xa2, 0x02, 0x1d,                   /* LDX #$1D02 TotalMem */
        0x22, 0x00, 0x00, 0xe1,             /* JSL $E10000 */
        0x68, 0x8d, 0x00, 0x60,             /* PLA STA $6000 */
        0x68, 0x8d, 0x02, 0x60,             /* PLA STA $6002 */
        0x38, 0xfb, 0x60                    /* SEC XCE RTS */
    };
    int i;
    for (i = 0; iigshost_memory_sizes[i] >= 0; i++) {
        uint32_t saw, want;
        g_cfg.memory_mb = iigshost_memory_sizes[i];
        start();
        to_basic();
        call300(code, sizeof code, 60);
        saw = peek(0x6000, 4);
        printf("%2d MB card: the IIgs counts %u KB (emulated %u KB)\n", g_cfg.memory_mb,
               saw >> 10, iigshost_memory_size() >> 10);
        want = (g_cfg.memory_mb == 8 ? 8192u << 10 : iigshost_memory_size()) + (128 << 10);
        CHECK(saw == want, "TotalMem %u, want %u", saw, want);
        iigshost_core_stop();
    }
}

/* A counting loop against the frame count. The loop is INC abs, BNE: 9 cycles. */
static void test_speed(void)
{
    static const uint8_t code[] = {
        0xee, 0x00, 0x60, 0xd0, 0xfb, 0xee, 0x01, 0x60, 0xd0, 0xf6,
        0xee, 0x02, 0x60, 0x4c, 0x00, 0x03
    };
    static const double want[] = { 1.02, 2.8, 8, 16, 32, 64, 128 };
    int i;
    g_cfg.speed = IIGSHOST_SPEED_NORMAL;
    start();
    to_basic();
    call300(code, sizeof code, 20);
    for (i = 0; i <= IIGSHOST_SPEED_UNLIMITED; i++) {
        uint32_t a, b;
        double mhz;
        iigshost_set_speed((iigshost_speed)i);
        /* Unlimited adapts to the host, so give it time to settle */
        frames(i == IIGSHOST_SPEED_UNLIMITED ? 90 : 3);
        a = peek(0x6000, 3);
        frames(20);
        b = peek(0x6000, 3);
        mhz = ((b - a) & 0xffffff) * 9.0 / 20 * iigshost_frame_rate() / 1e6;
        printf("speed %d: %.2f MHz\n", i, mhz);
        if (i < IIGSHOST_SPEED_UNLIMITED)
            CHECK(fabs(mhz / want[i] - 1) < 0.05, "speed %d: %.2f MHz, want %.2f", i, mhz, want[i]);
        else
            CHECK(iigshost_effective_mhz() > 10, "unlimited: %.1f MHz", iigshost_effective_mhz());
    }
    iigshost_core_stop();
}

static void test_restart(void)
{
    int i;
    for (i = 0; i < 12; i++) {
        g_cfg.memory_mb = i & 1 ? 14 : 0;
        g_cfg.speed = i % IIGSHOST_SPEED_COUNT;
        g_cfg.border = i & 1;
        start();
        to_basic();
        CHECK(!screen_has("MARK"), "start %d kept memory", i);
        iigshost_paste("MARK\r");
        frames(i * 7);
        iigshost_core_stop();
    }
    /* A bad ROM is an error, not a crash, and the next start still works */
    g_cfg.rom_size = 1000;
    CHECK(!iigshost_core_start(&g_cfg) && iigshost_last_error()[0], "a bad ROM started");
    g_cfg.rom_size = 128 * 1024;
    g_cfg.disk[IIGSHOST_DRIVE_35_1] = "/nonexistent.po";
    start();
    to_basic();
    iigshost_core_stop();
}

static void test_input(void)
{
    /* LDA $C025 STA $6000, LDA $C061 STA $6001, LDA $C062 STA $6002, RTS */
    static const uint8_t mods[] = {
        0xad, 0x25, 0xc0, 0x8d, 0x00, 0x60, 0xad, 0x61, 0xc0, 0x8d, 0x01, 0x60,
        0xad, 0x62, 0xc0, 0x8d, 0x02, 0x60, 0x4c, 0x00, 0x03
    };
    int16_t snd[2048];
    int i, loud = 0;
    long level = 0;
    start();
    to_basic();
    /* Shift-A, then 1: as the frontends send them */
    iigshost_key(1, 0x00, 'A', IIGSHOST_MOD_SHIFT);
    frames(3);
    iigshost_key(0, 0x00, 'A', IIGSHOST_MOD_SHIFT);
    iigshost_key(1, 0x12, '1', 0);
    frames(3);
    iigshost_key(0, 0x12, '1', 0);
    frames(10);
    CHECK(screen_has("]A1"), "typed A1 did not echo");
    iigshost_key(1, 0x24, 0, 0);
    frames(2);
    iigshost_key(0, 0x24, 0, 0);
    /* The beep of ?SYNTAX ERROR reaches the audio side */
    for (i = 0; i < 20; i++) {
        int k;
        frames(1);
        iigshost_fill_audio(snd, 1470);
        for (k = 0; k < 1470; k++) {
            loud += abs(snd[k]) > 500;
            level += snd[k];
        }
    }
    CHECK(loud > 1000, "no beep (%d loud samples)", loud);
    CHECK(labs(level / (20 * 1470)) < 300, "the beep sits on a level of %ld", level / (20 * 1470));

    call300(mods, sizeof mods, 20);
    iigshost_key(1, IIGSHOST_KEY_COMMAND, 0, 0);
    frames(3);
    CHECK((peek(0x6000, 1) & 0x80) && (peek(0x6001, 1) & 0x80), "Command: %06x", peek(0x6000, 3));
    iigshost_key(0, IIGSHOST_KEY_COMMAND, 0, 0);
    iigshost_key(1, IIGSHOST_KEY_OPTION, 0, 0);
    frames(3);
    CHECK((peek(0x6000, 1) & 0xc0) == 0x40 && (peek(0x6002, 1) & 0x80), "Option: %06x", peek(0x6000, 3));
    iigshost_key(0, IIGSHOST_KEY_OPTION, 0, 0);
    iigshost_set_paddle_button(0, 1);
    frames(3);
    CHECK((peek(0x6001, 1) & 0x80) && !(peek(0x6002, 1) & 0x80), "button 0: %06x", peek(0x6000, 3));
    iigshost_set_paddle_button(0, 0);
    iigshost_ctrl_reset();
    frames(60);

    /* The paddles, read the way BASIC does */
    iigshost_set_paddle(0, -32767);
    iigshost_set_paddle(1, 32767);
    iigshost_paste("PRINT \"P\";PDL(0);\"/\";PDL(1)\r");
    frames(90);
    CHECK(screen_has("P0/255"), "paddles");
    iigshost_core_stop();
}

static void test_bram(void)
{
    const char *path = "iigs-test-bram.bin";
    uint8_t before[512], after[512];
    FILE *f;
    remove(path);
    g_cfg.bram_path = path;
    start();
    to_basic();
    iigshost_core_stop();
    f = fopen(path, "rb");
    CHECK(f && fread(before, 1, 512, f) == 512, "battery RAM not saved");
    if (f) fclose(f);
    start();
    to_basic();
    iigshost_core_stop();
    f = fopen(path, "rb");
    CHECK(f && fread(after, 1, 512, f) == 512, "battery RAM gone");
    if (f) fclose(f);
    CHECK(memcmp(before, after, 512) == 0, "the ROM rejected its own battery RAM");
    remove(path);
}

static void make_image(const char *path, int blocks, const uint8_t *boot, int len)
{
    static uint8_t img[1600 * 512];
    FILE *f = fopen(path, "wb");
    int i;
    for (i = 0; i < blocks * 512; i++) img[i] = (uint8_t)(i / 512 + i);
    memset(img, 0, 512);
    memcpy(img, boot, len);
    CHECK(f && fwrite(img, 512, blocks, f) == (size_t)blocks, "cannot write %s", path);
    if (f) fclose(f);
}

/* Boots off the drive's image; the boot block leaves its mark at $2F0. */
static void boot_mark(const char *what, int mark)
{
    int i;
    iigshost_write_mem(0x2f0, (const uint8_t[]){ 0, 0 }, 2);
    for (i = 0; i < 1800 && (int)peek(0x2f0, 1) != mark; i += 5) frames(5);
    CHECK(i < 1800, "%s did not boot", what);
}

/* A 3.5" and a 5.25" image boot, a block written to the 3.5" one is in the
 * file after the eject, and swapping disks takes. */
static void test_disks(void)
{
    static const uint8_t boot35[] = {
        0x01, 0xa9, 0x35, 0x8d, 0xf0, 0x02,             /* the mark */
        0xad, 0xf1, 0x02, 0xf0, 0xfb,                   /* wait for $2F1 */
        0xa9, 0x00, 0x8d, 0xf1, 0x02, 0x20, 0x00, 0x03, /* JSR $300 */
        0x8d, 0xf2, 0x02, 0x4c, 0x06, 0x08
    };
    static const uint8_t boot525[] = { 0x01, 0xa9, 0x52, 0x8d, 0xf0, 0x02, 0x4c, 0x06, 0x08 };
    static const uint8_t list[] = { 3, 1, 0x00, 0x20, 100, 0, 0 };
    uint8_t call[] = { 0x20, 0x00, 0xc5, 0x02, 0x80, 0x03, 0x60 };
    uint8_t want[512], got[512];
    FILE *f;
    int i;

    make_image("iigs-test-35.po", 1600, boot35, sizeof boot35);
    make_image("iigs-test-525.po", 280, boot525, sizeof boot525);
    g_cfg.speed = IIGSHOST_SPEED_UNLIMITED;
    g_cfg.disk[IIGSHOST_DRIVE_35_1] = "iigs-test-35.po";
    start();
    boot_mark("the 3.5\" disk", 0x35);

    call[1] = (uint8_t)(peek(0xc5ff, 1) + 3);           /* the SmartPort entry */
    for (i = 0; i < 512; i++) want[i] = (uint8_t)(i * 3 + 1);
    iigshost_write_mem(0x2000, want, 512);
    iigshost_write_mem(0x300, call, sizeof call);
    iigshost_write_mem(0x380, list, sizeof list);
    iigshost_write_mem(0x2f1, (const uint8_t[]){ 1, 0xff }, 2);
    for (i = 0; i < 600 && peek(0x2f2, 1) == 0xff; i++) frames(1);
    CHECK(peek(0x2f2, 1) == 0, "the write answered %02x", peek(0x2f2, 1));
    CHECK(iigshost_set_disk(IIGSHOST_DRIVE_35_1, NULL), "eject");
    f = fopen("iigs-test-35.po", "rb");
    CHECK(f && fseek(f, 100 * 512, SEEK_SET) == 0 && fread(got, 1, 512, f) == 512 &&
          memcmp(got, want, 512) == 0, "the block is not in the image");
    CHECK(f && fread(got, 1, 512, f) == 512 && got[0] == 101, "the next block was touched");
    if (f) fclose(f);

    CHECK(iigshost_set_disk(IIGSHOST_DRIVE_525_1, "iigs-test-525.po"), "insert the 5.25\"");
    CHECK(!iigshost_set_disk(IIGSHOST_DRIVE_525_2, "no-such.po"), "a missing image was taken");
    iigshost_power_cycle();
    boot_mark("the 5.25\" disk", 0x52);
    iigshost_core_stop();
    remove("iigs-test-35.po");
    remove("iigs-test-525.po");
}

int main(int argc, char **argv)
{
    static const struct { const char *name; void (*run)(void); } tests[] = {
        { "boot", test_boot }, { "memory", test_memory }, { "speed", test_speed },
        { "restart", test_restart }, { "input", test_input }, { "bram", test_bram },
        { "disks", test_disks },
    };
    unsigned i;
    g_cfg.rom = iigs_rom_embedded(1);
    if (!g_cfg.rom) {
        puts("SKIP: no IIgs ROM in this build");
        return 77;
    }
    g_cfg.rom_size = 128 * 1024;
    g_cfg.memory_mb = 8;
    g_cfg.speed = IIGSHOST_SPEED_NORMAL;
    iigshost_set_frame_sink(on_frame, NULL);
    for (i = 0; i < sizeof tests / sizeof *tests; i++)
        if (argc < 2 || strcmp(argv[1], tests[i].name) == 0) tests[i].run();
    puts(g_fail ? "FAILED" : "ok");
    return g_fail;
}
