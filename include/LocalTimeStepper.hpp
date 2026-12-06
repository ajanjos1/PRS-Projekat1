#pragma once
// PROTOTIP: lokalni (blokovski) vremenski korak – "sub-cycling" s registrima protoka.
//
// Globalni CFL korak određuje najdublja bara na cijeloj mapi: bara od 40 m traži Δt ≈ 0,2 s, a ostatak mape
// (tanak sloj kišnice) bi mogao koristiti 10 s. Ovdje se mreža dijeli na blokove (npr. 16 × 16 ćelija) i svaki
// blok dobije nivo ℓ: korak bloka je Δt_b = 2^ℓ · δ, gdje je δ najmanji (globalni) korak. Superkorak traje
// Δ = 2^K · δ (K = najveći nivo): u 2^K podkoraka se u podkoraku n ažuriraju samo blokovi kod kojih je n djeljivo
// sa 2^ℓ. Susjedni blokovi se razlikuju najviše za jedan nivo (izravnavanje 2:1).
//
// Spoj cijevi j → i (pošiljalac j, primalac i), pošiljalac OVDJE oduzima izlaz f·Δt_j odmah u svom koraku:
//   • j grublji ili jednak i:  i u SVAKOM svom koraku dodaje f_j·Δt_i (j drži f konstantnim u svom koraku, a
//     koraci od i tačno popunjavaju korak od j), pa je ukupno dodano = f_j·Δt_j: tačno oduzeto = tačno dodano.
//   • j finiji od i (primalac grublji): i na početku koraka dodaje PREDVIĐANJE f_j·Δt_i, a pošiljalac upisuje
//     stvarne pakete f_j·Δt_j u REGISTAR; na početku sljedećeg koraka od i (ili na kraju superkoraka) primalac
//     dodaje korekciju (registar − predviđanje) – kao registri protoka kod AMR-a (Berger i Colella).
// Isto važi za sediment (koncentracija pošiljaoca × protok). Registre i predviđanja ima samo granica između
// blokova različitog nivoa; pišu ih samo vlasnik, u različitim fazama, pa nema utrka između niti.

#include "SimulationConfig.hpp"
#include "SimulationState.hpp"

#include <cstdint>
#include <vector>

namespace prs
{
    struct LocalStepResult
    {
        bool aborted = false;
        double duration = 0.0;   // Δ [s]: koliko je superkorak pomjerio vrijeme
        double finestStep = 0.0; // δ [s]
        int levels = 0;          // K: najveći nivo u superkoraku
        int subSteps = 0;        // 2^K
        std::int64_t cellUpdates = 0;
        int levelViolations = 0; // blokovi čiji je stvarni CFL korak na kraju koraka bio < pola korištenog

        double rainVolume = 0.0;
        double boundaryWaterOutflow = 0.0;
        double negativeDepthCorrection = 0.0;
        double sedimentBoundaryOutflow = 0.0;
        double sedimentNegativeCorrection = 0.0;
        double erodedVolume = 0.0;
        double depositedVolume = 0.0;
        double infiltratedVolume = 0.0;
        double evaporatedVolume = 0.0;
        double maxDepth = 0.0;
        double maxSpeed = 0.0;
        bool waterRemains = true;
    };

    class LocalTimeStepper
    {
    public:
        LocalTimeStepper(const SimulationConfig& config, SimulationState& state);

        // Jedan superkorak od trenutka `time`; `remaining` = vrijeme do kraja faze (kiše odnosno simulacije).
        LocalStepResult superstep(double time, double remaining);

        std::int64_t totalCellUpdates() const { return _cellUpdates; }

    private:
        void assignLevels(double delta, int levelCap);

        const SimulationConfig& _cfg;
        SimulationState& _s;

        int _block = 16;
        int _nbx = 0, _nby = 0;
        std::vector<int> _level;      // nivo bloka u tekućem superkoraku
        std::vector<double> _wave;    // najveća brzina širenja poremećaja u bloku (zadnje mjerenje) [m/s]
        std::vector<double> _blockDt; // CFL korak bloka iz _wave [s]
        double _lastDelta = 0.0;
        std::int64_t _cellUpdates = 0;

        // Registri stvarno poslanih paketa (vlasnik = pošiljalac): zapremina vode [m³] i sloj sedimenta [m] poslan
        // u smjeru L/R/T/B – pune se samo prema grubljem susjednom bloku.
        Grid2D<double> _rwL, _rwR, _rwT, _rwB;
        Grid2D<double> _rsL, _rsR, _rsT, _rsB;
        // Predviđanja koja je primalac već dodao (vlasnik = primalac), po strani s koje voda/sediment dolazi.
        Grid2D<double> _pwL, _pwR, _pwT, _pwB;
        Grid2D<double> _psL, _psR, _psT, _psB;
        Grid2D<double> _sedConc; // s / (l² · d1) u zadnjem koraku ćelije: sediment [m] po m³ vode
        // Po bloku i strani (L, R, T, B): susjedni blok je finiji / grublji od ovog (-> 4 · broj blokova).
        std::vector<unsigned char> _finer, _coarser;
    };
}
