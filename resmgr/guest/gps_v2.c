/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * /dev/wasm/gps, version 2: the vendor's fix for gps_v1.c. It is loaded into
 * the running device with
 *
 *   cp gps_v2.wasm gps.wasm; slay -s SIGHUP wasmrm
 *
 * Changes from version 1:
 *   - a character that does not belong in a number ends the sentence with
 *     EINVAL instead of looping
 *   - the satellite count, latitude, longitude and altitude are range
 *     checked
 *   - the NMEA checksum is verified
 *   - the report has the altitude and the number of rejected sentences
 */
#include <errno.h>
#include <stdio.h>
#include "wasm_resmgr.h"

#define MAX_SATS 12

/* Version 1's state with two fields appended, under the same id: wasmrm
   carries the last fix over when this version replaces version 1. */
static struct {
    double lat, lon;
    uint32_t have_fix, sats, sentences;
    uint16_t sats_seen[MAX_SATS + 1];
    /* new in version 2 */
    uint32_t rejected;
    double alt;
} st;
RM_STATE(st, 0x475053 /* "GPS" */)

static char report[200];
static int report_len;

/* Digits with at most one dot. Returns 0 if the field holds anything else. */
static int
number(const char **pp, double *out)
{
    const char *p = *pp;
    double v = 0, scale = 0;

    for (;; p++) {
        char c = *p;
        if (c >= '0' && c <= '9') {
            if (scale != 0) {
                v += (c - '0') * scale;
                scale /= 10;
            }
            else
                v = v * 10 + (c - '0');
        }
        else if (c == '.' && scale == 0)
            scale = 0.1;
        else if (c == ',' || c == '*' || c == '\0')
            break;
        else
            return 0;
    }
    *pp = p;
    *out = v;
    return 1;
}

static double
degrees(double v)
{
    int d = (int)(v / 100);
    return d + (v - d * 100) / 60;
}

static int
skip_comma(const char **pp)
{
    if (**pp != ',')
        return 0;
    (*pp)++;
    return 1;
}

static int
hex(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* "$....*HH": HH is the XOR of every character between '$' and '*' */
static int
checksum_ok(const char *s)
{
    unsigned sum = 0;
    const char *p;

    for (p = s + 1; *p && *p != '*'; p++)
        sum ^= (unsigned char)*p;
    return *p == '*' && hex(p[1]) >= 0 && hex(p[2]) >= 0
           && (unsigned)(hex(p[1]) * 16 + hex(p[2])) == sum;
}

static int
parse(const char *p)
{
    double t, la, lo, q, n, hdop, a;
    char ns, ew;
    int below;

    if (strncmp(p, "$GPGGA,", 7) || !checksum_ok(p))
        return 0;
    p += 7;
    if (!number(&p, &t) || !skip_comma(&p))
        return 0;
    if (!number(&p, &la) || !skip_comma(&p))
        return 0;
    ns = (*p && *p != ',') ? *p++ : 0;
    if (!skip_comma(&p))
        return 0;
    if (!number(&p, &lo) || !skip_comma(&p))
        return 0;
    ew = (*p && *p != ',') ? *p++ : 0;
    if (!skip_comma(&p))
        return 0;
    if (!number(&p, &q) || !skip_comma(&p))
        return 0;
    if (!number(&p, &n) || n > MAX_SATS || !skip_comma(&p))
        return 0;
    if (!number(&p, &hdop) || !skip_comma(&p))
        return 0;
    below = *p == '-'; /* altitude can be below the geoid */
    if (below)
        p++;
    if (!number(&p, &a))
        return 0;
    if (below)
        a = -a;
    if (la > 9000 || lo > 18000 || a > 100000)
        return 0;

    st.sats_seen[(unsigned)n]++;
    st.sentences++;
    st.have_fix = q != 0;
    if (st.have_fix) {
        st.lat = ns == 'S' ? -degrees(la) : degrees(la);
        st.lon = ew == 'W' ? -degrees(lo) : degrees(lo);
        st.sats = (unsigned)n;
        st.alt = a;
    }
    return 1;
}

int32_t
rm_write(int64_t offset, int32_t len)
{
    char text[RM_BUF_SIZE + 1];

    (void)offset;
    memcpy(text, rm_io, (size_t)len);
    text[len] = '\0';
    if (!parse(text)) {
        st.rejected++;
        return -EINVAL;
    }
    return len;
}

int32_t
rm_read(int64_t offset, int32_t max)
{
    if (offset == 0) {
        if (st.have_fix)
            report_len = snprintf(report, sizeof(report),
                                  "v2 fix=1 lat=%.5f lon=%.5f alt=%.1f sats=%u "
                                  "sentences=%u rejected=%u\n",
                                  st.lat, st.lon, st.alt, st.sats,
                                  st.sentences, st.rejected);
        else
            report_len = snprintf(report, sizeof(report),
                                  "v2 fix=0 sentences=%u rejected=%u\n",
                                  st.sentences, st.rejected);
        if (report_len > (int)sizeof(report) - 1)
            report_len = (int)sizeof(report) - 1;
    }
    return rm_reply(offset, max, report, report_len);
}
