// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <Accelerate/Accelerate.h>

#include "realtime.h"

// The vDSP functions the render thread may call. Apple does not mark them for the compiler's check
// (F-72), so this is the only place where that check is turned off. They compute on memory of the
// caller; convolver_test verifies that they allocate nothing.
#if defined(__has_warning)
#if __has_warning("-Wfunction-effects")
#define VSPK_VDSP_UNCHECKED
#endif
#endif
#ifdef VSPK_VDSP_UNCHECKED
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wfunction-effects"
#endif

namespace vspk::vdsp {

// out[n] = sum of x[n + p] * filter[p], for n < count and p < length
inline void correlate(const float *x, const float *filter, float *out, vDSP_Length count,
                      vDSP_Length length) VSPK_REALTIME {
    vDSP_conv(x, 1, filter, 1, out, 1, count, length);
}

// inout += x
inline void add(const float *x, float *inout, vDSP_Length count) VSPK_REALTIME {
    vDSP_vadd(x, 1, inout, 1, inout, 1, count);
}

// inout += a * b, complex
inline void multiply_add(const DSPSplitComplex &a, const DSPSplitComplex &b,
                         const DSPSplitComplex &inout, vDSP_Length count) VSPK_REALTIME {
    vDSP_zvma(&a, 1, &b, 1, &inout, 1, &inout, 1, count);
}

// The spectrum of 2^log2 real samples, twice as large as the mathematical one; the real value at
// half the rate is in imagp[0]. temporary: as large as out.
inline void forward(FFTSetup setup, const float *in, const DSPSplitComplex &out,
                    const DSPSplitComplex &temporary, vDSP_Length log2) VSPK_REALTIME {
    vDSP_ctoz(reinterpret_cast<const DSPComplex *>(in), 2, &out, 1, vDSP_Length{1} << (log2 - 1));
    vDSP_fft_zript(setup, &out, 1, &temporary, log2, kFFTDirection_Forward);
}

// Back again. forward() and inverse() together multiply by 2 * 2^log2. Overwrites the spectrum.
inline void inverse(FFTSetup setup, const DSPSplitComplex &spectrum, float *out,
                    const DSPSplitComplex &temporary, vDSP_Length log2) VSPK_REALTIME {
    vDSP_fft_zript(setup, &spectrum, 1, &temporary, log2, kFFTDirection_Inverse);
    vDSP_ztoc(&spectrum, 1, reinterpret_cast<DSPComplex *>(out), 2, vDSP_Length{1} << (log2 - 1));
}

}  // namespace vspk::vdsp

#ifdef VSPK_VDSP_UNCHECKED
#pragma clang diagnostic pop
#undef VSPK_VDSP_UNCHECKED
#endif
