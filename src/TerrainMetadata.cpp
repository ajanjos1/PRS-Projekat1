#include "TerrainMetadata.hpp"

#include "ImageWriter.hpp" // pathFromUtf8

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace prs
{
    namespace
    {
        constexpr const char* kSuffix = ".terrain.json";

        bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

        // Pozicija prvog znaka vrijednosti iza `"key":`; npos ako ključa nema.
        std::size_t findValue(const std::string& s, const std::string& key)
        {
            const std::string needle = "\"" + key + "\"";
            std::size_t pos = 0;
            while ((pos = s.find(needle, pos)) != std::string::npos)
            {
                std::size_t i = pos + needle.size();
                while (i < s.size() && isSpace(s[i]))
                    ++i;
                if (i < s.size() && s[i] == ':')
                {
                    ++i;
                    while (i < s.size() && isSpace(s[i]))
                        ++i;
                    return i;
                }
                pos += needle.size(); // string s tim sadržajem, a nije ključ – traži dalje
            }
            return std::string::npos;
        }

        std::optional<double> readNumber(const std::string& s, const std::string& key)
        {
            const std::size_t i = findValue(s, key);
            if (i == std::string::npos)
                return std::nullopt;
            double v = 0.0;
            const auto [ptr, ec] = std::from_chars(s.data() + i, s.data() + s.size(), v, std::chars_format::general);
            if (ec != std::errc{} || !std::isfinite(v))
                throw std::runtime_error("Metapodaci terena: vrijednost \"" + key + "\" nije ispravan broj.");
            return v;
        }

        std::string readString(const std::string& s, const std::string& key)
        {
            std::size_t i = findValue(s, key);
            if (i == std::string::npos || i >= s.size() || s[i] != '"')
                return {};
            std::string out;
            for (++i; i < s.size() && s[i] != '"'; ++i)
            {
                if (s[i] == '\\' && i + 1 < s.size())
                {
                    ++i;
                    switch (s[i])
                    {
                    case 'n': out += '\n'; break;
                    case 't': out += '\t'; break;
                    default: out += s[i]; break; // \" \\ \/ i ostalo
                    }
                }
                else
                    out += s[i];
            }
            return out;
        }

        bool endsWith(const std::string& text, const std::string& suffix)
        {
            return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
        }
    }

    TerrainMetadata parseTerrainMetadata(const std::string& text)
    {
        TerrainMetadata m;
        if (const auto version = readNumber(text, "formatVersion"); version && *version > 1.0)
            throw std::runtime_error("Metapodaci terena su novije verzije (" + std::to_string(static_cast<int>(*version)) +
                                     ") nego što ovaj program razumije.");

        const auto cell = readNumber(text, "cellSizeMeters");
        const auto lo = readNumber(text, "minElevationMeters");
        const auto hi = readNumber(text, "maxElevationMeters");
        if (!cell)
            throw std::runtime_error("Metapodaci terena: nedostaje \"cellSizeMeters\".");
        if (!lo)
            throw std::runtime_error("Metapodaci terena: nedostaje \"minElevationMeters\".");
        if (!hi)
            throw std::runtime_error("Metapodaci terena: nedostaje \"maxElevationMeters\".");
        m.scale.cellSizeMeters = *cell;
        m.scale.minElevationMeters = *lo;
        m.scale.maxElevationMeters = *hi;
        if (const std::string problem = m.scale.validate(); !problem.empty())
            throw std::runtime_error("Metapodaci terena nisu ispravni: " + problem);

        if (const auto w = readNumber(text, "width"))
            m.width = static_cast<int>(std::lround(*w));
        if (const auto h = readNumber(text, "height"))
            m.height = static_cast<int>(std::lround(*h));
        m.source = readString(text, "source");
        m.heightmapFile = readString(text, "heightmapFile");

        const auto s = readNumber(text, "south"), w = readNumber(text, "west"), n = readNumber(text, "north"),
                   e = readNumber(text, "east");
        if (s && w && n && e)
        {
            m.hasBounds = true;
            m.south = *s;
            m.west = *w;
            m.north = *n;
            m.east = *e;
        }
        return m;
    }

    TerrainMetadata loadTerrainMetadata(const std::filesystem::path& file)
    {
        std::ifstream in(file, std::ios::binary);
        if (!in)
            throw std::runtime_error("Ne mogu otvoriti metapodatke terena: " + pathToUtf8(file));
        std::ostringstream buffer;
        buffer << in.rdbuf();
        std::string text = buffer.str();
        if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
            static_cast<unsigned char>(text[2]) == 0xBF)
            text.erase(0, 3); // UTF-8 BOM
        TerrainMetadata m = parseTerrainMetadata(text);
        m.jsonPath = pathToUtf8(file);
        return m;
    }

    std::filesystem::path terrainMetadataSidecar(const std::filesystem::path& image)
    {
        std::filesystem::path out = image;
        out.replace_extension(); // skida samo posljednji nastavak (.png)
        out += kSuffix;
        return out;
    }

    std::string adaptMetadataToImage(TerrainMetadata& m, int imageWidth, int imageHeight, bool* rescaled)
    {
        if (rescaled)
            *rescaled = false;
        if (m.width <= 0 || m.height <= 0 || imageWidth <= 0 || imageHeight <= 0)
            return {}; // dimenzije u JSON-u nisu poznate – ne može se provjeriti
        if (m.width == imageWidth && m.height == imageHeight)
            return {};
        const double fx = static_cast<double>(m.width) / imageWidth;
        const double fy = static_cast<double>(m.height) / imageHeight;
        if (std::abs(fx - fy) / std::max(fx, fy) > 0.02)
            return "slika ima dimenzije " + std::to_string(imageWidth) + " x " + std::to_string(imageHeight) +
                   ", a metapodaci su za " + std::to_string(m.width) + " x " + std::to_string(m.height) +
                   " (promijenjen omjer stranica, razmjera se ne može preračunati)";
        m.scale.cellSizeMeters *= 0.5 * (fx + fy); // manja slika => veća ćelija za isto područje
        m.width = imageWidth;
        m.height = imageHeight;
        if (rescaled)
            *rescaled = true;
        return {};
    }

    std::optional<TerrainExport> findLatestTerrainExport(const std::filesystem::path& folder)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        if (!fs::is_directory(folder, ec))
            return std::nullopt;
        std::optional<TerrainExport> best;
        for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
             it.increment(ec))
        {
            std::error_code e2;
            if (!it->is_regular_file(e2))
                continue;
            const std::string name = pathToUtf8(it->path().filename());
            if (!endsWith(name, kSuffix))
                continue;
            fs::path png = it->path();
            png.replace_filename(pathFromUtf8(name.substr(0, name.size() - std::string(kSuffix).size()) + ".png"));
            if (!fs::is_regular_file(png, e2))
                continue;
            const auto time = fs::last_write_time(it->path(), e2);
            if (e2)
                continue;
            if (!best || time > best->modified)
                best = TerrainExport{it->path(), png, time};
        }
        return best;
    }

    // ------------------------------------------------------------------ padavine i oblak
    RainSettings parseRainSettings(const std::string& text)
    {
        RainSettings r;
        if (const auto version = readNumber(text, "formatVersion"); version && *version > 1.0)
            throw std::runtime_error("Podaci o padavinama su novije verzije nego što ovaj program razumije.");
        const auto rain = readNumber(text, "rainMillimeters");
        const auto hours = readNumber(text, "rainHours");
        if (!rain)
            throw std::runtime_error("Podaci o padavinama: nedostaje \"rainMillimeters\".");
        if (!hours)
            throw std::runtime_error("Podaci o padavinama: nedostaje \"rainHours\".");
        if (const auto problem = validateRainfallInput(*rain, *hours))
            throw std::runtime_error(*problem);
        r.rainfall.totalMillimeters = *rain;
        r.rainfall.durationHours = *hours;
        r.runoffHours = readNumber(text, "runoffHours").value_or(0.0);
        if (r.runoffHours < 0.0 || r.runoffHours > 1.0e4)
            throw std::runtime_error("Period oticanja mora biti u intervalu [0, 10000] h.");

        const std::string boundary = readString(text, "boundary");
        if (boundary == "open" || boundary == "otvoren")
            r.boundary = BoundaryCondition::Open;
        else if (boundary.empty() || boundary == "closed" || boundary == "zatvoren")
            r.boundary = BoundaryCondition::Closed;
        else
            throw std::runtime_error("Nepoznat rubni uslov \"" + boundary + "\" (closed ili open).");

        const auto shape = parseRainShape(readString(text, "cloudShape"));
        if (!shape)
            throw std::runtime_error("Nepoznat oblik oblaka \"" + readString(text, "cloudShape") + "\" (everywhere, rectangle ili ellipse).");
        r.area.shape = *shape;
        if (!r.area.everywhere())
        {
            const auto x0 = readNumber(text, "cloudX0"), y0 = readNumber(text, "cloudY0"), x1 = readNumber(text, "cloudX1"),
                       y1 = readNumber(text, "cloudY1");
            if (!x0 || !y0 || !x1 || !y1)
                throw std::runtime_error("Podaci o oblaku: nedostaju koordinate (cloudX0, cloudY0, cloudX1, cloudY1).");
            r.area.x0 = *x0;
            r.area.y0 = *y0;
            r.area.x1 = *x1;
            r.area.y1 = *y1;
        }
        if (const auto w = readNumber(text, "width"))
            r.width = static_cast<int>(std::lround(*w));
        if (const auto h = readNumber(text, "height"))
            r.height = static_cast<int>(std::lround(*h));

        const std::string rle = readString(text, "erosionMaskRle");
        if (!rle.empty())
        {
            if (r.width <= 0 || r.height <= 0)
                throw std::runtime_error("Četkica erozije: nedostaju dimenzije slike (width, height).");
            r.erosionMask = decodeMaskRle(rle, r.width, r.height);
            if (std::find(r.erosionMask.begin(), r.erosionMask.end(), std::uint8_t{1}) == r.erosionMask.end())
                throw std::runtime_error("Četkica erozije ne pokriva nijednu ćeliju.");
        }
        return r;
    }

    std::vector<std::uint8_t> decodeMaskRle(const std::string& rle, int width, int height)
    {
        const std::size_t total = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
        std::vector<std::uint8_t> mask;
        mask.reserve(total);
        std::uint8_t value = 0;
        const char* p = rle.data();
        const char* end = rle.data() + rle.size();
        while (p < end)
        {
            while (p < end && (isSpace(*p) || *p == ','))
                ++p;
            if (p == end)
                break;
            unsigned long long run = 0;
            const auto [next, ec] = std::from_chars(p, end, run);
            if (ec != std::errc{})
                throw std::runtime_error("Četkica erozije: neispravan zapis maske (erosionMaskRle).");
            if (run > total - mask.size())
                throw std::runtime_error("Četkica erozije: maska je veća od slike.");
            mask.insert(mask.end(), static_cast<std::size_t>(run), value);
            value = static_cast<std::uint8_t>(1 - value);
            p = next;
        }
        if (mask.size() != total)
            throw std::runtime_error("Četkica erozije: maska ne odgovara veličini slike (" + std::to_string(mask.size()) + " od " +
                                     std::to_string(total) + " ćelija).");
        return mask;
    }

    std::string encodeMaskRle(const std::vector<std::uint8_t>& mask)
    {
        std::string out;
        std::uint8_t value = 0;
        std::size_t run = 0;
        for (const std::uint8_t m : mask)
        {
            const std::uint8_t v = m ? 1 : 0;
            if (v != value)
            {
                out += std::to_string(run);
                out += ' ';
                value = v;
                run = 0;
            }
            ++run;
        }
        out += std::to_string(run);
        return out;
    }

    RainSettings loadRainSettings(const std::filesystem::path& file)
    {
        std::ifstream in(file, std::ios::binary);
        if (!in)
            throw std::runtime_error("Ne mogu otvoriti podatke o padavinama: " + pathToUtf8(file));
        std::ostringstream buffer;
        buffer << in.rdbuf();
        std::string text = buffer.str();
        if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF)
            text.erase(0, 3); // UTF-8 BOM
        return parseRainSettings(text);
    }

    std::filesystem::path rainSettingsSidecar(const std::filesystem::path& image)
    {
        std::filesystem::path out = image;
        out.replace_extension();
        out += ".kisa.json";
        return out;
    }

    std::string applyRainSettings(const RainSettings& r, SimulationConfig& config, int imageWidth, int imageHeight)
    {
        config.rainfall = r.rainfall;
        config.runoffHours = r.runoffHours;
        config.flow.boundary = r.boundary;
        config.rainArea = r.area;
        if (!r.area.everywhere() && r.width > 0 && r.height > 0 && (r.width != imageWidth || r.height != imageHeight))
        {
            // Slika je u međuvremenu smanjena/povećana: oblak pokriva isti dio terena.
            const double fx = static_cast<double>(imageWidth) / r.width, fy = static_cast<double>(imageHeight) / r.height;
            config.rainArea.x0 *= fx;
            config.rainArea.x1 *= fx;
            config.rainArea.y0 *= fy;
            config.rainArea.y1 *= fy;
        }
        config.erosionMask.clear();
        if (!r.erosionMask.empty())
        {
            if (r.width == imageWidth && r.height == imageHeight)
                config.erosionMask = r.erosionMask;
            else
            {
                // Slika je smanjena/povećana: najbliži susjed (ćelija uzima vrijednost piksela maske ispod svog središta).
                config.erosionMask.resize(static_cast<std::size_t>(imageWidth) * static_cast<std::size_t>(imageHeight));
                for (int y = 0; y < imageHeight; ++y)
                {
                    const int sy = std::min(r.height - 1, static_cast<int>((y + 0.5) * r.height / imageHeight));
                    for (int x = 0; x < imageWidth; ++x)
                    {
                        const int sx = std::min(r.width - 1, static_cast<int>((x + 0.5) * r.width / imageWidth));
                        config.erosionMask[static_cast<std::size_t>(y) * imageWidth + x] =
                            r.erosionMask[static_cast<std::size_t>(sy) * r.width + sx];
                    }
                }
            }
            if (config.erosionMaskCells() == 0)
                return "Četkica erozije nakon promjene veličine slike ne pokriva nijednu ćeliju.";
        }
        return config.rainArea.validate(imageWidth, imageHeight);
    }
}
