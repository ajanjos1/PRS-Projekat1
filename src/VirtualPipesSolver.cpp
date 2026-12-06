#include "VirtualPipesSolver.hpp"

#include "MathUtils.hpp"

#if PRS_PROFIL_NITI
#include "ThreadProfile.hpp"
#include <omp.h>
#endif

#include "VirtualPipesKernels.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#if defined(PRS_HAS_AVX2_KERNELS)
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

// `omp simd` je samo savjet kompajleru da vektorizuje petlju (rezultat je isti). MSVC ga prihvata tek uz
// /openmp:experimental, a taj prekidač isključuje /openmp:llvm koji treba za reduction(max : ...), pa se na MSVC-u
// izostavlja. Zato unutrašnje petlje imaju i ručnu AVX2 verziju (VirtualPipesAvx2.cpp), koja radi na svim
// kompajlerima; `omp simd` ostaje za skalarnu verziju na GCC-u i Clangu (npr. ARM/NEON).
#if defined(_OPENMP) && !defined(_MSC_VER)
#define PRS_OMP_SIMD _Pragma("omp simd")
#else
#define PRS_OMP_SIMD
#endif

namespace prs
{
    namespace kernels
    {
        namespace
        {
            // Ima li procesor AVX2 i čuva li operativni sistem YMM registre (bit OSXSAVE + XGETBV).
            bool cpuHasAvx2()
            {
#if defined(PRS_HAS_AVX2_KERNELS)
#if defined(_MSC_VER)
                int r[4] = {};
                __cpuid(r, 0);
                if (r[0] < 7)
                    return false;
                __cpuid(r, 1);
                const bool osxsave = (r[2] & (1 << 27)) != 0, avx = (r[2] & (1 << 28)) != 0;
                if (!osxsave || !avx || (_xgetbv(0) & 0x6) != 0x6)
                    return false;
                __cpuidex(r, 7, 0);
                return (r[1] & (1 << 5)) != 0;
#else
                __builtin_cpu_init();
                return __builtin_cpu_supports("avx2");
#endif
#else
                return false;
#endif
            }
        }

        bool simdEnabled()
        {
            static const bool enabled = [] {
                // PRS_SIMD=0: samo skalarni kod (za mjerenje ubrzanja). MSVC traži _dupenv_s umjesto getenv.
#if defined(_MSC_VER)
                char* env = nullptr;
                std::size_t len = 0;
                _dupenv_s(&env, &len, "PRS_SIMD");
                const bool off = env && std::strcmp(env, "0") == 0;
                std::free(env);
#else
                const char* env = std::getenv("PRS_SIMD");
                const bool off = env && std::strcmp(env, "0") == 0;
#endif
                return cpuHasAvx2() && !off;
            }();
            return enabled;
        }
    }

    VirtualPipesSolver::VirtualPipesSolver(const WaterFlowParameters& parameters) : _p(parameters) {}

    double VirtualPipesSolver::addRain(SimulationState& s, double depthMeters) const
    {
        if (depthMeters <= 0.0)
            return 0.0;
        double* d = s.water.data();
        const std::ptrdiff_t n = static_cast<std::ptrdiff_t>(s.cellCount());
        if (s.rainMask.empty())
        {
#pragma omp parallel for schedule(static) if (s.cellCount() >= kMinCelijaZaParalelizaciju)
            for (std::ptrdiff_t i = 0; i < n; ++i)
                d[i] += depthMeters;
        }
        else
        {
            // Bez grananja: maska je 0 ili 1, pa je depth * 1 = depth i d + 0 = d (bit-tačno).
            const std::uint8_t* m = s.rainMask.data();
#pragma omp parallel for schedule(static) if (s.cellCount() >= kMinCelijaZaParalelizaciju)
            for (std::ptrdiff_t i = 0; i < n; ++i)
                d[i] += depthMeters * static_cast<double>(m[i]);
        }
        return depthMeters * s.cellArea() * static_cast<double>(s.rainCells);
    }

    double VirtualPipesSolver::pipeOutflow(double fOld, double terrainHere, double surfaceHere,
                                           double terrainNeighbor, double surfaceNeighbor, double gravityDt,
                                           double frictionCoefficient, double minDepth, double depthCap)
    {
        const double surfaceDifference = surfaceHere - surfaceNeighbor; // Δη
        if (fOld <= 0.0 && surfaceDifference <= 0.0)
            return 0.0; // nema toka i nema pada prema susjedu -> protok ostaje 0

        // Dubina toka na granici ćelija: voda iznad višeg od dva dna, do više od dvije vodene površine.
        const double flowDepth = std::max(surfaceHere, surfaceNeighbor) - std::max(terrainHere, terrainNeighbor);
        if (flowDepth <= minDepth)
            return 0.0;

        // Ubrzanje zbog razlike hidrostatičkog pritiska:  Δf = Δt · g · (l · h_f) · Δη / l
        double f = fOld + gravityDt * std::min(flowDepth, depthCap) * surfaceDifference;
        if (f <= 0.0)
            return 0.0; // cijev vodi samo VAN ćelije (izlazni protok nije negativan)

        // Manningovo trenje, poluimplicitno (stabilno i za vrlo plitku vodu):
        // dijeli se sa 1 + Δt g n² |f| / (l h_f^(7/3)); frictionCoefficient = Δt g n² / l.
        // (Imenilac je > 0, pa ne mijenja znak; za fOld = 0 jednak je 1.)
        if (frictionCoefficient > 0.0 && fOld > 0.0)
        {
            const double h73 = powSevenThirds(flowDepth); // h^(7/3)
            // Algebarski isto kao  f /= 1 + c·fOld/h73, ali s JEDNIM dijeljenjem umjesto dva:
            //     f / (1 + c·fOld/h73)  =  f·h73 / (h73 + c·fOld)        (h73 > 0)
            f = f * h73 / (h73 + frictionCoefficient * fOld);
        }
        return f;
    }

    namespace
    {
        // Koliko uzastopnih ćelija čini blok kod preskakanja suhih dijelova mreže.
        // 64 × 8 B = 512 B, dakle provjera je nekoliko keš linija, a ušteda je cijeli blok računa.
        constexpr int kBlokCelija = 64;

        // Prekidač za mjerenje: -DPRS_PRESKOCI_SUHE=0 isključuje preskakanje suhih blokova.
#ifndef PRS_PRESKOCI_SUHE
#define PRS_PRESKOCI_SUHE 1
#endif

        // Ista formula kao VirtualPipesSolver::pipeOutflow, ali BEZ GRANANJA: umjesto tri ranija izlaza
        // (return 0.0) računa se sve, pa se na kraju bira vrijednost ili nula. Tako petlja nema skokova i
        // kompajler je može vektorizovati (NEON obrađuje dva double broja odjednom).
        //
        // Cijena: za cijevi koje bi "ispale" računa se i ono što se u originalu preskakalo. Isplati se jer
        // je nakon kiše većina ćelija mokra, pa je takvih cijevi malo.
        //
        // Jedina pažnja: kubni korijen traži pozitivan broj, pa se dubina toka prvo ograniči odozdo na
        // minDepth (> 0). Tamo gdje je dubina manja od toga rezultat se ionako odbacuje izborom na kraju.
        inline double pipeOutflowBezGrananja(double fOld, double bHere, double etaHere, double bNb, double etaNb,
                                             double gravityDt, double frictionCoefficient, double minDepth,
                                             double depthCap)
        {
            const double dEta = etaHere - etaNb;                                        // Δη
            const double h = std::max(etaHere, etaNb) - std::max(bHere, bNb);           // dubina toka
            const double hs = std::max(h, minDepth);                                    // sigurna za kubni korijen
            const double h73 = powSevenThirds(hs);                          // h^(7/3)

            const double f0 = fOld + gravityDt * std::min(h, depthCap) * dEta;
            const double fTrenje = f0 * h73 / (h73 + frictionCoefficient * fOld);       // jedno dijeljenje
            const double f = (frictionCoefficient > 0.0 && fOld > 0.0) ? fTrenje : f0;

            // Uslovi iz originala: (a) ima toka ili pada, (b) dubina veća od praga, (c) protok pozitivan.
            const bool vrijedi = (fOld > 0.0 || dEta > 0.0) && (h > minDepth) && (f0 > 0.0);
            return vrijedi ? f : 0.0;
        }
    }

    void VirtualPipesSolver::computeOutflowFlux(SimulationState& s, double dt) const
    {
        const int W = s.width;
        const int H = s.height;
        const double area = s.cellArea();
        const double gravityDt = _p.gravity * dt;
        const double friction = gravityDt * _p.manningN * _p.manningN / s.cellSize;
        const double minDepth = _p.pipeMinDepth;
        const double depthCap = (_p.waveDepthCapMeters > 0.0) ? _p.waveDepthCapMeters : std::numeric_limits<double>::infinity();
        const bool open = _p.boundary == BoundaryCondition::Open;

        const double* b = s.terrain.data();
        const double* d = s.water.data();
        double* d1 = s.waterBeforeFlow.data();
        double* fL = s.fluxLeft.data();
        double* fR = s.fluxRight.data();
        double* fT = s.fluxTop.data();
        double* fB = s.fluxBottom.data();
        const bool simd = kernels::simdEnabled();
        const kernels::FluxArgs fluxArgs{b, d, d1, fL, fR, fT, fB, static_cast<std::ptrdiff_t>(W), gravityDt, friction,
                                         minDepth, depthCap, dt, area};

        // Susjed izvan mreže kod otvorenog ruba: isto dno kao ćelija, bez vode (slobodan izliv).
        // Kod zatvorenog ruba cijev ne postoji (zid) -> protok 0.
        auto boundaryPipe = [&](double fOld, double bi, double etai) {
            return open ? pipeOutflow(fOld, bi, etai, bi, bi, gravityDt, friction, minDepth, depthCap) : 0.0;
        };

        // Jedna ćelija SA provjerama ruba. Poslije razdvajanja petlje poziva se samo za ćelije na rubu
        // mreže; na 736 × 736 to je 2940 od 541 696 ćelija, dakle 0,5 %.
        auto celijaNaRubu = [&](int x, int y) {
            {
                const std::size_t i = s.water.index(x, y);
                const double di = d[i];
                d1[i] = di;
                if (di <= 0.0)
                {
                    fL[i] = fR[i] = fT[i] = fB[i] = 0.0; // suha ćelija nema šta poslati
                    return;
                }
                const double bi = b[i];
                const double etai = bi + di; // visina vodene površine η = b + d

                const double left = (x > 0)
                    ? pipeOutflow(fL[i], bi, etai, b[i - 1], b[i - 1] + d[i - 1], gravityDt, friction, minDepth, depthCap)
                    : boundaryPipe(fL[i], bi, etai);
                const double right = (x < W - 1)
                    ? pipeOutflow(fR[i], bi, etai, b[i + 1], b[i + 1] + d[i + 1], gravityDt, friction, minDepth, depthCap)
                    : boundaryPipe(fR[i], bi, etai);
                const double top = (y > 0)
                    ? pipeOutflow(fT[i], bi, etai, b[i - W], b[i - W] + d[i - W], gravityDt, friction, minDepth, depthCap)
                    : boundaryPipe(fT[i], bi, etai);
                const double bottom = (y < H - 1)
                    ? pipeOutflow(fB[i], bi, etai, b[i + W], b[i + W] + d[i + W], gravityDt, friction, minDepth, depthCap)
                    : boundaryPipe(fB[i], bi, etai);

                // Mei 2007, jed. 4: odljev u koraku ne smije biti veći od vode u ćeliji.
                const double outVolume = (left + right + top + bottom) * dt;
                const double waterVolume = di * area;
                const double k = (outVolume > waterVolume) ? waterVolume / outVolume : 1.0;

                fL[i] = left * k;
                fR[i] = right * k;
                fT[i] = top * k;
                fB[i] = bottom * k;
            }
        };

        // Redoslijed obilaska ne utiče na rezultat: u ovoj fazi svaka ćelija piše SAMO svoje protoke i d1,
        // a od susjeda čita b i d, koji se ovdje ne mijenjaju.
        if (W < 3 || H < 3) // preuska mreža nema unutrašnjost
        {
            for (int y = 0; y < H; ++y)
                for (int x = 0; x < W; ++x)
                    celijaNaRubu(x, y);
            return;
        }

        for (int x = 0; x < W; ++x) // gornji i donji red
        {
            celijaNaRubu(x, 0);
            celijaNaRubu(x, H - 1);
        }

        // Red po red nezavisno: ćelija piše samo svoje protoke, a od susjeda čita b i d koji se ne mijenjaju.
        // Petlja je pisana razdvojeno (`parallel` + `for`) jer je to isto kao `parallel for`, a omogućava
        // da se u mjernom buildu (-DPRS_PROFIL_NITI=1) zabilježi kada je koja nit završila svoj dio.
#pragma omp parallel if (s.cellCount() >= kMinCelijaZaParalelizaciju)
        {
#if PRS_PROFIL_NITI
            const double tPocetak = omp_get_wtime();
#pragma omp for schedule(guided) nowait
#else
#pragma omp for schedule(guided)
#endif
        for (int y = 1; y < H - 1; ++y)
        {
            celijaNaRubu(0, y);     // lijeva kolona
            celijaNaRubu(W - 1, y); // desna kolona

            // UNUTRAŠNJOST: susjedi i-1, i+1, i-W, i+W uvijek postoje, pa otpadaju četiri provjere
            // ruba po ćeliji (x > 0, x < W-1, y > 0, y < H-1). Ostaje samo provjera suhe ćelije.
            const std::size_t red = static_cast<std::size_t>(y) * static_cast<std::size_t>(W);

            // PRESKAKANJE SUHIH BLOKOVA (ideja: Khrapov i Khoperskov 2020, tamo nad blokovima mreže).
            // Ćelija bez vode ne može ništa poslati, pa su sve njene četiri cijevi nula. Ako u cijelom
            // bloku nema vode, preskače se sav račun i samo se upišu nule. Provjera ima rani izlaz, pa
            // na mokrom bloku staje već na prvoj ćeliji s vodom.
            for (int x0 = 1; x0 < W - 1; x0 += kBlokCelija)
            {
                const int x1 = std::min(x0 + kBlokCelija, W - 1);
                bool imaVode = true;
#if PRS_PRESKOCI_SUHE
                imaVode = false;
                for (int x = x0; x < x1 && !imaVode; ++x)
                    imaVode = d[red + static_cast<std::size_t>(x)] > 0.0;
#endif
                if (!imaVode)
                {
                    for (int x = x0; x < x1; ++x)
                    {
                        const std::size_t i = red + static_cast<std::size_t>(x);
                        d1[i] = d[i]; // = 0
                        fL[i] = fR[i] = fT[i] = fB[i] = 0.0;
                    }
                    continue;
                }
                // AVX2: 4 ćelije odjednom; vraća prvu ćeliju koju nije obradila (ostatak bloka < 4 ćelije).
                int xs = x0;
                if (simd)
                    xs = static_cast<int>(kernels::fluxInteriorAvx2(fluxArgs, red + static_cast<std::size_t>(x0),
                                                                    red + static_cast<std::size_t>(x1)) - red);
            PRS_OMP_SIMD
            for (int x = xs; x < x1; ++x)
            {
                const std::size_t i = red + static_cast<std::size_t>(x);
                const double di = d[i];
                d1[i] = di;
                const double bi = b[i];
                const double etai = bi + di;

                const double left = pipeOutflowBezGrananja(fL[i], bi, etai, b[i - 1], b[i - 1] + d[i - 1],
                                                           gravityDt, friction, minDepth, depthCap);
                const double right = pipeOutflowBezGrananja(fR[i], bi, etai, b[i + 1], b[i + 1] + d[i + 1],
                                                            gravityDt, friction, minDepth, depthCap);
                const double top = pipeOutflowBezGrananja(fT[i], bi, etai, b[i - W], b[i - W] + d[i - W],
                                                          gravityDt, friction, minDepth, depthCap);
                const double bottom = pipeOutflowBezGrananja(fB[i], bi, etai, b[i + W], b[i + W] + d[i + W],
                                                             gravityDt, friction, minDepth, depthCap);

                const double outVolume = (left + right + top + bottom) * dt;
                const double waterVolume = di * area;
                const double k = (outVolume > waterVolume) ? waterVolume / outVolume : 1.0;

                // Suha ćelija nema šta poslati: umjesto `continue` (koji bi spriječio vektorizaciju)
                // bira se nula. Rezultat je isti kao u originalu.
                const bool mokra = di > 0.0;
                fL[i] = mokra ? left * k : 0.0;
                fR[i] = mokra ? right * k : 0.0;
                fT[i] = mokra ? top * k : 0.0;
                fB[i] = mokra ? bottom * k : 0.0;
            }
            }
        }
#if PRS_PROFIL_NITI
            // Vrijeme PRIJE barijere: ovdje je nit gotova sa svojim redovima, ali ostale možda nisu.
            profil::zabiljezi(omp_get_thread_num(), tPocetak, omp_get_wtime());
#pragma omp barrier
#endif
        }
    }

    WaterStepStats VirtualPipesSolver::updateWaterAndVelocity(SimulationState& s, double dt) const
    {
        const int W = s.width;
        const int H = s.height;
        const double l = s.cellSize;
        const double area = s.cellArea();
        const double dtOverArea = dt / area;
        const double g = _p.gravity;
        const double minDepth = _p.velocityMinDepth;
        // (Fr_max · √(g d))² = Fr_max² · g · d; ovdje je množilac uz d (0 = bez ograničenja).
        const double froudeLimit2 = _p.maxFroudeNumber * _p.maxFroudeNumber * g;
        const double waveDepthCap = (_p.waveDepthCapMeters > 0.0) ? _p.waveDepthCapMeters : std::numeric_limits<double>::infinity();

        const double* d1 = s.waterBeforeFlow.data();
        const double* fL = s.fluxLeft.data();
        const double* fR = s.fluxRight.data();
        const double* fT = s.fluxTop.data();
        const double* fB = s.fluxBottom.data();
        double* d = s.water.data();
        double* u = s.velocityX.data();
        double* v = s.velocityY.data();
        double* dMax = s.maxWaterDepth.data();

        WaterStepStats st;
        double boundaryOut = 0.0; // [m³/s], pomnoži se sa dt na kraju
        // Lokalne promjenjive za redukcije (OpenMP ne dozvoljava redukciju po članu strukture).
        double negCorrection = 0.0, maxWave = 0.0, maxSpeed2 = 0.0, maxDepth = 0.0;
        const bool simd = kernels::simdEnabled();
        const kernels::WaterArgs waterArgs{d1, fL, fR, fT, fB, d, u, v, dMax, static_cast<std::ptrdiff_t>(W), dtOverArea,
                                           area, l, minDepth, froudeLimit2, g, waveDepthCap};

#pragma omp parallel for schedule(guided) if (s.cellCount() >= kMinCelijaZaParalelizaciju) \
    reduction(+ : boundaryOut, negCorrection) reduction(max : maxWave, maxSpeed2, maxDepth)
        for (int y = 0; y < H; ++y)
        {
            // Jedna ćelija, skalarno, s provjerama ruba. Lambda je NAMJERNO unutar petlje: tako hvata privatne
            // (po niti) kopije redukcijskih promjenjivih, a ne zajedničke.
            const auto cell = [&](int x) {
                const std::size_t i = s.water.index(x, y);
                const double outL = fL[i], outR = fR[i], outT = fT[i], outB = fB[i];
                // Ulaz = ono što susjedi šalju PREMA ovoj ćeliji.
                const double inL = (x > 0) ? fR[i - 1] : 0.0;     // lijevi susjed šalje udesno
                const double inR = (x < W - 1) ? fL[i + 1] : 0.0; // desni susjed šalje ulijevo
                const double inT = (y > 0) ? fB[i - W] : 0.0;     // gornji susjed šalje nadolje
                const double inB = (y < H - 1) ? fT[i + W] : 0.0; // donji susjed šalje nagore

                // Protok kroz rubne cijevi napušta mrežu (kod zatvorenog ruba je uvijek 0).
                if (x == 0) boundaryOut += outL;
                if (x == W - 1) boundaryOut += outR;
                if (y == 0) boundaryOut += outT;
                if (y == H - 1) boundaryOut += outB;

                const double before = d1[i];
                double after = before + dtOverArea * ((inL + inR + inT + inB) - (outL + outR + outT + outB));
                if (after < 0.0)
                {
                    negCorrection += -after * area;
                    after = 0.0;
                }
                d[i] = after;
                if (after > dMax[i])
                    dMax[i] = after;

                // Brzina iz neto protoka kroz ćeliju i srednje dubine u koraku.
                const double meanDepth = 0.5 * (before + after);
                double ui = 0.0, vi = 0.0;
                if (meanDepth > minDepth)
                {
                    const double inv = 1.0 / (l * meanDepth);
                    ui = 0.5 * ((inL - outL) + (outR - inR)) * inv;
                    vi = 0.5 * ((inT - outT) + (outB - inB)) * inv;
                }
                if (froudeLimit2 > 0.0)
                {
                    // Ograničenje brzine (vidi SimulationConfig::maxFroudeNumber). Dubina = veća od dubine
                    // prije i poslije koraka, jer ćelija koja se u koraku isprazni ima dubinu 0 "poslije".
                    const double sp2 = ui * ui + vi * vi;
                    const double lim2 = froudeLimit2 * std::max(before, after);
                    if (sp2 > lim2)
                    {
                        const double k = std::sqrt(lim2 / sp2);
                        ui *= k;
                        vi *= k;
                    }
                }
                u[i] = ui;
                v[i] = vi;

                // Brzina širenja poremećaja za CFL uslov: gravitacioni talas √(g d) i advekcija |u|.
                // Faktor 2: u Mei modelu svaka ćelija ima VLASTITU izlaznu cijev prema susjedu, pa kad su obje
                // cijevi između dvije ćelije aktivne, neto protok se mijenja dvostruko brže nego u standardnoj
                // šemi. Von Neumannova analiza (2D, "šahovski" mod) tada daje Δt ≤ l / (2 √(g d)) umjesto
                // l / √(2 g d); bez ovog faktora duboke bare (d > ~1 m) počnu numerički oscilovati.
                // Dubina je ograničena na waveDepthCapMeters, isto kao h u ubrzanju cijevi (computeOutflowFlux).
                const double wave = 2.0 * std::sqrt(g * std::min(after, waveDepthCap)) + std::max(std::abs(ui), std::abs(vi));
                maxWave = std::max(maxWave, wave);
                maxSpeed2 = std::max(maxSpeed2, ui * ui + vi * vi); // kvadrat; korijen na kraju
                maxDepth = std::max(maxDepth, after);
            };

            if (!simd || y == 0 || y == H - 1 || W < 3)
            {
                for (int x = 0; x < W; ++x)
                    cell(x);
                continue;
            }
            // Unutrašnji red: rubne kolone skalarno, sredina AVX2 (4 ćelije odjednom), ostatak (< 4) skalarno.
            cell(0);
            const std::size_t red = s.water.index(0, y);
            kernels::WaterAccum acc{0.0, maxWave, maxSpeed2, maxDepth};
            const int xs = static_cast<int>(kernels::waterInteriorAvx2(waterArgs, red + 1, red + static_cast<std::size_t>(W - 1), acc) - red);
            negCorrection += acc.negCorrection;
            maxWave = acc.maxWave;
            maxSpeed2 = acc.maxSpeed2;
            maxDepth = acc.maxDepth;
            for (int x = xs; x < W; ++x)
                cell(x);
        }
        st.negativeDepthCorrection = negCorrection;
        st.maxWaveSpeed = maxWave;
        st.maxSpeed = std::sqrt(maxSpeed2);
        st.maxDepth = maxDepth;
        st.boundaryOutflowVolume = boundaryOut * dt;
        return st;
    }

    LossStepStats VirtualPipesSolver::applyLosses(SimulationState& s, double dt) const
    {
        LossStepStats st;
        const double toMetersPerSecond = 1.0e-3 / 3600.0;
        const double infRate = _p.infiltrationMillimetersPerHour * toMetersPerSecond;
        const double evapRate = _p.evaporationMillimetersPerHour * toMetersPerSecond;
        const double totalRate = infRate + evapRate;
        if (totalRate <= 0.0)
            return st;

        const double potential = totalRate * dt; // [m] koliko bi se izgubilo da ima dovoljno vode
        const double infShare = infRate / totalRate;
        const double area = s.cellArea();
        double removed = 0.0;
        double remaining = 0.0;
        double* d = s.water.data();
        const std::ptrdiff_t n = static_cast<std::ptrdiff_t>(s.cellCount());
        // Svaka ćelija gubi samo svoju vodu (nezavisno); zbir i maksimum se skupljaju redukcijom.
#pragma omp parallel for schedule(static) if (s.cellCount() >= kMinCelijaZaParalelizaciju) \
    reduction(+ : removed) reduction(max : remaining)
        for (std::ptrdiff_t i = 0; i < n; ++i)
        {
            const double loss = std::min(d[i], potential);
            d[i] -= loss;
            removed += loss;
            remaining = std::max(remaining, d[i]);
        }
        st.waterRemains = remaining > 0.0;
        st.infiltratedVolume = removed * area * infShare;
        st.evaporatedVolume = removed * area * (1.0 - infShare);
        return st;
    }

    double VirtualPipesSolver::stableTimeStep(double maxWaveSpeed, double cellSize) const
    {
        if (!(maxWaveSpeed > 0.0))
            return _p.maxTimeStepSeconds;
        return std::min(_p.maxTimeStepSeconds, _p.courantNumber * cellSize / maxWaveSpeed);
    }
}
