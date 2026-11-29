// Prototip lokalnog vremenskog koraka (LocalTimeStepper): ispravnost, a ne ubrzanje.
//  - nivo 0 mora dati isti rezultat kao globalni korak,
//  - voda i materijal se čuvaju i kad blokovi imaju različite korake,
//  - korak se bira tako da superkorak tačno pogodi kraj kiše i kraj simulacije.

#include "ErosionSimulation.hpp"
#include "TestFramework.hpp"

#include <algorithm>
#include <cmath>

using namespace prs;
using namespace prs::test;

namespace
{
    SimulationConfig mountainConfig(bool local, int maxLevel)
    {
        SimulationConfig cfg;
        cfg.rainfall.totalMillimeters = 80.0;
        cfg.rainfall.durationHours = 0.5;
        cfg.runoffHours = 0.25;
        cfg.localStepping.enabled = local;
        cfg.localStepping.blockSize = 8;
        cfg.localStepping.maxLevel = maxLevel;
        return cfg;
    }

    double maxAbsDifference(const Grid2D<double>& a, const Grid2D<double>& b)
    {
        double m = 0.0;
        for (std::size_t i = 0; i < a.size(); ++i)
            m = std::max(m, std::abs(a[i] - b[i]));
        return m;
    }
}

PRS_TEST("LocalStepping", nivo_nula_daje_isti_rezultat_kao_globalni_korak)
{
    Heightmap map = mountainTerrain(64, 64, 60.0, 10.0);
    ErosionSimulation global(map, mountainConfig(false, 0));
    global.run();
    ErosionSimulation local(map, mountainConfig(true, 0));
    local.run();
    const double dTerrain = maxAbsDifference(global.state().terrain, local.state().terrain);
    note("koraka " + std::to_string(global.statistics().steps) + " / " + std::to_string(local.statistics().steps) +
         ", najveća razlika terena " + fmt(dTerrain, 3) + " m");
    CHECK(local.statistics().localTimeStepping);
    // Račun je isti do zaokruživanja (ulaz u ćeliju je zbir f·Δt umjesto Δt/l² · zbir f), a CFL korak taj
    // šum može pomjeriti za 1–2 koraka; zato se ne traži bitna jednakost.
    const double stepDiff = std::abs(static_cast<double>(global.statistics().steps - local.statistics().steps));
    CHECK_LE(stepDiff, 0.005 * static_cast<double>(global.statistics().steps));
    CHECK_LE(dTerrain, 1e-5);
    CHECK_LE(std::abs(local.statistics().waterBalanceRelativeError()), 1e-9);
}

PRS_TEST("LocalStepping", blokovi_razlicitog_koraka_cuvaju_vodu_i_materijal)
{
    Heightmap map = mountainTerrain(64, 64, 60.0, 10.0);
    ErosionSimulation sim(map, mountainConfig(true, 6));
    sim.run();
    const SimulationStatistics& st = sim.statistics();
    note("superkoraka " + std::to_string(st.steps) + ", podkoraka " + std::to_string(st.localSubSteps) +
         ", ažuriranja ćelija " + std::to_string(st.cellUpdates) + ", greška bilansa vode " +
         fmt(st.waterBalanceRelativeError(), 3) + ", materijala " + fmt(st.materialBalanceRelativeError(), 3));
    CHECK(!st.aborted);
    CHECK(st.allFinite);
    CHECK(st.minWaterDepth >= 0.0);
    CHECK(st.minSediment >= 0.0);
    CHECK_LE(std::abs(st.waterBalanceRelativeError()), 1e-9);
    CHECK_LE(std::abs(st.materialBalanceRelativeError()), 1e-9);
    CHECK(st.localSubSteps > st.steps); // bar neki superkorak je imao više nivoa
    CHECK_NEAR(sim.time(), sim.config().totalSeconds(), 1e-9);
}

PRS_TEST("LocalStepping", otvoreni_rub_i_gubici_se_biljeze_u_bilansu)
{
    Heightmap map = slopeTerrain(48, 32, 12.0, 10.0, 0.05);
    SimulationConfig cfg = mountainConfig(true, 4);
    cfg.flow.boundary = BoundaryCondition::Open;
    cfg.flow.infiltrationMillimetersPerHour = 5.0;
    cfg.flow.evaporationMillimetersPerHour = 2.0;
    ErosionSimulation sim(map, cfg);
    sim.run();
    const SimulationStatistics& st = sim.statistics();
    note("izlaz kroz rub " + fmt(st.boundaryWaterOutflow) + " m3, infiltracija " + fmt(st.infiltratedVolume) +
         " m3, greška bilansa vode " + fmt(st.waterBalanceRelativeError(), 3));
    CHECK(!st.aborted);
    CHECK(st.boundaryWaterOutflow > 0.0);
    CHECK(st.infiltratedVolume > 0.0);
    CHECK_LE(std::abs(st.waterBalanceRelativeError()), 1e-9);
    CHECK_LE(std::abs(st.materialBalanceRelativeError()), 1e-9);
}

PRS_TEST("LocalStepping", neispravni_parametri_lokalnog_koraka_se_odbijaju)
{
    SimulationConfig cfg;
    cfg.localStepping.enabled = true;
    CHECK(cfg.validate().empty());
    cfg.localStepping.blockSize = 2;
    CHECK(!cfg.validate().empty());
    cfg.localStepping.blockSize = 16;
    cfg.localStepping.maxLevel = 40;
    CHECK(!cfg.validate().empty());
}
