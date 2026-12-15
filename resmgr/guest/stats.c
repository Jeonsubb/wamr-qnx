/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * /dev/wasm/stats: running statistics over the numbers written to it.
 *
 *   echo 21.5 > /dev/wasm/stats
 *   echo "22.1 23.4" > /dev/wasm/stats
 *   cat /dev/wasm/stats          -> count/min/max/mean
 *   echo reset > /dev/wasm/stats
 *   echo crash > /dev/wasm/stats -> deliberate wild pointer write, to show
 *                                   that the trap stays inside the sandbox
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include "wasm_resmgr.h"

static unsigned count;
static double lo, hi, sum;
static char report[160];
static int report_len;

static void
add(double v)
{
    if (count == 0 || v < lo)
        lo = v;
    if (count == 0 || v > hi)
        hi = v;
    sum += v;
    count++;
}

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
        sum = 0;
        return len;
    }
    if (!strncmp(text, "crash", 5)) {
        volatile uint32_t *wild = (volatile uint32_t *)0x7ffffff0u;
        *wild = 0xdeadbeef; /* outside linear memory: the runtime traps */
        return len;
    }
    for (;;) {
        double v = strtod(p, &end);
        if (end == p)
            break;
        add(v);
        p = end;
    }
    while (*p == ' ' || *p == '\n' || *p == '\t')
        p++;
    return *p ? -EINVAL : len;
}

int32_t
rm_read(int64_t offset, int32_t max)
{
    if (offset == 0) { /* take one snapshot per pass over the "file" */
        if (count)
            report_len = snprintf(report, sizeof(report),
                                  "count=%u min=%.2f max=%.2f mean=%.3f\n",
                                  count, lo, hi, sum / count);
        else
            report_len = snprintf(report, sizeof(report), "count=0\n");
    }
    return rm_reply(offset, max, report, report_len);
}
