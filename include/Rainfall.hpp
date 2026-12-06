#pragma once
// Model padavina: korisnik zadaje UKUPNU količinu kiše (L/m²) i TRAJANJE (h); kiša je ravnomjerna u vremenu,
// a u prostoru pada ravnomjerno ispod OBLAKA (RainArea): nad cijelom mapom ili samo nad odabranim pravougaonikom
// ili elipsom (bira se mišem u pregledniku, tools/terrain_picker.html). Izvan oblaka ne pada ništa.
//
// Jedinice:   1 L/m² = 1 mm vodenog stuba = 0.001 m
//             intenzitet r = ukupno / trajanje            [mm/h]
//             r [m/s] = r [mm/h] * 0.001 / 3600
// U svakom koraku dodaje se SAMO dio koji pada u tom koraku:  Δd = r * (preklop [t, t+dt] s [0, T_kiše]).
// Tako je zbir po svim koracima tačno jednak ukupnoj količini, bez obzira na (adaptivni) dt.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace prs
{
    struct RainfallEvent
    {
        static constexpr double kMetersPerMillimeter = 1.0e-3;
        static constexpr double kSecondsPerHour = 3600.0;

        double totalMillimeters = 0.0; // ukupne padavine [mm] = [L/m²]
        double durationHours = 1.0;    // trajanje padavina [h] (fizičko simulirano vrijeme, ne vrijeme izvršavanja)

        double durationSeconds() const { return durationHours * kSecondsPerHour; }
        double totalMeters() const { return totalMillimeters * kMetersPerMillimeter; }
        double intensityMillimetersPerHour() const { return totalMillimeters / durationHours; }
        double intensityMetersPerSecond() const { return totalMeters() / durationSeconds(); }

        // Dubina vode [m] koja padne u intervalu [t0, t1] (sekunde od početka simulacije).
        double depthAddedBetween(double t0, double t1) const;

        // Prazan string = ispravno; inače opis greške. (Negativna kiša, nepozitivno trajanje, NaN, Inf...)
        std::string validate() const;
    };

    // Provjera korisničkog unosa prije pravljenja RainfallEvent (vraća poruku greške ili nullopt).
    std::optional<std::string> validateRainfallInput(double totalMillimeters, double durationHours);

    // Oblak: područje mreže na koje pada kiša. Koordinate su u ćelijama (pikselima height mape), ishodište gore
    // lijevo, x udesno, y nadolje; (x0, y0) – (x1, y1) je okvir oblaka (za elipsu opisani pravougaonik).
    // Ćelija (x, y) je pod oblakom ako joj je SREDIŠTE (x + 0.5, y + 0.5) unutar oblika.
    struct RainArea
    {
        enum class Shape
        {
            Everywhere, // cijela mapa (ponašanje prije uvođenja oblaka)
            Rectangle,
            Ellipse
        };

        Shape shape = Shape::Everywhere;
        double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;

        bool everywhere() const { return shape == Shape::Everywhere; }
        bool covers(int x, int y) const;

        // Maska za mrežu width × height: 1 = pada kiša, 0 = ne pada. Prazan vektor za Shape::Everywhere.
        std::vector<std::uint8_t> mask(int width, int height) const;
        // Broj ćelija pod oblakom.
        std::size_t coveredCells(int width, int height) const;

        // Prazan string = ispravno (oblik nije prazan, koordinate su konačne i okvir siječe mrežu).
        std::string validate(int width, int height) const;
        // Kratak opis za ispis (npr. "elipsa x 10..200, y 30..150").
        std::string describe() const;
    };

    const char* toString(RainArea::Shape shape);
    // "everywhere"/"all"/"cijela", "rectangle"/"pravougaonik", "ellipse"/"elipsa"; nullopt za nepoznat naziv.
    std::optional<RainArea::Shape> parseRainShape(const std::string& name);
}
