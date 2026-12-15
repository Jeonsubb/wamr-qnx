/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * Second version of the stats device, used to show a live update
 * (cp stats_v2.wasm over the running module, then slay -s SIGHUP wasmrm):
 * it also reports the standard deviation and the last value.
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "wasm_resmgr.h"

static unsigned count;
static double lo, hi, sum, sumsq, last;
static char report[200];
static int report_len;

int32_t
rm_write(int64_t offset, int32_t len)
{
    char text[RM_BUF_SIZE + 1];
    char *p = text, *end;

    (void)offset;
    memcpy(text, rm_io, (size_t)len);
    text[len] = '\0';

    if (!strncmp(text, "reset", 5)) {
        count = 0;
        sum = sumsq = 0;
        return len;
    }
    for (;;) {
        double v = strtod(p, &end);
        if (end == p)
            break;
        if (count == 0 || v < lo)
            lo = v;
        if (count == 0 || v > hi)
            hi = v;
        sum += v;
        sumsq += v * v;
        last = v;
        count++;
        p = end;
    }
    while (*p == ' ' || *p == '\n' || *p == '\t')
        p++;
    return *p ? -EINVAL : len;
}

int32_t
rm_read(int64_t offset, int32_t max)
{
    if (offset == 0) {
        if (count) {
            double mean = sum / count;
            double var = sumsq / count - mean * mean;
            report_len = snprintf(
                report, sizeof(report),
                "v2 count=%u min=%.2f max=%.2f mean=%.3f stddev=%.3f "
                "last=%.2f\n",
                count, lo, hi, mean, sqrt(var > 0 ? var : 0), last);
        }
        else
            report_len = snprintf(report, sizeof(report), "v2 count=0\n");
    }
    /* snprintf returns the length it wanted, which a huge value can push
       past the buffer */
    if (report_len > (int)sizeof(report) - 1)
        report_len = (int)sizeof(report) - 1;
    return rm_reply(offset, max, report, report_len);
}
