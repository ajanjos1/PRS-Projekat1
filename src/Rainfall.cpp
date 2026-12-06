#include "Rainfall.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace prs
{
    namespace
    {
        // Gornje granice služe samo da odbiju očigledno pogrešan unos (npr. 1e300), ne fizici.
        constexpr double kMaxRainMillimeters = 1.0e5; // 100 m vode
        constexpr double kMaxDurationHours = 1.0e4;   // ~1 godina
    }

    double RainfallEvent::depthAddedBetween(double t0, double t1) const
    {
        if (!(t1 > t0) || totalMillimeters <= 0.0)
            return 0.0;
        const double rainEnd = durationSeconds();
        const double overlap = std::min(t1, rainEnd) - std::max(t0, 0.0);
        if (overlap <= 0.0)
            return 0.0;
        return intensityMetersPerSecond() * overlap;
    }

    std::optional<std::string> validateRainfallInput(double totalMillimeters, double durationHours)
    {
        if (!std::isfinite(totalMillimeters))
            return "Količina kiše mora biti konačan broj.";
        if (totalMillimeters < 0.0)
            return "Količina kiše ne može biti negativna.";
        if (totalMillimeters > kMaxRainMillimeters)
            return "Količina kiše je nerealno velika (max 100000 L/m2).";
        if (!std::isfinite(durationHours))
            return "Trajanje mora biti konačan broj.";
        if (durationHours <= 0.0)
            return "Trajanje padavina mora biti pozitivno (dijeljenje nulom nije dozvoljeno).";
        if (durationHours > kMaxDurationHours)
            return "Trajanje padavina je nerealno dugo (max 10000 h).";
        return std::nullopt;
    }

    std::string RainfallEvent::validate() const
    {
        const auto err = validateRainfallInput(totalMillimeters, durationHours);
        return err ? *err : std::string{};
    }

    bool RainArea::covers(int x, int y) const
    {
        const double cx = x + 0.5, cy = y + 0.5;
        switch (shape)
        {
        case Shape::Everywhere:
            return true;
        case Shape::Rectangle:
            return cx >= std::min(x0, x1) && cx <= std::max(x0, x1) && cy >= std::min(y0, y1) && cy <= std::max(y0, y1);
        case Shape::Ellipse:
        {
            const double rx = 0.5 * std::abs(x1 - x0), ry = 0.5 * std::abs(y1 - y0);
            if (!(rx > 0.0) || !(ry > 0.0))
                return false;
            const double nx = (cx - 0.5 * (x0 + x1)) / rx, ny = (cy - 0.5 * (y0 + y1)) / ry;
            return nx * nx + ny * ny <= 1.0;
        }
        }
        return false;
    }

    std::vector<std::uint8_t> RainArea::mask(int width, int height) const
    {
        if (everywhere() || width <= 0 || height <= 0)
            return {};
        std::vector<std::uint8_t> m(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0);
        // Dvije ugniježđene nezavisne petlje: collapse(2) ih spaja u jedan prostor od width·height iteracija,
        // pa se posao dijeli ravnomjerno i kad mapa ima malo redova.
#pragma omp parallel for collapse(2) schedule(static) if (static_cast<std::size_t>(width) * static_cast<std::size_t>(height) >= 16384u)
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                m[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)] = covers(x, y) ? 1 : 0;
        return m;
    }

    std::size_t RainArea::coveredCells(int width, int height) const
    {
        if (everywhere())
            return static_cast<std::size_t>(std::max(width, 0)) * static_cast<std::size_t>(std::max(height, 0));
        std::size_t n = 0;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                n += covers(x, y) ? 1u : 0u;
        return n;
    }

    std::string RainArea::validate(int width, int height) const
    {
        if (everywhere())
            return {};
        if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1))
            return "Koordinate oblaka moraju biti konačni brojevi.";
        if (!(std::abs(x1 - x0) > 0.0) || !(std::abs(y1 - y0) > 0.0))
            return "Oblak je prazan (širina ili visina je 0).";
        if (coveredCells(width, height) == 0)
            return "Oblak ne pokriva nijednu ćeliju terena (" + std::to_string(width) + " x " + std::to_string(height) + ").";
        return {};
    }

    std::string RainArea::describe() const
    {
        if (everywhere())
            return "cijela mapa";
        std::ostringstream o;
        o << (shape == Shape::Ellipse ? "elipsa" : "pravougaonik") << " x " << std::min(x0, x1) << " .. " << std::max(x0, x1)
          << ", y " << std::min(y0, y1) << " .. " << std::max(y0, y1) << " (ćelije)";
        return o.str();
    }

    const char* toString(RainArea::Shape shape)
    {
        switch (shape)
        {
        case RainArea::Shape::Rectangle: return "rectangle";
        case RainArea::Shape::Ellipse: return "ellipse";
        default: return "everywhere";
        }
    }

    std::optional<RainArea::Shape> parseRainShape(const std::string& name)
    {
        if (name == "everywhere" || name == "all" || name == "cijela" || name == "sve" || name.empty())
            return RainArea::Shape::Everywhere;
        if (name == "rectangle" || name == "rect" || name == "pravougaonik")
            return RainArea::Shape::Rectangle;
        if (name == "ellipse" || name == "elipsa")
            return RainArea::Shape::Ellipse;
        return std::nullopt;
    }
}
