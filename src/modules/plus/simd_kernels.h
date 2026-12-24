/*
 * simd_kernels.h -- x86 SIMD kernels for the plus module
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

#ifndef PLUS_SIMD_KERNELS_H
#define PLUS_SIMD_KERNELS_H

#include <stdint.h>

/* Inverts yuv422 data. Returns bytes done, always even; 0 without AVX2. */
int simd_invert_yuv422(uint8_t *p, int size, int invert_luma, int min, int max_luma, int max_chroma);

#endif
