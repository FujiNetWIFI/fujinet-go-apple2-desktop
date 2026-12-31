/*
 * The built-in FujiNet and a power cycle, which restarts it in this process:
 * the card has its devices before the machine starts, and has the same ones in
 * the same order every time. (A second modem and printer once came ahead of
 * disk 1, and GS/OS could not start from it.)
 *
 *   fujinet_restart_test <machine> <libfujinet> <runtime tree>
 *
 * Copyright (C) 2026 Thomas Cherryhomes
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "apple2session.h"
#include "iigs_slip.h"
#include "machine.h"
#include "session_internal.h"
#include "test_tmpdir.h"

/* Somebody's app has the port: FujiNet would connect to that one. */
static int port_taken(void)
{
    struct sockaddr_in at;
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    int taken;
    memset(&at, 0, sizeof at);
    at.sin_family = AF_INET;
    at.sin_port = htons(APPLE2SESSION_SLIP_PORT);
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    taken = connect(fd, (struct sockaddr *)&at, sizeof at) == 0;
    close(fd);
    return taken;
}

/* The devices by type (byte 21 of the DIB), unit 1 first. */
static void bus(apple2session *s, char *out, size_t size)
{
    static const uint8_t dib_call[5] = { 3 };
    const int units = s->mach->fujinet_devices();
    int unit;
    snprintf(out, size, "%d:", units);
    for (unit = 1; unit <= units; unit++) {
        uint8_t dib[64];
        int len = 0;
        const size_t at = strlen(out);
        if (iigs_slip_call(unit, IIGS_SP_STATUS, 3, dib_call, NULL, 0, dib, sizeof dib, &len) != 0 || len < 22)
            snprintf(out + at, size - at, " --");
        else
            snprintf(out + at, size - at, " %02x", dib[21]);
    }
}

int main(int argc, char **argv)
{
    char dir[512], config[600], data[600];
    apple2session_paths paths = { config, data, NULL, NULL };
    apple2session_start_opts o;
    apple2session *s;
    char order[4][128];
    int i, bad = 0;

    if (argc < 4 || access(argv[2], R_OK) != 0) { puts("SKIP: no FujiNet runtime"); return 77; }
    if (port_taken()) { puts("SKIP: port 1985 is in use"); return 77; }
    test_tmpl(dir, sizeof dir, "apple2-restart");
    if (!mkdtemp(dir)) { perror(dir); return 1; }
    snprintf(config, sizeof config, "%s/config", dir);
    snprintf(data, sizeof data, "%s/data", dir);
    paths.fujinet_lib = argv[2];
    paths.fujinet_runtime_src = argv[3];

    if (!(s = apple2session_new(&paths))) return 1;
    apple2session_default_opts(s, &o);
    o.machine = argv[1];
    o.enable_audio = o.enable_gamepad = 0;
    if (apple2session_start(s, &o) != 0) {
        printf("SKIP: %s\n", apple2session_last_error(s));
        return 77;
    }
    if (!apple2session_fujinet_running(s)) {
        printf("FAIL: FujiNet did not start: %s\n", apple2session_last_error(s));
        return 1;
    }
    bus(s, order[0], sizeof order[0]);
    for (i = 1; i < 4; i++) {
        usleep(700000);
        apple2session_reset(s, 1);
        bus(s, order[i], sizeof order[i]);
    }
    apple2session_stop(s);
    apple2session_free(s);
    /* Only now: FujiNet's log has stdout while it runs. */
    for (i = 0; i < 4; i++) {
        printf("%s %d: devices %s\n", i ? "power cycle" : "start", i, order[i]);
        if (order[i][0] == '0' || strcmp(order[i], order[0]) != 0) bad = 1;
    }
    puts(bad ? "FAILED" : "ok");
    return bad;
}
