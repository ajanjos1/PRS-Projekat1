#pragma once
// Male numeričke pomoćne funkcije.

#include <bit>
#include <cstdint>
#include <limits>

namespace prs
{
    static_assert(std::numeric_limits<double>::is_iec559, "Potreban je IEEE-754 double");

    // Konstante kubnog korijena (iste koristi i AVX2 verzija u VirtualPipesAvx2.cpp, pa su rezultati bit-identični).
    inline constexpr std::uint32_t kInvCbrtMagic = 0x54A23000u; // početna procjena x^(-1/3) iz bitova float broja
    inline constexpr double kOneThird = 1.0 / 3.0;
    inline constexpr double kFourThirds = 4.0 / 3.0;

    // Recipročni kubni korijen r = x^(-1/3) za x > 0 (normalan float, tj. 1e-37 < x < 3e38), BEZ DIJELJENJA.
    //
    // Koristi se u Manningovom trenju (h^(7/3) = h³ · r²), koje se računa za svaku cijev u svakom koraku.
    // Ranija verzija (Halley) je imala dva dijeljenja po korijenu; dijeljenje je najsporija aritmetička operacija
    // (latencija ~14 ciklusa, a jedinica za dijeljenje radi samo jedno po jedno), pa je ograničavalo cijelu petlju.
    //
    //   1. procjena: bitovi float broja x podijeljeni sa 3 i oduzeti od "magične" konstante (isti trik kao
    //      poznati brzi 1/√x); relativna greška < 3,5 %.
    //   2. četiri Newtonove iteracije  r ← r · (4/3 − x·r³/3)  – samo množenja i oduzimanja; greška se
    //      kvadrira: 3·10⁻² → 2·10⁻³ → 2·10⁻⁵ → 5·10⁻¹⁰ → ~10⁻¹⁶.
    // Cjelobrojno dijeljenje sa 3 je tačno i u AVX2 verziji (množenje sa 0xAAAAAAAB i pomak), pa obje daju isti broj.
    inline double inverseCubeRootPositive(double x)
    {
        const std::uint32_t bits = std::bit_cast<std::uint32_t>(static_cast<float>(x));
        double r = static_cast<double>(std::bit_cast<float>(kInvCbrtMagic - bits / 3u));
        for (int k = 0; k < 4; ++k)
        {
            const double r3 = r * r * r;
            r = r * (kFourThirds - (x * r3) * kOneThird);
        }
        return r;
    }

    // Kubni korijen za x > 0:  ∛x = x · r²  (r = x^(-1/3)). Relativna greška < 1e-15 (test: < 1e-13).
    inline double cubeRootPositive(double x)
    {
        const double r = inverseCubeRootPositive(x);
        return x * (r * r);
    }

    // h^(7/3) = h² · ∛h – izraz iz Manningovog trenja. Ista formula (isti redoslijed operacija) je u AVX2 kodu.
    inline double powSevenThirds(double h)
    {
        return h * h * cubeRootPositive(h);
    }
}
