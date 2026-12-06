#pragma once
// Unutrašnje petlje metode virtuelnih cijevi napisane AVX2 intrinzicima (4 double broja odjednom).
//
// Zašto ručno: MSVC uz /openmp:llvm ne prihvata `#pragma omp simd`, a sam ne vektorizuje petlje s grananjem
// (izbor vrijednosti ? :) ni s min/max. Ručna verzija radi na svakom kompajleru isto.
//
// Svaka funkcija obrađuje UNUTRAŠNJE ćelije (sva četiri susjeda postoje) s indeksima [iBegin, iEnd) po četiri
// odjednom i vraća indeks do kojeg je stigla; ostatak (< 4 ćelije) i rubne ćelije računa skalarni kod. Svaka
// operacija je ista IEEE-754 operacija kao u skalarnom kodu i istim redoslijedom (bez FMA, bez preuređivanja),
// pa je rezultat bit po bit isti kao skalarni – i nezavisan od broja niti.
//
// Dostupno samo na x86-64 (PRS_HAS_AVX2_KERNELS); simdEnabled() još provjerava procesor i varijablu okruženja
// PRS_SIMD (PRS_SIMD=0 isključuje AVX2, za mjerenje ubrzanja).

#include <cstddef>

namespace prs::kernels
{
    struct FluxArgs
    {
        const double* b;  // teren
        const double* d;  // dubina vode
        double* d1;       // kopija d (voda prije razmjene)
        double* fL;
        double* fR;
        double* fT;
        double* fB;
        std::ptrdiff_t W; // širina reda (pomak do gornjeg/donjeg susjeda)
        double gravityDt, friction, minDepth, depthCap, dt, area;
    };

    struct WaterArgs
    {
        const double* d1;
        const double* fL;
        const double* fR;
        const double* fT;
        const double* fB;
        double* d;
        double* u;
        double* v;
        double* dMax;
        std::ptrdiff_t W;
        double dtOverArea, area, l, minDepth, froudeLimit2, g, waveDepthCap;
    };

    // Djelimični rezultati faze vode (zbir i maksimumi) – sabiraju se u OpenMP redukciji pozivaoca.
    struct WaterAccum
    {
        double negCorrection = 0.0;
        double maxWave = 0.0;
        double maxSpeed2 = 0.0;
        double maxDepth = 0.0;
    };

    bool simdEnabled();

    std::size_t fluxInteriorAvx2(const FluxArgs& a, std::size_t iBegin, std::size_t iEnd);
    std::size_t waterInteriorAvx2(const WaterArgs& a, std::size_t iBegin, std::size_t iEnd, WaterAccum& acc);
}
