/*
 * test_simd.c -- every SIMD kernel must give the same bytes as the ordinary code
 * Copyright (C) 2026 Meltytech, LLC
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "../../modules/plus/simd_kernels.h"

#include <framework/mlt_simd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXW 200
#define BUF (MAXW * 2 + 64)

static int failures = 0;
static int enabled = 0;

static void fill(uint8_t *p, int n)
{
    for (int i = 0; i < n; i++) {
        int v = rand();
        /* favor the extremes, where clamping and rounding go wrong */
        p[i] = (v & 0x300) == 0 ? 0 : (v & 0x300) == 0x100 ? 255 : v & 0xff;
    }
}

static void check(const char *what, const void *got, const void *want, int n, int w)
{
    if (memcmp(got, want, n)) {
        const uint8_t *a = got, *b = want;
        int i = 0;
        while (a[i] == b[i])
            i++;
        if (failures++ < 30)
            printf("FAIL %s width=%d byte=%d got=%d want=%d\n", what, w, i, a[i], b[i]);
    }
}

/* With SIMD enabled a wide enough job must be taken, and never otherwise. */
static void check_used(const char *what, int done, int size)
{
    if (enabled ? (size >= 32 && done <= 0) || done < 0 : done != 0) {
        if (failures++ < 30)
            printf("FAIL %s size=%d done=%d with SIMD %s\n",
                   what,
                   size,
                   done,
                   enabled ? "on" : "off");
    }
}

static void test_invert(int w)
{
    uint8_t got[BUF], want[BUF];
    for (int full = 0; full < 2; full++) {
        int min = full ? 0 : 16, max_luma = full ? 255 : 235, max_chroma = full ? 255 : 240;
        int luma = full ? 255 : 251;
        fill(got, BUF);
        memcpy(want, got, BUF);
        int done = simd_invert_yuv422(got, w * 2, luma, min, max_luma, max_chroma);
        check_used("invert", done, w * 2);
        for (int i = 0; i < done; i += 2) {
            int y = luma - want[i], c = 256 - want[i + 1];
            want[i] = y < min ? min : y > max_luma ? max_luma : y;
            want[i + 1] = c < min ? min : c > max_chroma ? max_chroma : c;
        }
        check("invert", got, want, BUF, w);
    }
}

int main(void)
{
    enabled = mlt_cpu_has_avx2();
    printf("AVX2 kernels %s\n", enabled ? "enabled" : "disabled");
    srand(1);
    for (int w = 1; w <= MAXW; w += w < 70 ? 1 : 13) {
        test_invert(w);
    }
    printf("%d failures\n", failures);
    return failures != 0;
}
