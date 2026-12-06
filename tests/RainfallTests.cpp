// Padavine i korisnički unos (AC2, spec. poglavlje 6): jedinice, intenzitet, raspodjela po koracima, validacija.

#include "ConsoleInput.hpp"
#include "ErosionSimulation.hpp"
#include "Rainfall.hpp"
#include "TerrainMetadata.hpp"
#include "TestFramework.hpp"

#include <cmath>
#include <limits>
#include <sstream>

using namespace prs;
using namespace prs::test;

PRS_TEST("Rainfall", jedinice_i_intenzitet)
{
    RainfallEvent r;
    r.totalMillimeters = 100.0; // 100 L/m²
    r.durationHours = 5.0;
    CHECK_NEAR(r.totalMeters(), 0.1, 1e-15);                          // 1 L/m² = 1 mm = 0.001 m
    CHECK_NEAR(r.durationSeconds(), 18000.0, 0.0);                    // 5 h = 18000 s
    CHECK_NEAR(r.intensityMillimetersPerHour(), 20.0, 1e-12);         // 100 / 5 = 20 mm/h
    CHECK_NEAR(r.intensityMetersPerSecond(), 0.02 / 3600.0, 1e-18);   // 20 mm/h u m/s

    RainfallEvent one;
    one.totalMillimeters = 1.0;
    one.durationHours = 1.0;
    CHECK_NEAR(one.totalMeters(), 0.001, 1e-18);
}

PRS_TEST("Rainfall", kisa_se_dodaje_samo_u_trajanju)
{
    RainfallEvent r;
    r.totalMillimeters = 100.0;
    r.durationHours = 5.0;
    const double rate = r.intensityMetersPerSecond();
    CHECK_NEAR(r.depthAddedBetween(0.0, 3600.0), 0.02, 1e-15);            // prvi sat: 20 mm
    CHECK_NEAR(r.depthAddedBetween(17000.0, 19000.0), 1000.0 * rate, 1e-15); // samo dio prije kraja kiše
    CHECK(r.depthAddedBetween(18000.0, 20000.0) == 0.0);                  // poslije kiše: ništa
    CHECK(r.depthAddedBetween(-100.0, 0.0) == 0.0);                       // prije početka: ništa
    CHECK(r.depthAddedBetween(10.0, 10.0) == 0.0);                        // prazan interval

    // Zbir po proizvoljnoj (neuniformnoj) podjeli vremena mora biti tačno ukupna količina, a NE
    // "ukupno u svakom koraku" niti "ukupno svakog sata".
    double t = 0.0, sum = 0.0;
    int steps = 0;
    while (t < 20000.0)
    {
        const double dt = 0.37 + 3.1 * ((steps * 7919) % 13) / 13.0;
        sum += r.depthAddedBetween(t, t + dt);
        t += dt;
        ++steps;
    }
    CHECK_NEAR(sum, 0.1, 1e-12);
    note("zbir po " + std::to_string(steps) + " neuniformnih koraka = " + fmt(sum * 1000.0, 15) + " mm (ocekivano 100)");
}

PRS_TEST("Rainfall", validacija_unosa)
{
    CHECK(!validateRainfallInput(100.0, 5.0).has_value());
    CHECK(!validateRainfallInput(0.0, 5.0).has_value());     // 0 L/m² je dozvoljeno (test 1)
    CHECK(!validateRainfallInput(12.75, 0.5).has_value());   // decimalne vrijednosti
    CHECK(validateRainfallInput(-1.0, 5.0).has_value());     // negativna kiša
    CHECK(validateRainfallInput(100.0, 0.0).has_value());    // trajanje 0 -> dijeljenje nulom
    CHECK(validateRainfallInput(100.0, -2.0).has_value());   // negativno trajanje
    CHECK(validateRainfallInput(std::numeric_limits<double>::quiet_NaN(), 1.0).has_value());
    CHECK(validateRainfallInput(100.0, std::numeric_limits<double>::infinity()).has_value());
    CHECK(validateRainfallInput(std::numeric_limits<double>::infinity(), 1.0).has_value());
}

PRS_TEST("Rainfall", parsiranje_brojeva)
{
    using console::parseNumber;
    CHECK(parseNumber("100") == 100.0);
    CHECK(parseNumber("12.5") == 12.5);
    CHECK(parseNumber("12,5") == 12.5); // decimalni zarez
    CHECK(parseNumber("  7  ") == 7.0);
    CHECK(parseNumber("+3") == 3.0);
    CHECK(parseNumber("-2.5") == -2.5);
    CHECK(parseNumber("1e2") == 100.0);
    CHECK(!parseNumber("").has_value());
    CHECK(!parseNumber("abc").has_value());
    CHECK(!parseNumber("12abc").has_value());
    CHECK(!parseNumber("1.2.3").has_value());
    CHECK(!parseNumber("nan").has_value());
    CHECK(!parseNumber("inf").has_value());
    CHECK(!parseNumber("1e400").has_value()); // izvan opsega double
}

PRS_TEST("Rainfall", neispravan_unos_ne_rusi_program)
{
    // Simulirani korisnik: tekst, negativna vrijednost, pa ispravna. Program ponavlja pitanje.
    std::istringstream in("abc\n-5\n\n100\n");
    std::ostringstream out;
    console::Prompter ask(in, out);
    const auto value = ask.askNumber("Total rainfall (L/m2)", std::nullopt, [](double v) {
        return validateRainfallInput(v, 1.0);
    });
    CHECK(value.has_value() && *value == 100.0);
    CHECK(out.str().find("nije ispravan broj") != std::string::npos);
    CHECK(out.str().find("negativna") != std::string::npos);

    // Prazan unos -> podrazumijevana vrijednost; kraj ulaza (EOF) -> nullopt, bez izuzetka.
    std::istringstream in2("\n");
    console::Prompter ask2(in2, out);
    CHECK(ask2.askNumber("Cell size", 10.0) == 10.0);
    CHECK(!ask2.askNumber("Cell size", 10.0).has_value());

    std::istringstream in3("x\nY\n");
    console::Prompter ask3(in3, out);
    CHECK(ask3.askYesNo("Start?", std::nullopt) == true);
    CHECK(console::stripQuotes("\"C:\\Maps\\a b.png\"") == "C:\\Maps\\a b.png");
}

PRS_TEST("Rainfall", simulacija_dodaje_tacnu_kolicinu)
{
    // Ravan teren, zatvoreni rubovi: nakon pola trajanja kiše na terenu je tačno pola padavina.
    Heightmap map = flatTerrain(20, 12, 50.0);
    SimulationConfig cfg;
    cfg.rainfall.totalMillimeters = 100.0;
    cfg.rainfall.durationHours = 1.0;
    cfg.runoffHours = 0.5;
    cfg.flow.maxTimeStepSeconds = 7.0; // namjerno ne dijeli 3600 tačno
    ErosionSimulation sim(map, cfg);
    const double area = 20 * 12 * 100.0; // 240 ćelija po 10 x 10 m
    while (sim.time() < 1800.0 - 1e-9)
        sim.step();
    const double expectedHalf = 0.05 * area * (sim.time() / 1800.0);
    CHECK_NEAR(sim.totalWaterVolume(), expectedHalf, 1e-9 * expectedHalf);
    while (!sim.finished())
        sim.step();
    sim.finalize();
    CHECK_NEAR(sim.time(), 5400.0, 0.0);                                // kiša 1 h + oticanje 0.5 h
    CHECK_NEAR(sim.statistics().rainVolume, 0.1 * area, 1e-9);          // ukupno tačno 100 mm
    CHECK_NEAR(sim.statistics().finalWaterVolume, 0.1 * area, 1e-9);
    CHECK_NEAR(sim.state().water(3, 4), 0.1, 1e-12);                    // ravan teren: 100 mm svuda
}

PRS_TEST("Rainfall", oblak_maska)
{
    RainArea all;
    CHECK(all.everywhere());
    CHECK(all.mask(10, 8).empty());
    CHECK(all.coveredCells(10, 8) == 80u);
    CHECK(all.validate(10, 8).empty());

    // Pravougaonik x 2..6, y 1..4: središta ćelija 2.5..5.5 i 1.5..3.5 -> 4 x 3 ćelije
    RainArea rect;
    rect.shape = RainArea::Shape::Rectangle;
    rect.x0 = 6; rect.y0 = 4; rect.x1 = 2; rect.y1 = 1; // obrnut redoslijed uglova je dozvoljen
    CHECK(rect.coveredCells(10, 8) == 12u);
    CHECK(rect.covers(2, 1) && rect.covers(5, 3));
    CHECK(!rect.covers(6, 3) && !rect.covers(1, 1) && !rect.covers(2, 4));
    const auto m = rect.mask(10, 8);
    CHECK(m.size() == 80u);
    std::size_t sum = 0;
    for (auto v : m) sum += v;
    CHECK(sum == 12u);

    // Elipsa upisana u 20 x 20: površina ~ pi * 10 * 10 = 314 ćelija
    RainArea e;
    e.shape = RainArea::Shape::Ellipse;
    e.x0 = 0; e.y0 = 0; e.x1 = 20; e.y1 = 20;
    const double n = static_cast<double>(e.coveredCells(40, 40));
    CHECK(std::abs(n - 314.16) < 15.0);
    CHECK(e.covers(10, 10) && !e.covers(0, 0) && !e.covers(19, 0));

    // neispravno: prazan oblak, oblak izvan mreže, NaN
    RainArea empty = rect;
    empty.x1 = empty.x0;
    CHECK(!empty.validate(10, 8).empty());
    RainArea outside = rect;
    outside.x0 = 50; outside.x1 = 60;
    CHECK(!outside.validate(10, 8).empty());
    RainArea bad = rect;
    bad.y0 = std::nan("");
    CHECK(!bad.validate(10, 8).empty());
}

PRS_TEST("Rainfall", podaci_o_padavinama_iz_preglednika)
{
    const RainSettings r = parseRainSettings(R"({"formatVersion":1,"rainMillimeters":120.5,"rainHours":3,"runoffHours":1,
        "boundary":"open","cloudShape":"rectangle","cloudX0":10,"cloudY0":20,"cloudX1":110,"cloudY1":70,"width":200,"height":100})");
    CHECK(r.rainfall.totalMillimeters == 120.5);
    CHECK(r.rainfall.durationHours == 3.0);
    CHECK(r.runoffHours == 1.0);
    CHECK(r.boundary == BoundaryCondition::Open);
    CHECK(r.area.shape == RainArea::Shape::Rectangle);
    CHECK(r.width == 200 && r.height == 100);

    // slika smanjena na pola: oblak se skalira i pokriva isti dio terena
    SimulationConfig c;
    CHECK(applyRainSettings(r, c, 100, 50).empty());
    CHECK(c.rainArea.x0 == 5.0 && c.rainArea.x1 == 55.0 && c.rainArea.y0 == 10.0 && c.rainArea.y1 == 35.0);
    CHECK(c.rainfall.totalMillimeters == 120.5 && c.flow.boundary == BoundaryCondition::Open);

    // bez oblaka = cijela mapa; podrazumijevani rubni uslov je zatvoren
    const RainSettings all = parseRainSettings(R"({"rainMillimeters":10,"rainHours":0.5})");
    CHECK(all.area.everywhere() && all.boundary == BoundaryCondition::Closed && all.runoffHours == 0.0);

    bool threw = false;
    try { parseRainSettings(R"({"rainMillimeters":10})"); } catch (const std::exception&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { parseRainSettings(R"({"rainMillimeters":10,"rainHours":1,"cloudShape":"ellipse","cloudX0":1})"); } catch (const std::exception&) { threw = true; }
    CHECK(threw);
}

PRS_TEST("Rainfall", kisa_pada_samo_ispod_oblaka)
{
    // Ravan teren, kiša samo na pravougaonik 6 x 4 ćelije: u prvom koraku voda je SAMO ispod oblaka,
    // a ukupna dodana voda je tačno količina × površina oblaka (ne cijele mape).
    Heightmap map = flatTerrain(20, 12, 50.0);
    SimulationConfig cfg;
    cfg.rainfall.totalMillimeters = 100.0;
    cfg.rainfall.durationHours = 1.0;
    cfg.rainArea.shape = RainArea::Shape::Rectangle;
    cfg.rainArea.x0 = 4; cfg.rainArea.y0 = 3; cfg.rainArea.x1 = 10; cfg.rainArea.y1 = 7;
    cfg.erosion.enabled = false;
    ErosionSimulation sim(map, cfg);
    sim.step();
    CHECK(sim.state().water(5, 4) > 0.0);  // ispod oblaka
    CHECK(sim.state().water(15, 10) == 0.0); // daleko od oblaka
    CHECK(sim.state().water(0, 0) == 0.0);
    while (!sim.finished())
        sim.step();
    sim.finalize();
    const double cloudArea = 6 * 4 * 100.0; // 24 ćelije po 10 x 10 m
    CHECK_NEAR(sim.statistics().rainVolume, 0.1 * cloudArea, 1e-9);
    CHECK_NEAR(sim.statistics().finalWaterVolume, 0.1 * cloudArea, 1e-9);
    CHECK(sim.state().water(15, 10) > 0.0); // voda se po ravnom terenu razlila i izvan oblaka

    // oblak izvan terena se odbija
    SimulationConfig bad = cfg;
    bad.rainArea.x0 = 100; bad.rainArea.x1 = 120;
    bool threw = false;
    try { ErosionSimulation s2(map, bad); } catch (const std::exception&) { threw = true; }
    CHECK(threw);
}
