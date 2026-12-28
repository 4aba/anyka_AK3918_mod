/*
 * Minimal SNTP client for Anyka AK3918 (uClibc/ARM) local camera mod.
 *
 * - Speaks SNTP/NTP v4 client mode over UDP/123 (RFC 4330 subset).
 * - Sets the system clock with settimeofday() using the server transmit
 *   timestamp plus half of the measured round-trip time (monotonic clock),
 *   so it works even when the local clock starts at 1970.
 * - Default mode loops forever: retries every 15 s until first sync, then
 *   resyncs every hour (or -i SECONDS).
 * - "-1" performs one pass over the server list and exits 0 on success.
 * - Server list: $SNTP_SERVERS (comma separated), else built-in defaults
 *   (LAN gateway first, then public pool servers).
 *
 * Build (cross):
 *   arm-anykav200-linux-uclibcgnueabi-gcc -O2 -Wall -o sntp sntp.c
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define NTP_PORT 123
#define NTP_PACKET_LEN 48
#define NTP_UNIX_OFFSET 2208988800ULL /* 1900-01-01 -> 1970-01-01 */

static const char *default_servers[] = {
    "192.168.5.1",
    "pool.ntp.org",
    "time.google.com",
    "time.cloudflare.com",
    NULL
};

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t get_u32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static long long mono_us(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (long long)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000LL;
}

/* Query one server. Returns 0 on success and fills *out_tv with UTC. */
static int query_server(const char *server, struct timeval *out_tv)
{
    struct addrinfo hints;
    struct addrinfo *res = NULL, *ai;
    int gai, sock = -1, rc = -1;
    uint8_t pkt[NTP_PACKET_LEN];
    struct timeval tv;
    long long t0, t1, rtt_us;
    ssize_t n;
    uint32_t ntp_sec, ntp_frac;
    unsigned long long sec;
    unsigned long long usec;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;

    gai = getaddrinfo(server, "123", &hints, &res);
    if (gai != 0) {
        fprintf(stderr, "[sntp] resolve %s: %s\n", server, gai_strerror(gai));
        return -1;
    }

    for (ai = res; ai != NULL; ai = ai->ai_next) {
        sock = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (sock < 0)
            continue;
        tv.tv_sec = 3;
        tv.tv_usec = 0;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(sock, ai->ai_addr, ai->ai_addrlen) == 0)
            break;
        close(sock);
        sock = -1;
    }
    freeaddrinfo(res);
    if (sock < 0) {
        fprintf(stderr, "[sntp] connect %s: %s\n", server, strerror(errno));
        return -1;
    }

    /* LI=0, VN=4, Mode=3 (client) */
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = (0 << 6) | (4 << 3) | 3;

    t0 = mono_us();
    n = send(sock, pkt, sizeof(pkt), 0);
    if (n != (ssize_t)sizeof(pkt)) {
        fprintf(stderr, "[sntp] send %s: %s\n", server, strerror(errno));
        goto out;
    }
    n = recv(sock, pkt, sizeof(pkt), 0);
    t1 = mono_us();
    if (n < NTP_PACKET_LEN) {
        fprintf(stderr, "[sntp] recv %s: %s\n", server,
                n < 0 ? strerror(errno) : "short packet");
        goto out;
    }

    /* Validate: LI != 3, mode == 4 (server), stratum != 0. */
    if (((pkt[0] >> 6) & 3) == 3) {
        fprintf(stderr, "[sntp] %s: server not synchronized (LI=3)\n", server);
        goto out;
    }
    if ((pkt[0] & 7) != 4) {
        fprintf(stderr, "[sntp] %s: unexpected mode %u\n", server, pkt[0] & 7);
        goto out;
    }
    if (pkt[1] == 0) {
        fprintf(stderr, "[sntp] %s: kiss-o'-death stratum 0\n", server);
        goto out;
    }

    /* Transmit timestamp is bytes 40..47 (NTP era 0, valid until 2036). */
    ntp_sec = get_u32(pkt + 40);
    ntp_frac = get_u32(pkt + 44);
    if (ntp_sec <= NTP_UNIX_OFFSET + 86400UL * 365) {
        fprintf(stderr, "[sntp] %s: bogus transmit timestamp\n", server);
        goto out;
    }
    sec = (unsigned long long)ntp_sec - NTP_UNIX_OFFSET;
    usec = ((unsigned long long)ntp_frac * 1000000ULL) >> 32;

    rtt_us = t1 - t0;
    if (rtt_us < 0)
        rtt_us = 0;
    /* Add half RTT (server transmit -> local receive). */
    usec += (unsigned long long)(rtt_us / 2);
    sec += usec / 1000000ULL;
    usec %= 1000000ULL;

    if (sec < 1700000000ULL) {
        fprintf(stderr, "[sntp] %s: unreasonable time %llu\n", server, sec);
        goto out;
    }

    out_tv->tv_sec = (time_t)sec;
    out_tv->tv_usec = (suseconds_t)usec;
    printf("[sntp] %s stratum=%u rtt=%.1fms offset-ok\n", server, pkt[1],
           rtt_us / 1000.0);
    rc = 0;
out:
    close(sock);
    return rc;
}

int main(int argc, char **argv)
{
    int single = 0;
    long interval = 3600;
    const char *env;
    char listbuf[512];
    const char **servers = NULL;
    char *tok, *save = NULL;
    int nserv = 0, i, argi;
    struct timeval tv;
    time_t last = 0;
    char tbuf[64];
    struct tm tmv;

    for (argi = 1; argi < argc; argi++) {
        if (strcmp(argv[argi], "-1") == 0) {
            single = 1;
        } else if (strcmp(argv[argi], "-i") == 0 && argi + 1 < argc) {
            interval = atol(argv[++argi]);
            if (interval < 30)
                interval = 30;
        } else {
            fprintf(stderr, "usage: %s [-1] [-i seconds]\n", argv[0]);
            return 2;
        }
    }

    env = getenv("SNTP_SERVERS");
    if (env != NULL && env[0] != '\0') {
        strncpy(listbuf, env, sizeof(listbuf) - 1);
        listbuf[sizeof(listbuf) - 1] = '\0';
        servers = calloc(64, sizeof(char *));
        if (servers == NULL)
            return 1;
        tok = strtok_r(listbuf, ",", &save);
        while (tok != NULL && nserv < 63) {
            while (*tok == ' ' || *tok == '\t')
                tok++;
            if (*tok != '\0')
                servers[nserv++] = tok;
            tok = strtok_r(NULL, ",", &save);
        }
    } else {
        for (nserv = 0; default_servers[nserv] != NULL; nserv++)
            ;
        servers = default_servers;
    }
    if (nserv == 0) {
        fprintf(stderr, "[sntp] no servers configured\n");
        return 1;
    }

    for (;;) {
        for (i = 0; i < nserv; i++) {
            if (query_server(servers[i], &tv) == 0) {
                if (settimeofday(&tv, NULL) != 0) {
                    fprintf(stderr, "[sntp] settimeofday: %s\n", strerror(errno));
                    continue;
                }
                last = tv.tv_sec;
                gmtime_r(&last, &tmv);
                strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M:%S UTC", &tmv);
                printf("[sntp] system clock set to %s\n", tbuf);
                fflush(stdout);
                break;
            }
        }
        if (single)
            return (last != 0) ? 0 : 1;
        if (last == 0)
            sleep(15);
        else
            sleep((unsigned int)interval);
    }
}
