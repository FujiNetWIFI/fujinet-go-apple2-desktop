/*
 * Slot 7 of the IIgs against a stand-in FujiNet on the SmartPort-over-SLIP
 * port: a disk and a character device. The machine boots a small call server
 * off the disk's block 0, and the test has it make standard and extended
 * SmartPort calls and ProDOS ones, looking at both ends.
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#define close closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "iigs_host.h"
#include "iigs_roms.h"

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail = 1; printf("FAIL %d: ", __LINE__); \
                           printf(__VA_ARGS__); putchar('\n'); } } while (0)

/* ---- the peer ---- */

#define BLOCKS 400
static uint8_t g_disk[BLOCKS][512];

static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static struct { int n, cmd, pcount, unit, len; uint8_t hdr[5], data[2048]; } g_req;
static int g_sock = -1;

static void put(uint8_t *out, int *n, uint8_t b)
{
    if (b == 0xc0) { out[(*n)++] = 0xdb; b = 0xdc; }
    else if (b == 0xdb) { out[(*n)++] = 0xdb; b = 0xdd; }
    out[(*n)++] = b;
}

static void reply(int seq, int status, const uint8_t *data, int len)
{
    static uint8_t out[4096];
    int n = 0;
    out[n++] = 0xc0;
    put(out, &n, (uint8_t)seq);
    put(out, &n, (uint8_t)status);
    while (len--) put(out, &n, *data++);
    out[n++] = 0xc0;
    send(g_sock, (const char *)out, n, 0);
}

static void serve(const uint8_t *q, int len)
{
    static uint8_t out[512];
    const int cmd = q[1], unit = q[3], blk = q[6] | q[7] << 8 | q[8] << 16;
    int status = 0, n = 0, i;

    pthread_mutex_lock(&g_mtx);
    if (cmd != 5) {                             /* but the listener's own INITs */
        g_req.n++;
        g_req.cmd = cmd;
        g_req.pcount = q[2];
        g_req.unit = unit;
        memcpy(g_req.hdr, q + 6, 5);
        g_req.len = len - 11;
        memcpy(g_req.data, q + 11, (size_t)(len - 11));
    }
    pthread_mutex_unlock(&g_mtx);

    switch (cmd) {
    case 0:                                     /* STATUS */
        if (q[6] == 0 || q[6] == 3) {
            out[0] = unit == 1 ? 0xf8 : 0x70;
            out[1] = unit == 1 ? BLOCKS & 0xff : 0;
            out[2] = unit == 1 ? BLOCKS >> 8 : 0;
            out[3] = 0;
            n = 4;
            if (q[6] == 3) {
                out[4] = 4;
                memset(out + 5, ' ', 16);
                memcpy(out + 5, unit == 1 ? "DISK" : "CHAR", 4);
                out[21] = unit == 1 ? 0x02 : 0x11;
                out[22] = 0x20;
                out[23] = 1;
                out[24] = 2;
                n = 25;
            }
        } else if (q[6] == 'S') {
            memcpy(out, "bytes", n = 5);
        } else {
            status = 0x21;
        }
        break;
    case 1:                                     /* READBLOCK */
        if (blk == 9) status = 0x27;
        else if (blk >= BLOCKS) status = 0x2d;
        else memcpy(out, g_disk[blk], n = 512);
        break;
    case 2:                                     /* WRITEBLOCK */
        if (len >= 11 + 512 && blk < BLOCKS) memcpy(g_disk[blk], q + 11, 512);
        else status = 0x27;
        break;
    case 5:                                     /* INIT: two devices */
        status = unit >= 2;
        break;
    case 8:                                     /* READ */
        n = q[6] | q[7] << 8;
        for (i = 0; i < n && i < 512; i++) out[i] = (uint8_t)(0xc0 + i);
        break;
    default:
        break;
    }
    reply(q[0], status, out, n);
}

static void *peer(void *arg)
{
    static uint8_t in[4096], q[4096];
    int n = 0, esc = 0, got, i;
    (void)arg;
    while ((got = (int)recv(g_sock, (char *)in, sizeof in, 0)) > 0) {
        for (i = 0; i < got; i++) {
            uint8_t b = in[i];
            if (b == 0xc0) {
                if (n >= 11) serve(q, n);
                n = esc = 0;
                continue;
            }
            if (b == 0xdb) { esc = 1; continue; }
            if (esc) { b = b == 0xdc ? 0xc0 : 0xdb; esc = 0; }
            if (n < (int)sizeof q) q[n++] = b;
        }
    }
    return NULL;
}

static int dial(int port)
{
    struct sockaddr_in at;
    int tries;
    memset(&at, 0, sizeof at);
    at.sin_family = AF_INET;
    at.sin_port = htons((unsigned short)port);
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    for (tries = 0; tries < 100; tries++) {
        const struct timespec t = { 0, 50000000 };
        g_sock = (int)socket(AF_INET, SOCK_STREAM, 0);
        if (connect(g_sock, (struct sockaddr *)&at, sizeof at) == 0) return 1;
        close(g_sock);
        nanosleep(&t, NULL);
    }
    return 0;
}

/* ---- the guest ---- */

static int g_a, g_x, g_y, g_carry;

/* Runs the code at $0300, through the server the disk booted. */
static int run(const uint8_t *code, int len)
{
    uint8_t r[5] = { 1 };
    int n;
    iigshost_write_mem(0x300, code, (unsigned)len);
    iigshost_write_mem(0x2f0, r, 1);
    for (n = 0; n < 1200 && r[0]; n++) {
        iigshost_core_run_frame();
        iigshost_read_mem(0x2f0, r, 5);
    }
    CHECK(!r[0], "the call never came back");
    g_a = r[1]; g_x = r[2]; g_y = r[3]; g_carry = r[4] & 1;
    return g_a;
}

/* A SmartPort call, extended when cmd has $40. */
static int call(int cmd, const uint8_t *list, int len)
{
    uint8_t code[] = { 0x20, 0x0d, 0xc7, (uint8_t)cmd, 0x80, 0x03, 0x00, 0x00, 0x60 };
    if (!(cmd & 0x40)) code[6] = 0x60;
    iigshost_write_mem(0x380, list, (unsigned)len);
    pthread_mutex_lock(&g_mtx);
    memset(&g_req, 0, sizeof g_req);
    pthread_mutex_unlock(&g_mtx);
    run(code, sizeof code);
    CHECK(g_carry == (g_a != 0), "cmd %02x: A %02x, carry %d", cmd, g_a, g_carry);
    return g_a;
}
#define CALL(cmd, ...) call(cmd, (const uint8_t[]){ __VA_ARGS__ }, \
                            (int)sizeof((const uint8_t[]){ __VA_ARGS__ }))

static int prodos(int cmd, int unit, int buf, int blk)
{
    const uint8_t zp[6] = { (uint8_t)cmd, (uint8_t)unit, (uint8_t)buf, (uint8_t)(buf >> 8),
                            (uint8_t)blk, (uint8_t)(blk >> 8) };
    static const uint8_t code[] = { 0x20, 0x0a, 0xc7, 0x60 };
    iigshost_write_mem(0x42, zp, 6);
    return run(code, sizeof code);
}

static int same(uint32_t addr, const void *want, unsigned len)
{
    uint8_t got[512];
    iigshost_read_mem(addr, got, len);
    return memcmp(got, want, len) == 0;
}

int main(void)
{
    static const uint8_t server[] = {
        0x01, 0xad, 0xf0, 0x02, 0xf0, 0xfb,     /* LDA $2F0 / BEQ *-3 */
        0x20, 0x00, 0x03,                       /* JSR $300 */
        0x8d, 0xf1, 0x02, 0x8e, 0xf2, 0x02, 0x8c, 0xf3, 0x02,
        0x08, 0x68, 0x8d, 0xf4, 0x02,           /* P */
        0xa9, 0x00, 0x8d, 0xf0, 0x02,
        0x4c, 0x01, 0x08
    };
    iigshost_config cfg;
    pthread_t thread;
    uint8_t b[512], zero = 0;
    int port, i, n;

#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    memset(&cfg, 0, sizeof cfg);
    cfg.rom = iigs_rom_embedded(1);
    cfg.rom_size = 0x20000;
    if (!cfg.rom) { puts("SKIP: no IIgs ROM in this build"); return 77; }
    cfg.memory_mb = 1;
    cfg.speed = IIGSHOST_SPEED_UNLIMITED;
    cfg.fujinet = 1;
    cfg.slip_host = "127.0.0.1";
    srand((unsigned)time(NULL));
    cfg.slip_port = port = 20000 + rand() % 20000;

    for (i = 0; i < BLOCKS; i++)
        for (n = 0; n < 512; n++) g_disk[i][n] = (uint8_t)(i * 7 + n);
    memset(g_disk[0], 0, 512);
    memcpy(g_disk[0], server, sizeof server);

    if (!iigshost_core_start(&cfg)) { printf("FAIL: %s\n", iigshost_last_error()); return 1; }
    if (!dial(port)) { puts("FAIL: nobody listens"); return 1; }
    pthread_create(&thread, NULL, peer, NULL);
    iigshost_write_mem(0x2f0, &zero, 1);
    for (n = 0; n < 6000 && !same(0x801, server + 1, sizeof server - 1); n++)
        iigshost_core_run_frame();
    CHECK(n < 6000, "block 0 was not booted");
    CHECK(iigshost_fujinet_devices() == 2, "%d devices", iigshost_fujinet_devices());
    if (g_fail) return 1;

    /* STATUS */
    CHECK(CALL(0x00, 3, 0, 0x00, 0x20, 0) == 0 && g_x == 8, "host status: %02x, %d bytes", g_a, g_x);
    CHECK(same(0x2000, "\x02", 1), "the device count");
    CHECK(CALL(0x00, 3, 1, 0x00, 0x20, 3) == 0 && g_x == 25, "DIB: %02x, %d bytes", g_a, g_x);
    iigshost_read_mem(0x2000, b, 25);
    CHECK(b[1] == (BLOCKS & 0xff) && b[2] == BLOCKS >> 8 && b[4] == 4 && !memcmp(b + 5, "DISK", 4) &&
          b[21] == 2 && b[22] == 0xa0, "the DIB, with extended calls offered: %02x", b[22]);
    CHECK(CALL(0x40, 3, 1, 0x00, 0x20, 0x02, 0x00, 3) == 0 && g_x == 26, "extended DIB: %02x, %d bytes", g_a, g_x);
    iigshost_read_mem(0x022000, b, 26);
    CHECK(b[1] == (BLOCKS & 0xff) && b[2] == BLOCKS >> 8 && !b[3] && !b[4] && b[5] == 4 &&
          !memcmp(b + 6, "DISK", 4) && b[22] == 2, "the extended DIB has a 32-bit block count");
    CHECK(CALL(0x40, 3, 1, 0x00, 0x20, 0x02, 0x00, 0) == 0 && g_x == 5, "extended status: %d bytes", g_x);
    CHECK(CALL(0x40, 4, 2, 0x00, 0x21, 0x02, 0x00, 'S', 6) == 0 && g_x == 5 && same(0x022100, "bytes", 5),
          "a character device's own status code");
    CHECK(g_req.unit == 2 && g_req.pcount == 4 && g_req.hdr[0] == 'S' && g_req.hdr[1] == 6,
          "the network unit goes along: %d %d %d", g_req.unit, g_req.pcount, g_req.hdr[1]);

    /* blocks */
    CHECK(CALL(0x01, 3, 1, 0x00, 0x20, 5, 0, 0) == 0 && g_x == 0 && g_y == 2, "read: %02x %02x%02x", g_a, g_y, g_x);
    CHECK(same(0x2000, g_disk[5], 512), "block 5");
    CHECK(CALL(0x41, 3, 1, 0x00, 0xff, 0x03, 0x00, 0x2c, 1, 0, 0) == 0, "extended read: %02x", g_a);
    CHECK(same(0x03ff00, g_disk[300], 512), "block 300, over a bank's end");
    CHECK(CALL(0x41, 3, 1, 0x00, 0x20, 0x03, 0x00, 5, 0, 0, 1) == 0x2d && g_req.n == 0, "a block past 24 bits: %02x", g_a);
    CHECK(CALL(0x01, 3, 1, 0x00, 0x20, 9, 0, 0) == 0x27, "the device's error: %02x", g_a);
    for (i = 0; i < 512; i++) b[i] = (uint8_t)(0xc0 ^ i);
    iigshost_write_mem(0x034000, b, 512);
    CHECK(CALL(0x42, 3, 1, 0x00, 0x40, 0x03, 0x00, 77, 0, 0, 0) == 0 && !memcmp(g_disk[77], b, 512), "extended write");
    iigshost_write_mem(0x2000, b, 512);
    CHECK(CALL(0x02, 3, 1, 0x00, 0x20, 78, 0, 0) == 0 && !memcmp(g_disk[78], b, 512), "write");

    /* the character device */
    iigshost_write_mem(0x035000, (const uint8_t *)"\x03\x00\xc0\xdb\x01", 5);
    CHECK(CALL(0x44, 3, 2, 0x00, 0x50, 0x03, 0x00, 'O') == 0 && g_req.cmd == 4 && g_req.hdr[0] == 'O' &&
          g_req.len == 5 && !memcmp(g_req.data, "\x03\x00\xc0\xdb\x01", 5), "extended control: %d bytes", g_req.len);
    CHECK(CALL(0x46, 1, 2) == 0 && g_req.cmd == 6, "open");
    CHECK(CALL(0x48, 4, 2, 0x00, 0x60, 0x03, 0x00, 7, 0, 0, 0, 0) == 0 && g_x == 7 &&
          same(0x036000, "\xc0\xc1\xc2\xc3\xc4\xc5\xc6", 7), "extended read of 7: %d", g_x);
    CHECK(CALL(0x49, 4, 2, 0x00, 0x60, 0x03, 0x00, 4, 0, 0, 0, 0) == 0 && g_req.cmd == 9 && g_req.len == 4 &&
          !memcmp(g_req.data, "\xc0\xc1\xc2\xc3", 4), "extended write of 4: %d", g_req.len);
    CHECK(CALL(0x47, 1, 2) == 0 && g_req.cmd == 7, "close");

    /* what goes wrong */
    CHECK(CALL(0x41, 3, 7, 0x00, 0x20, 0x03, 0x00, 5, 0, 0, 0) == 0x28, "no such unit: %02x", g_a);
    CHECK(CALL(0x01, 2, 1, 0x00, 0x20, 5, 0, 0) == 0x04, "parameter count: %02x", g_a);
    CHECK(CALL(0x4b, 1, 1) == 0x01, "no such call: %02x", g_a);

    /* ProDOS */
    CHECK(prodos(0, 0x70, 0, 0) == 0 && !g_carry && (g_x | g_y << 8) == BLOCKS, "ProDOS status: %02x, %d blocks", g_a, g_x | g_y << 8);
    CHECK(prodos(1, 0x70, 0x2000, 6) == 0 && same(0x2000, g_disk[6], 512), "ProDOS read");
    CHECK(prodos(2, 0x70, 0x2000, 79) == 0 && !memcmp(g_disk[79], g_disk[6], 512), "ProDOS write");
    CHECK(prodos(0, 0xf0, 0, 0) == 0x28 && g_carry, "the character device is no drive: %02x", g_a);

    /* FujiNet goes away */
    shutdown(g_sock, 2);
    close(g_sock);              /* Windows leaves recv waiting until then */
    pthread_join(thread, NULL);
    for (n = 0; n < 200 && iigshost_fujinet_devices(); n++) {
        const struct timespec t = { 0, 20000000 };
        nanosleep(&t, NULL);
    }
    CHECK(prodos(1, 0x70, 0x2000, 6) != 0 && g_carry, "a read with FujiNet gone worked");
    CHECK(CALL(0x00, 3, 0, 0x00, 0x20, 0) == 0 && same(0x2000, "", 1), "no devices left");

    iigshost_core_stop();
    puts(g_fail ? "FAILED" : "ok");
    return g_fail;
}
