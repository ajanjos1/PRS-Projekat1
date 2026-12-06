// AVX2 verzije unutrašnjih petlji virtuelnih cijevi (vidi VirtualPipesKernels.hpp).
// Ovaj fajl se prevodi sa /arch:AVX2 (MSVC) ili -mavx2 (GCC/Clang), a poziva se samo ako procesor ima AVX2.
//
// Pravila koja čuvaju bit-identičnost sa skalarnim kodom:
//   std::max(a, b) == _mm256_max_pd(b, a)   (oba vraćaju a kad su jednaki, npr. +0 i −0)
//   std::min(a, b) == _mm256_min_pd(b, a)
//   uslov ? x : y  == _mm256_blendv_pd(y, x, maska)
//   isti redoslijed sabiranja i množenja kao u skalarnom izrazu; bez FMA (a·b + c se računa kao dvije operacije).

#include "VirtualPipesKernels.hpp"

#include "MathUtils.hpp"

#if defined(PRS_HAS_AVX2_KERNELS)
#include <immintrin.h>
#endif

#include <cstdint>

namespace prs::kernels
{
#if defined(PRS_HAS_AVX2_KERNELS)
    namespace
    {
        // Četiri neoznačena 32-bitna broja podijeljena sa 3, tačno: q = (x · 0xAAAAAAAB) >> 33.
        // AVX2 nema cjelobrojno dijeljenje, a _mm_mul_epu32 množi samo parne trake (0 i 2), pa se neparne
        // pomjere na parna mjesta i rezultati spoje.
        inline __m128i divideBy3(__m128i x)
        {
            const __m128i m = _mm_set1_epi32(static_cast<int>(0xAAAAAAABu));
            const __m128i even = _mm_srli_epi64(_mm_mul_epu32(x, m), 33);                     // trake 0, 2
            const __m128i odd = _mm_srli_epi64(_mm_mul_epu32(_mm_srli_epi64(x, 32), m), 33); // trake 1, 3
            return _mm_or_si128(even, _mm_slli_epi64(odd, 32));
        }

        // h^(7/3) za 4 dubine; ista aritmetika kao powSevenThirds() u MathUtils.hpp.
        inline __m256d powSevenThirds4(__m256d x)
        {
            const __m128i bits = _mm_castps_si128(_mm256_cvtpd_ps(x));
            const __m128i guess = _mm_sub_epi32(_mm_set1_epi32(static_cast<int>(kInvCbrtMagic)), divideBy3(bits));
            __m256d r = _mm256_cvtps_pd(_mm_castsi128_ps(guess));
            const __m256d c43 = _mm256_set1_pd(kFourThirds), c13 = _mm256_set1_pd(kOneThird);
            for (int k = 0; k < 4; ++k)
            {
                const __m256d r3 = _mm256_mul_pd(_mm256_mul_pd(r, r), r);
                r = _mm256_mul_pd(r, _mm256_sub_pd(c43, _mm256_mul_pd(_mm256_mul_pd(x, r3), c13)));
            }
            const __m256d cbrt = _mm256_mul_pd(x, _mm256_mul_pd(r, r));
            return _mm256_mul_pd(_mm256_mul_pd(x, x), cbrt);
        }

        inline __m256d maxd(__m256d a, __m256d b) { return _mm256_max_pd(b, a); } // == std::max(a, b)
        inline __m256d mind(__m256d a, __m256d b) { return _mm256_min_pd(b, a); } // == std::min(a, b)
        inline __m256d select(__m256d mask, __m256d yes, __m256d no) { return _mm256_blendv_pd(no, yes, mask); }
        inline __m256d gt(__m256d a, __m256d b) { return _mm256_cmp_pd(a, b, _CMP_GT_OQ); }
        inline __m256d lt(__m256d a, __m256d b) { return _mm256_cmp_pd(a, b, _CMP_LT_OQ); }

        // Jedna cijev za 4 ćelije: isto kao pipeOutflowBezGrananja() u VirtualPipesSolver.cpp.
        inline __m256d pipe4(__m256d fOld, __m256d bHere, __m256d etaHere, __m256d bNb, __m256d etaNb, __m256d gravityDt,
                             __m256d friction, bool frictionOn, __m256d minDepth, __m256d depthCap)
        {
            const __m256d zero = _mm256_setzero_pd();
            const __m256d dEta = _mm256_sub_pd(etaHere, etaNb);
            const __m256d h = _mm256_sub_pd(maxd(etaHere, etaNb), maxd(bHere, bNb));
            const __m256d hs = maxd(h, minDepth);
            const __m256d h73 = powSevenThirds4(hs);

            const __m256d f0 = _mm256_add_pd(fOld, _mm256_mul_pd(_mm256_mul_pd(gravityDt, mind(h, depthCap)), dEta));
            __m256d f = f0;
            if (frictionOn)
            {
                const __m256d fTrenje = _mm256_div_pd(_mm256_mul_pd(f0, h73), _mm256_add_pd(h73, _mm256_mul_pd(friction, fOld)));
                f = select(gt(fOld, zero), fTrenje, f0);
            }
            const __m256d vrijedi = _mm256_and_pd(_mm256_and_pd(_mm256_or_pd(gt(fOld, zero), gt(dEta, zero)), gt(h, minDepth)), gt(f0, zero));
            return _mm256_and_pd(vrijedi, f); // maska ? f : 0
        }
    }

    std::size_t fluxInteriorAvx2(const FluxArgs& a, std::size_t iBegin, std::size_t iEnd)
    {
        const __m256d gravityDt = _mm256_set1_pd(a.gravityDt), friction = _mm256_set1_pd(a.friction);
        const __m256d minDepth = _mm256_set1_pd(a.minDepth), depthCap = _mm256_set1_pd(a.depthCap);
        const __m256d dt = _mm256_set1_pd(a.dt), area = _mm256_set1_pd(a.area);
        const __m256d zero = _mm256_setzero_pd(), one = _mm256_set1_pd(1.0);
        const bool frictionOn = a.friction > 0.0;
        const std::ptrdiff_t W = a.W;

        std::size_t i = iBegin;
        for (; i + 4 <= iEnd; i += 4)
        {
            const double* bp = a.b + i;
            const double* dp = a.d + i;
            const __m256d di = _mm256_loadu_pd(dp);
            _mm256_storeu_pd(a.d1 + i, di);
            const __m256d bi = _mm256_loadu_pd(bp);
            const __m256d etai = _mm256_add_pd(bi, di);

            const auto neighbour = [&](std::ptrdiff_t o, double* f) {
                const __m256d bN = _mm256_loadu_pd(bp + o);
                const __m256d etaN = _mm256_add_pd(bN, _mm256_loadu_pd(dp + o));
                return pipe4(_mm256_loadu_pd(f + i), bi, etai, bN, etaN, gravityDt, friction, frictionOn, minDepth, depthCap);
            };
            const __m256d left = neighbour(-1, a.fL);
            const __m256d right = neighbour(1, a.fR);
            const __m256d top = neighbour(-W, a.fT);
            const __m256d bottom = neighbour(W, a.fB);

            // Mei 2007, jed. 4: odljev ne smije biti veći od vode u ćeliji.
            const __m256d outVolume = _mm256_mul_pd(_mm256_add_pd(_mm256_add_pd(_mm256_add_pd(left, right), top), bottom), dt);
            const __m256d waterVolume = _mm256_mul_pd(di, area);
            const __m256d k = select(gt(outVolume, waterVolume), _mm256_div_pd(waterVolume, outVolume), one);
            const __m256d mokra = gt(di, zero);
            _mm256_storeu_pd(a.fL + i, _mm256_and_pd(mokra, _mm256_mul_pd(left, k)));
            _mm256_storeu_pd(a.fR + i, _mm256_and_pd(mokra, _mm256_mul_pd(right, k)));
            _mm256_storeu_pd(a.fT + i, _mm256_and_pd(mokra, _mm256_mul_pd(top, k)));
            _mm256_storeu_pd(a.fB + i, _mm256_and_pd(mokra, _mm256_mul_pd(bottom, k)));
        }
        return i;
    }

    std::size_t waterInteriorAvx2(const WaterArgs& a, std::size_t iBegin, std::size_t iEnd, WaterAccum& acc)
    {
        const __m256d dtOverArea = _mm256_set1_pd(a.dtOverArea), area = _mm256_set1_pd(a.area), l = _mm256_set1_pd(a.l);
        const __m256d minDepth = _mm256_set1_pd(a.minDepth), froude = _mm256_set1_pd(a.froudeLimit2);
        const __m256d g = _mm256_set1_pd(a.g), cap = _mm256_set1_pd(a.waveDepthCap);
        const __m256d zero = _mm256_setzero_pd(), half = _mm256_set1_pd(0.5), one = _mm256_set1_pd(1.0), two = _mm256_set1_pd(2.0);
        const __m256d absMask = _mm256_castsi256_pd(_mm256_set1_epi64x(0x7FFFFFFFFFFFFFFFll));
        const bool froudeOn = a.froudeLimit2 > 0.0;
        const std::ptrdiff_t W = a.W;

        __m256d negSum = zero, maxWave = _mm256_set1_pd(acc.maxWave), maxSpeed2 = _mm256_set1_pd(acc.maxSpeed2),
                maxDepth = _mm256_set1_pd(acc.maxDepth);
        std::size_t i = iBegin;
        for (; i + 4 <= iEnd; i += 4)
        {
            const __m256d outL = _mm256_loadu_pd(a.fL + i), outR = _mm256_loadu_pd(a.fR + i);
            const __m256d outT = _mm256_loadu_pd(a.fT + i), outB = _mm256_loadu_pd(a.fB + i);
            const __m256d inL = _mm256_loadu_pd(a.fR + i - 1); // lijevi susjed šalje udesno
            const __m256d inR = _mm256_loadu_pd(a.fL + i + 1);
            const __m256d inT = _mm256_loadu_pd(a.fB + i - W);
            const __m256d inB = _mm256_loadu_pd(a.fT + i + W);

            const __m256d before = _mm256_loadu_pd(a.d1 + i);
            const __m256d sumIn = _mm256_add_pd(_mm256_add_pd(_mm256_add_pd(inL, inR), inT), inB);
            const __m256d sumOut = _mm256_add_pd(_mm256_add_pd(_mm256_add_pd(outL, outR), outT), outB);
            __m256d after = _mm256_add_pd(before, _mm256_mul_pd(dtOverArea, _mm256_sub_pd(sumIn, sumOut)));
            const __m256d negative = lt(after, zero);
            negSum = _mm256_add_pd(negSum, _mm256_and_pd(negative, _mm256_mul_pd(_mm256_sub_pd(zero, after), area)));
            after = _mm256_andnot_pd(negative, after); // negativno -> 0
            _mm256_storeu_pd(a.d + i, after);
            const __m256d oldMax = _mm256_loadu_pd(a.dMax + i);
            _mm256_storeu_pd(a.dMax + i, select(gt(after, oldMax), after, oldMax));

            const __m256d meanDepth = _mm256_mul_pd(half, _mm256_add_pd(before, after));
            const __m256d deep = gt(meanDepth, minDepth);
            const __m256d inv = _mm256_div_pd(one, _mm256_mul_pd(l, meanDepth));
            __m256d ui = _mm256_and_pd(deep, _mm256_mul_pd(_mm256_mul_pd(half, _mm256_add_pd(_mm256_sub_pd(inL, outL), _mm256_sub_pd(outR, inR))), inv));
            __m256d vi = _mm256_and_pd(deep, _mm256_mul_pd(_mm256_mul_pd(half, _mm256_add_pd(_mm256_sub_pd(inT, outT), _mm256_sub_pd(outB, inB))), inv));
            if (froudeOn)
            {
                const __m256d sp2 = _mm256_add_pd(_mm256_mul_pd(ui, ui), _mm256_mul_pd(vi, vi));
                const __m256d lim2 = _mm256_mul_pd(froude, maxd(before, after));
                const __m256d tooFast = gt(sp2, lim2);
                const __m256d k = _mm256_sqrt_pd(_mm256_div_pd(lim2, sp2));
                ui = select(tooFast, _mm256_mul_pd(ui, k), ui);
                vi = select(tooFast, _mm256_mul_pd(vi, k), vi);
            }
            _mm256_storeu_pd(a.u + i, ui);
            _mm256_storeu_pd(a.v + i, vi);

            const __m256d wave = _mm256_add_pd(_mm256_mul_pd(two, _mm256_sqrt_pd(_mm256_mul_pd(g, mind(after, cap)))),
                                               maxd(_mm256_and_pd(ui, absMask), _mm256_and_pd(vi, absMask)));
            maxWave = maxd(maxWave, wave);
            maxSpeed2 = maxd(maxSpeed2, _mm256_add_pd(_mm256_mul_pd(ui, ui), _mm256_mul_pd(vi, vi)));
            maxDepth = maxd(maxDepth, after);
        }

        alignas(32) double t[4];
        _mm256_store_pd(t, negSum);
        acc.negCorrection += (t[0] + t[1]) + (t[2] + t[3]);
        const auto hmax = [&](__m256d v, double& m) {
            _mm256_store_pd(t, v);
            for (double x : t)
                m = (m < x) ? x : m;
        };
        hmax(maxWave, acc.maxWave);
        hmax(maxSpeed2, acc.maxSpeed2);
        hmax(maxDepth, acc.maxDepth);
        return i;
    }
#else
    std::size_t fluxInteriorAvx2(const FluxArgs&, std::size_t iBegin, std::size_t) { return iBegin; }
    std::size_t waterInteriorAvx2(const WaterArgs&, std::size_t iBegin, std::size_t, WaterAccum&) { return iBegin; }
#endif
}
