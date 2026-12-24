/*
 * simd_kernels.c -- x86 SIMD kernels for the plus module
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

#include "simd_kernels.h"

#include <framework/mlt_simd.h>

#ifdef MLT_SIMD_X86
#include <immintrin.h>

MLT_TARGET_AVX2
static int invert_avx2(uint8_t *p, int size, int invert_luma, int min, int max_luma, int max_chroma)
{
    /* bytes alternate luma, chroma */
    const __m256i low = _mm256_set1_epi8(min);
    const __m256i high = _mm256_set1_epi16(max_luma | (max_chroma << 8));
    const __m256i luma = _mm256_set1_epi16(invert_luma);
    const __m256i chroma = _mm256_set1_epi16(0x00FF);
    const __m256i chroma_one = _mm256_set1_epi16(0x0100);
    const __m256i luma_lane = _mm256_set1_epi16(0x00FF);
    int i;
    for (i = 0; i + 32 <= size; i += 32) {
        __m256i v = _mm256_loadu_si256((const __m256i *) (p + i));
        /* invert_luma - y, and 256 - c which saturates to 255 before clamping */
        __m256i y = _mm256_subs_epu8(luma, v);
        __m256i c = _mm256_adds_epu8(_mm256_subs_epu8(_mm256_slli_epi16(chroma, 8), v), chroma_one);
        v = _mm256_blendv_epi8(c, y, luma_lane);
        v = _mm256_min_epu8(_mm256_max_epu8(v, low), high);
        _mm256_storeu_si256((__m256i *) (p + i), v);
    }
    return i;
}

#endif /* MLT_SIMD_X86 */

int simd_invert_yuv422(uint8_t *p, int size, int invert_luma, int min, int max_luma, int max_chroma)
{
#ifdef MLT_SIMD_X86
    if (mlt_cpu_has_avx2())
        return invert_avx2(p, size, invert_luma, min, max_luma, max_chroma);
#endif
    return 0;
}
