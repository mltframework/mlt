/**
 * \file mlt_simd.h
 * \brief runtime detection of x86 SIMD instruction sets (internal header)
 *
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

#ifndef MLT_SIMD_H
#define MLT_SIMD_H

#include <stdlib.h>

/*
 * SIMD kernels must call mlt_cpu_has_avx2() before executing any AVX2
 * instruction, and report that they did nothing when it returns 0 so that the caller takes
 * the ordinary C path. Setting the environment variable MLT_SIMD=0 forces
 * the ordinary path.
 */

#if defined(__GNUC__) && defined(__x86_64__)
#define MLT_SIMD_X86 1
#define MLT_TARGET_AVX2 __attribute__((target("avx2")))
#endif

static inline int mlt_simd_enabled(void)
{
    static int cached = 0; /* 0 = unknown, 1 = enabled, 2 = disabled */
    int state = cached;
    if (!state) {
        const char *env = getenv("MLT_SIMD");
        state = env && env[0] == '0' && !env[1] ? 2 : 1;
        cached = state;
    }
    return state == 1;
}

static inline int mlt_cpu_has_avx2(void)
{
#ifdef MLT_SIMD_X86
    return mlt_simd_enabled() && __builtin_cpu_supports("avx2");
#else
    return 0;
#endif
}

#endif
