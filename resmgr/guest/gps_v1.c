/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * /dev/wasm/gps: the scenario wasmrm is for. Think of this file as the
 * parser a GPS receiver's vendor ships to the integrator. Clients write NMEA
 * GGA sentences as they arrive from the serial line and read back the last
 * position fix as text:
 *
 *   echo '$GPGGA,123519,3513.992,N,12904.866,E,1,08,0.9,12.3,M,,M,,*60' > /dev/wasm/gps
 *   cat /dev/wasm/gps    -> fix=1 lat=35.23320 lon=129.08110 sats=8 sentences=1
 *
 * This version has two bugs, left in on purpose. Both are of the kind such a
 * parser really has, and both only show on input a noisy line can produce:
 *
 *   1. number() does not consume a character it does not expect, so a letter
 *      inside a numeric field makes it loop for ever.
 *   2. The satellite count is used as an array index without a range check.
 *
 * gps_v2.c is the vendor's fix.
 */
#include <errno.h>
#include <stdio.h>
#include "wasm_resmgr.h"

#define MAX_SATS 12

/* What must survive a restart of the parser. wasmrm keeps a copy. */
static struct {
    double lat, lon;
    uint32_t have_fix, sats, sentences;
    uint16_t sats_seen[MAX_SATS + 1]; /* how often each count was reported */
} st;
RM_STATE(st, 0x475053 /* "GPS" */)

static char report[160];
static int report_len;

/* Digits and dots; stops at the end of the field. */
static double
number(const char **pp)
{
    const char *p = *pp;
    double v = 0, scale = 0;

    for (;;) {
        char c = *p;
        if (c >= '0' && c <= '9') {
            if (scale != 0) {
                v += (c - '0') * scale;
                scale /= 10;
            }
            else
                v = v * 10 + (c - '0');
            p++;
        }
        else if (c == '.') {
            scale = 0.1;
            p++;
        }
        else if (c == ',' || c == '*' || c == '\0')
            break;
        /* BUG 1: anything else is not consumed and the loop never ends */
    }
    *pp = p;
    return v;
}

/* ddmm.mmm (or dddmm.mmm) to degrees */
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

int32_t
rm_write(int64_t offset, int32_t len)
{
    char text[RM_BUF_SIZE + 1];
    const char *p = text;
    double la, lo;
    unsigned quality, n;
    char ns, ew;

    (void)offset;
    memcpy(text, rm_io, (size_t)len);
    text[len] = '\0';

    if (strncmp(p, "$GPGGA,", 7))
        return -EINVAL;
    p += 7;
    number(&p); /* time of day, not used */
    if (!skip_comma(&p))
        return -EINVAL;
    la = degrees(number(&p));
    if (!skip_comma(&p))
        return -EINVAL;
    ns = (*p && *p != ',') ? *p++ : 0;
    if (!skip_comma(&p))
        return -EINVAL;
    lo = degrees(number(&p));
    if (!skip_comma(&p))
        return -EINVAL;
    ew = (*p && *p != ',') ? *p++ : 0;
    if (!skip_comma(&p))
        return -EINVAL;
    quality = (unsigned)number(&p);
    if (!skip_comma(&p))
        return -EINVAL;
    n = (unsigned)number(&p);

    st.sats_seen[n]++; /* BUG 2: n comes from the wire and is not checked */

    st.sentences++;
    st.have_fix = quality != 0;
    if (st.have_fix) {
        st.lat = ns == 'S' ? -la : la;
        st.lon = ew == 'W' ? -lo : lo;
        st.sats = n;
    }
    return len;
}

int32_t
rm_read(int64_t offset, int32_t max)
{
    if (offset == 0) {
        if (st.have_fix)
            report_len = snprintf(report, sizeof(report),
                                  "fix=1 lat=%.5f lon=%.5f sats=%u sentences=%u\n",
                                  st.lat, st.lon, st.sats, st.sentences);
        else
            report_len = snprintf(report, sizeof(report),
                                  "fix=0 sentences=%u\n", st.sentences);
        if (report_len > (int)sizeof(report) - 1)
            report_len = (int)sizeof(report) - 1;
    }
    return rm_reply(offset, max, report, report_len);
}
