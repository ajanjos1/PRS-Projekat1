// Četkica erozije (tools/terrain_picker.html): zapis maske (erosionMaskRle), učitavanje iz .kisa.json, preračun
// kad se slika smanji, i glavno pravilo – izvan obojenog dijela se teren ne snižava (globalni i lokalni korak).

#include "ErosionSimulation.hpp"
#include "TerrainMetadata.hpp"
#include "TestFramework.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

using namespace prs;
using namespace prs::test;

namespace
{
    std::string rainJson(int w, int h, const std::string& rle)
    {
        return "{ \"formatVersion\": 1, \"kind\": \"prs-rain\", \"width\": " + std::to_string(w) + ", \"height\": " +
               std::to_string(h) +
               ", \"rainMillimeters\": 50, \"rainHours\": 1, \"runoffHours\": 0, \"boundary\": \"closed\", "
               "\"cloudShape\": \"everywhere\"" +
               (rle.empty() ? std::string() : ", \"erosionMaskRle\": \"" + rle + "\"") + " }";
    }

    bool parseFails(const std::string& json)
    {
        try
        {
            parseRainSettings(json);
        }
        catch (const std::runtime_error&)
        {
            return true;
        }
        return false;
    }

    // Lijeva polovina mreže obojena četkicom.
    std::vector<std::uint8_t> leftHalf(int w, int h)
    {
        std::vector<std::uint8_t> m(static_cast<std::size_t>(w) * h, 0);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w / 2; ++x)
                m[static_cast<std::size_t>(y) * w + x] = 1;
        return m;
    }

    void checkNoLoweringOutsideMask(bool localStepping)
    {
        const int W = 64, H = 64;
        Heightmap map = mountainTerrain(W, H, 60.0, 10.0);
        SimulationConfig cfg;
        cfg.rainfall.totalMillimeters = 60.0;
        cfg.rainfall.durationHours = 1.0;
        cfg.runoffHours = 0.25;
        cfg.erosionMask = leftHalf(W, H);
        cfg.localStepping.enabled = localStepping;
        cfg.localStepping.blockSize = 8;
        ErosionSimulation sim(map, cfg);
        sim.run();
        const SimulationState& s = sim.state();
        CHECK(sim.statistics().allFinite);

        double maxLoweringOutside = 0.0, maxLoweringInside = 0.0;
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x)
            {
                const std::size_t i = static_cast<std::size_t>(y) * W + x;
                const double lowering = map.elevation[i] - s.terrain[i];
                if (cfg.erosionMask[i])
                    maxLoweringInside = std::max(maxLoweringInside, lowering);
                else
                    maxLoweringOutside = std::max(maxLoweringOutside, lowering);
            }
        CHECK_LE(maxLoweringOutside, 1e-12);   // izvan četkice teren nije snižen ni za mikrometar
        CHECK(maxLoweringInside > 1e-4);       // unutra erozija stvarno postoji
    }
}

PRS_TEST("ErosionMask", rle_zapis_i_citanje)
{
    const std::vector<std::uint8_t> mask = {0, 0, 1, 1, 1, 0, 1, 1, 0, 0, 0, 0};
    const std::string rle = encodeMaskRle(mask);
    CHECK(rle == "2 3 1 2 4");
    CHECK(decodeMaskRle(rle, 4, 3) == mask);
    const std::vector<std::uint8_t> startsPainted = {1, 1, 0};
    CHECK(encodeMaskRle(startsPainted) == "0 2 1");
    CHECK(decodeMaskRle("0 2 1", 3, 1) == startsPainted);
    bool threw = false;
    try { decodeMaskRle("2 3", 4, 3); } catch (const std::runtime_error&) { threw = true; }
    CHECK(threw); // zbir nizova ne odgovara slici
}

PRS_TEST("ErosionMask", maska_iz_kisa_jsona)
{
    const RainSettings r = parseRainSettings(rainJson(4, 3, "2 3 1 2 4"));
    CHECK(r.erosionMask.size() == 12u);
    CHECK(r.erosionMask[2] == 1 && r.erosionMask[5] == 0 && r.erosionMask[7] == 1);
    CHECK(parseRainSettings(rainJson(4, 3, "")).erosionMask.empty()); // bez četkice = erozija svuda
    CHECK(parseFails(rainJson(4, 3, "12")));         // ništa nije obojeno
    CHECK(parseFails(rainJson(4, 3, "2 3 1 2 5")));  // previše ćelija
    CHECK(parseFails(rainJson(4, 3, "2 x 1")));      // neispravan zapis
}

PRS_TEST("ErosionMask", preracun_kad_je_slika_smanjena)
{
    RainSettings r = parseRainSettings(rainJson(8, 4, encodeMaskRle(leftHalf(8, 4))));
    SimulationConfig cfg;
    CHECK(applyRainSettings(r, cfg, 4, 2).empty());
    CHECK(cfg.erosionMask == leftHalf(4, 2));
    CHECK(cfg.erosionMaskCells() == 4u);
}

PRS_TEST("ErosionMask", nema_snizenja_izvan_cetkice_globalni_korak)
{
    checkNoLoweringOutsideMask(false);
}

PRS_TEST("ErosionMask", nema_snizenja_izvan_cetkice_lokalni_korak)
{
    checkNoLoweringOutsideMask(true);
}
