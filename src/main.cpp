// prs_erosion – konzolni simulator hidrauličke erozije terena metodom virtuelnih cijevi (OpenMP, CPU).
//
// Ulaz:  teren odabran na karti u pregledniku (16-bitni PNG + .terrain.json sa stvarnom skalom, stižu automatski)
//        + ukupna kiša [L/m²] + trajanje kiše [h] (+ opcioni period oticanja)
// Izlaz: erodirani teren prikazan u OpenGL rendereru (prozor; original/erodirano, erozija i taloženje u boji),
//        uz erodiranu height mapu (16-bitni PNG, ista skala), izvještaj i vizualizacije u output/<ime>/
//
// Načini rada:
//   prs_erosion                         interaktivni meni ([1] Odaberi teren na karti, [2] Izlaz; sve na bosanskom)
//   prs_erosion --input tereni/x.png --rain 100 --hours 5 [opcije]   ponovo pokreni već odabrani teren (skripte)
//   prs_erosion --help                  sve opcije
//
// Ručnog unosa height mape i njenih metapodataka (veličina ćelije, min/max visina, invertovanje) nema: skala
// terena uvijek dolazi iz metapodataka birača terena (<ime>.terrain.json).
//
// Ovaj fajl sadrži SAMO konzolni interfejs: numerika je u ErosionSimulation (ne zna za konzolu ni slike),
// učitavanje u HeightmapIO, izvoz u ResultExport, prikaz u ErosionViewer (renderer).

#include "ConsoleInput.hpp"
#include "ErosionSimulation.hpp"
#include "ErosionViewer.hpp"
#include "HeightmapIO.hpp"
#include "ImageWriter.hpp"
#include "ResultExport.hpp"
#include "LocalTerrainServer.hpp"
#include "TerrainMetadata.hpp"

#include <chrono>
#include <fstream>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _OPENMP
#include <omp.h>
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <sys/select.h> // provjera da li je korisnik pritisnuo Enter dok program čeka preglednik
#endif

namespace
{
    using namespace prs;
    using prs::console::Prompter;

    constexpr const char* kProgramVersion = "prs_erosion 2.1 (simulacija erozije, virtuelne cijevi, OpenMP)";

    // Opis izvršavanja za ispis: broj niti koje simulacija koristi (OMP_NUM_THREADS ga ograničava).
    std::string executionText()
    {
#ifdef _OPENMP
        return "paralelno na procesoru (OpenMP, " + std::to_string(omp_get_max_threads()) + " niti)";
#else
        return "serijski, CPU (program izgrađen bez OpenMP-a)";
#endif
    }

    // ------------------------------------------------------------------ formatiranje
    std::string num(double v, int precision = 6)
    {
        std::ostringstream os;
        os << std::setprecision(precision) << v;
        return os.str();
    }

    std::string fixed(double v, int decimals)
    {
        std::ostringstream os;
        os << std::fixed << std::setprecision(decimals) << v;
        return os.str();
    }

    std::string sci(double v)
    {
        std::ostringstream os;
        os << std::scientific << std::setprecision(2) << v;
        return os.str();
    }

    std::string formatDuration(double seconds)
    {
        if (!std::isfinite(seconds) || seconds < 0.0)
            return "?";
        const long s = static_cast<long>(std::lround(seconds));
        std::ostringstream os;
        if (s >= 3600)
            os << s / 3600 << " h " << (s % 3600) / 60 << " min";
        else if (s >= 60)
            os << s / 60 << " min " << s % 60 << " s";
        else
            os << fixed(seconds, 1) << " s";
        return os.str();
    }

    void section(std::ostream& out, const std::string& title)
    {
        out << "\n----------------------------------------\n" << title << "\n----------------------------------------\n";
    }

    void printBanner(std::ostream& out)
    {
        out << "================================================\n"
            << "      SHALLOW-WATER AND TERRAIN EROSION\n"
            << "                  PRS PROJECT\n"
            << "================================================\n";
    }

    // ------------------------------------------------------------------ jedan "posao" simulacije
    struct Job
    {
        std::string inputPath;
        TerrainScale scale;          // uvijek iz metapodataka birača terena
        SimulationConfig config;
        std::string outputDirectory; // prazno = output/<ime_ulaza>
        bool writeCsv = false;
        std::string terrainJson;     // --terrain-json: metapodaci iz birača terena (prazno = traži <ime>.terrain.json)
        std::string rainJson;        // --rain-config: padavine i oblak iz birača terena (<ime>.kisa.json)
        bool render = true;          // na kraju prikaži erodirani teren u rendereru (--no-render isključuje)
    };

    std::string baseNameOf(const std::string& path)
    {
        return pathToUtf8(pathFromUtf8(path).stem());
    }

    std::string defaultOutputDirectory(const std::string& inputPath)
    {
        return pathToUtf8(std::filesystem::path("output") / pathFromUtf8(baseNameOf(inputPath)));
    }

    // ------------------------------------------------------------------ birač terena (tools/terrain_picker.html)
    namespace fs = std::filesystem;

    fs::path executableDirectory()
    {
#if defined(_WIN32)
        wchar_t buffer[32768];
        const DWORD n = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
        if (n > 0 && n < std::size(buffer))
            return fs::path(buffer).parent_path();
        return {};
#elif defined(__linux__)
        std::error_code ec;
        const fs::path p = fs::read_symlink("/proc/self/exe", ec);
        return ec ? fs::path{} : p.parent_path();
#else
        return {};
#endif
    }

    // Traži tools/terrain_picker.html u folderu programa, tekućem folderu i njihovim roditeljima
    // (program se obično nalazi u build-vs\Release, dva nivoa ispod korijena projekta).
    std::optional<fs::path> findPickerHtml()
    {
        for (const fs::path& start : {executableDirectory(), fs::current_path()})
        {
            fs::path dir = start;
            for (int level = 0; level < 7 && !dir.empty(); ++level)
            {
                std::error_code ec;
                const fs::path candidate = dir / "tools" / "terrain_picker.html";
                if (fs::is_regular_file(candidate, ec))
                    return candidate;
                const fs::path parent = dir.parent_path();
                if (parent == dir)
                    break;
                dir = parent;
            }
        }
        return std::nullopt;
    }

    // Folder sa shaderima i postavkama renderera (CMake ga kopira u <folder programa>/renderer).
    std::string rendererRuntimeDirectory()
    {
        for (const fs::path& start : {executableDirectory(), fs::current_path()})
        {
            std::error_code ec;
            const fs::path candidate = start / "renderer";
            if (!start.empty() && fs::is_regular_file(candidate / "assets" / "shaders" / "terrain.frag", ec))
                return pathToUtf8(candidate);
        }
        return {};
    }

    bool openUrl(const std::string& url)
    {
#if defined(_WIN32)
        const std::wstring wide(url.begin(), url.end()); // URL je ASCII (http://127.0.0.1:port/?token=hex)
        const HINSTANCE result = ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return reinterpret_cast<INT_PTR>(result) > 32;
#elif defined(__APPLE__)
        return std::system(("open '" + url + "' >/dev/null 2>&1 &").c_str()) == 0;
#else
        return std::system(("xdg-open '" + url + "' >/dev/null 2>&1 &").c_str()) == 0;
#endif
    }

    // Da li je korisnik nešto otkucao u konzoli (bez blokiranja) – za "Enter = odustani" dok program čeka preglednik.
    bool consoleInputAvailable()
    {
#if defined(_WIN32)
        const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        DWORD mode = 0;
        if (!GetConsoleMode(in, &mode))
        {
            // ulaz nije konzola (preusmjeren iz fajla/cijevi): ima li nepročitanih bajtova?
            DWORD available = 0;
            return !PeekNamedPipe(in, nullptr, 0, nullptr, &available, nullptr) || available > 0;
        }
        DWORD events = 0;
        if (!GetNumberOfConsoleInputEvents(in, &events) || events == 0)
            return false;
        std::vector<INPUT_RECORD> records(events);
        DWORD read = 0;
        PeekConsoleInputW(in, records.data(), events, &read);
        for (DWORD i = 0; i < read; ++i)
            if (records[i].EventType == KEY_EVENT && records[i].Event.KeyEvent.bKeyDown &&
                records[i].Event.KeyEvent.wVirtualKeyCode == VK_RETURN)
                return true;
        return false;
#else
        fd_set set;
        FD_ZERO(&set);
        FD_SET(0, &set);
        timeval tv{};
        return ::select(1, &set, nullptr, nullptr, &tv) > 0;
#endif
    }

    // Sprema primljeni teren u tereni/<ime>.png i tereni/<ime>.terrain.json (bez prepisivanja postojećih).
    std::string saveReceivedTerrain(const ReceivedTerrain& r)
    {
        const fs::path folder = "tereni";
        fs::create_directories(folder);
        std::string name = r.name;
        for (int k = 2; fs::exists(folder / (name + ".png")) || fs::exists(folder / (name + ".terrain.json")) ||
                        fs::exists(folder / (name + ".kisa.json"));
             ++k)
            name = r.name + "_" + std::to_string(k);
        const fs::path png = folder / (name + ".png");
        {
            std::ofstream f(png, std::ios::binary);
            f.write(reinterpret_cast<const char*>(r.png.data()), static_cast<std::streamsize>(r.png.size()));
            if (!f)
                throw std::runtime_error("Ne mogu zapisati " + pathToUtf8(png));
        }
        {
            std::ofstream f(terrainMetadataSidecar(png), std::ios::binary);
            f << r.json;
            if (!f)
                throw std::runtime_error("Ne mogu zapisati metapodatke terena");
        }
        {
            std::ofstream f(rainSettingsSidecar(png), std::ios::binary);
            f << r.rain;
            if (!f)
                throw std::runtime_error("Ne mogu zapisati podatke o padavinama");
        }
        return pathToUtf8(png);
    }

    // Čeka da stranica birača (server već radi u pozadinskoj dretvi) pošalje teren, oblak i padavine.
    // Vraća putanju spremljenog PNG-a; nullopt ako je korisnik pritisnuo Enter (povratak u meni).
    std::optional<std::string> receiveFromBrowser(Prompter& ask, std::ostream& out, TerrainReceiver& server, bool& eof)
    {
        out << "Čekam teren iz preglednika... (Enter = povratak u meni)\n" << std::flush;
        while (!server.complete())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            if (consoleInputAvailable())
            {
                if (!ask.readLine(""))
                    eof = true;
                return std::nullopt;
            }
        }
        const ReceivedTerrain received = server.take();
        // Odgovori stranici su već poslani; server ostaje upaljen (stranica preko njega prati napredak).
        try
        {
            const std::string png = saveReceivedTerrain(received);
            out << "\nTeren je primljen iz preglednika (" << received.png.size() / 1024 << " KB) i spremljen:\n  "
                << pathToUtf8(fs::absolute(pathFromUtf8(png))) << "\n  " << pathToUtf8(fs::absolute(terrainMetadataSidecar(pathFromUtf8(png))))
                << "\n  " << pathToUtf8(fs::absolute(rainSettingsSidecar(pathFromUtf8(png)))) << "\n";
            return png;
        }
        catch (const std::exception& e)
        {
            out << "\n  ! " << e.what() << "\n";
            return std::nullopt;
        }
    }

    // Ako uz sliku postoje metapodaci iz birača terena (<ime>.terrain.json, ili eksplicitni --terrain-json),
    // ispiše ih i vrati skalu (uz preračun veličine ćelije ako je slika smanjena). `explicitJson` prazan = traži pored slike.
    // Vraća nullopt ako ih nema ili su neupotrebljivi (uz razlog u ispisu). Greške eksplicitnog fajla se prijavljuju.
    std::optional<TerrainMetadata> findTerrainMetadata(std::ostream& out, const std::string& imagePath, const RasterInfo& info,
                                                       const std::string& explicitJson, std::string* explicitError = nullptr)
    {
        const bool isExplicit = !explicitJson.empty();
        const fs::path jsonPath = isExplicit ? pathFromUtf8(explicitJson) : terrainMetadataSidecar(pathFromUtf8(imagePath));
        std::error_code ec;
        if (!fs::is_regular_file(jsonPath, ec))
        {
            if (isExplicit && explicitError)
                *explicitError = "Metapodaci terena ne postoje: " + explicitJson;
            return std::nullopt;
        }
        try
        {
            TerrainMetadata meta = loadTerrainMetadata(jsonPath);
            const double originalCell = meta.scale.cellSizeMeters;
            const int originalW = meta.width, originalH = meta.height;
            bool rescaled = false;
            const std::string reason = adaptMetadataToImage(meta, info.width, info.height, &rescaled);
            if (!reason.empty())
            {
                out << "\n  ! Metapodaci terena (" << pathToUtf8(jsonPath.filename()) << ") se ne mogu primijeniti: " << reason << ".\n";
                if (isExplicit && explicitError)
                    *explicitError = "Metapodaci terena se ne mogu primijeniti: " + reason;
                return std::nullopt;
            }
            out << "\nPronađeni metapodaci terena (" << pathToUtf8(jsonPath.filename()) << "):\n"
                << "  Veličina ćelije: " << num(meta.scale.cellSizeMeters, 6) << " m\n"
                << "  Visina terena: " << num(meta.scale.minElevationMeters, 7) << " .. " << num(meta.scale.maxElevationMeters, 7) << " m\n";
            if (meta.hasBounds)
                out << "  Područje: " << fixed(meta.south, 4) << " .. " << fixed(meta.north, 4) << " N, " << fixed(meta.west, 4) << " .. "
                    << fixed(meta.east, 4) << " E\n";
            if (!meta.source.empty())
                out << "  Izvor: " << meta.source << "\n";
            if (rescaled)
                out << "  Napomena: slika je promijenjena sa " << originalW << " x " << originalH << " na " << info.width << " x "
                    << info.height << ", pa je veličina ćelije preračunata sa " << num(originalCell, 6) << " m na "
                    << num(meta.scale.cellSizeMeters, 6) << " m.\n";
            return meta;
        }
        catch (const std::exception& e)
        {
            out << "\n  ! Metapodaci terena (" << pathToUtf8(jsonPath.filename()) << ") nisu upotrebljivi: " << e.what() << "\n";
            if (isExplicit && explicitError)
                *explicitError = e.what();
            return std::nullopt;
        }
    }

    void printRasterInfo(std::ostream& out, const RasterInfo& info)
    {
        out << "\nHeightmapa je uspješno učitana!\n\n"
            << "Rezolucija: " << info.width << " x " << info.height << (info.width != info.height ? " (nije kvadratna)" : "") << "\n"
            << "Format: " << toString(info.format) << "\n"
            << "Broj kanala: " << info.channels << "\n"
            << "Dubina boje: " << info.bitsPerChannel << " bita po kanalu\n"
            << "Sivi tonovi: " << info.grayscaleMethod << "\n";
        if (info.format == ImageFormat::Jpeg)
            out << "Napomena: JPEG je kompresija s gubicima - artefakti kompresije postaju sitne lažne stepenice u terenu.\n";
    }

    // Rubni uslov na bosanskom za ispis (interni nazivi closed/open ostaju u izvještajima i opcijama).
    const char* boundaryText(BoundaryCondition b)
    {
        return b == BoundaryCondition::Open ? "otvoren (voda može napustiti mapu)" : "zatvoren (zidovi)";
    }

    void printSummary(std::ostream& out, const Job& job, const RasterInfo& info)
    {
        const SimulationConfig& c = job.config;
        section(out, "SAŽETAK SIMULACIJE");
        out << "Kiša: " << num(c.rainfall.totalMillimeters) << " L/m2 (= " << num(c.rainfall.totalMillimeters) << " mm)\n"
            << "Trajanje kiše: " << num(c.rainfall.durationHours) << " h\n"
            << "Intenzitet kiše: " << num(c.rainfall.intensityMillimetersPerHour()) << " mm/h\n"
            << "Oblak (gdje pada kiša): " << c.rainArea.describe() << ", " << c.rainArea.coveredCells(info.width, info.height)
            << " ćelija = " << fixed(100.0 * static_cast<double>(c.rainArea.coveredCells(info.width, info.height)) /
                                      (static_cast<double>(info.width) * info.height), 1)
            << " % mape\n"
            << "Četkica erozije: "
            << (c.erosionMask.empty() ? std::string("nema (erozija na cijeloj mapi)")
                                      : std::to_string(c.erosionMaskCells()) + " ćelija = " +
                                            fixed(100.0 * static_cast<double>(c.erosionMaskCells()) /
                                                      (static_cast<double>(info.width) * info.height), 1) +
                                            " % mape (erozija samo tu)")
            << "\n"
            << "Oticanje nakon kiše: " << num(c.runoffHours) << " h (bez padavina)\n"
            << "Simulirano vrijeme: " << num(c.totalSeconds()) << " s\n"
            << "Veličina mreže: " << info.width << " x " << info.height << " (ćelije od " << num(job.scale.cellSizeMeters)
            << " m, " << num(job.scale.cellSizeMeters * info.width / 1000.0, 4) << " x "
            << num(job.scale.cellSizeMeters * info.height / 1000.0, 4) << " km)\n"
            << "Visina terena: " << num(job.scale.minElevationMeters) << " .. " << num(job.scale.maxElevationMeters) << " m\n"
            << "Rubni uslov: " << boundaryText(c.flow.boundary) << "\n"
            << "Algoritam: metoda virtuelnih cijevi (Mei 2007) + Manningovo trenje, hidraulička erozija\n"
            << "Parametri: n = " << c.flow.manningN << ", Kc = " << c.erosion.capacityCoefficient
            << " s/m, Ks = " << c.erosion.dissolvingRate << " 1/s, Kd = " << c.erosion.depositionRate
            << " 1/s, erodibilni sloj = "
            << (c.erosion.erodibleDepthMeters > 0.0 ? num(c.erosion.erodibleDepthMeters) + " m" : std::string("neograničen")) << "\n"
            << "Izvršavanje: " << executionText() << "\n"
            << "Izlazni folder: " << (job.outputDirectory.empty() ? defaultOutputDirectory(job.inputPath) : job.outputDirectory) << "\n"
            << "Prikaz rezultata: " << (job.render ? (viewer::rendererAvailable() ? "renderer (OpenGL prozor)" : "nije dostupan (program izgrađen bez renderera)") : "isključen (--no-render)") << "\n";
    }

    ProgressCallback consoleProgress(std::ostream& out)
    {
        return [&out](const SimulationProgress& p) {
            const double fraction = p.fraction();
            const double eta = fraction > 0.0 ? p.wallSeconds * (1.0 - fraction) / fraction : -1.0;
            std::ostringstream line;
            line << "Napredak: " << std::setw(5) << fixed(100.0 * fraction, 1) << "%"
                 << " | t = " << fixed(p.simulatedSeconds / 3600.0, 2) << " / " << fixed(p.totalSeconds / 3600.0, 2) << " h"
                 << (p.simulatedSeconds >= p.totalSeconds ? " (gotovo) " : (p.raining ? " (kiša)   " : " (oticanje)"))
                 << " | koraka " << p.step << " | dt " << fixed(p.lastTimeStep, 3)
                 << " s | proteklo " << formatDuration(p.wallSeconds) << " | preostalo ~" << formatDuration(eta);
            // Povremeni "otkucaj" prepisuje isti red (\r); prag od 5 % ostaje kao trajni red.
            out << "\r" << line.str() << (p.milestone ? "\n" : "          ") << std::flush;
        };
    }

    // ------------------------------------------------------------------ napredak u pregledniku
    // Stranica birača čita GET /progress (vidi LocalTerrainServer.hpp) i prikazuje traku napretka.
    std::string jsonString(const std::string& v)
    {
        std::string o = "\"";
        for (const char c : v)
        {
            if (c == '"' || c == '\\')
                o += '\\', o += c;
            else if (static_cast<unsigned char>(c) < 0x20)
                o += ' ';
            else
                o += c;
        }
        return o + "\"";
    }

    std::string jsonNumber(double v)
    {
        if (!std::isfinite(v))
            return "null";
        std::ostringstream os;
        os.imbue(std::locale::classic());
        os << std::setprecision(10) << v;
        return os.str();
    }

    // Poruka stranici (state = radi / izvoz / gotovo / greska) bez brojeva napretka.
    std::string browserState(const std::string& state, const std::string& terrain, const std::string& message)
    {
        return "{\"state\":" + jsonString(state) + ",\"terrain\":" + jsonString(terrain) + ",\"message\":" + jsonString(message) + "}";
    }

    std::string browserProgressJson(const SimulationProgress& p, const std::string& terrain, int threads)
    {
        const double fraction = p.fraction();
        const double eta = fraction > 0.0 ? p.wallSeconds * (1.0 - fraction) / fraction : -1.0;
        std::ostringstream o;
        o << "{\"state\":\"radi\",\"terrain\":" << jsonString(terrain) << ",\"fraction\":" << jsonNumber(fraction)
          << ",\"simulatedSeconds\":" << jsonNumber(p.simulatedSeconds) << ",\"totalSeconds\":" << jsonNumber(p.totalSeconds)
          << ",\"step\":" << p.step << ",\"dt\":" << jsonNumber(p.lastTimeStep) << ",\"elapsed\":" << jsonNumber(p.wallSeconds)
          << ",\"eta\":" << jsonNumber(eta) << ",\"raining\":" << (p.raining ? "true" : "false") << ",\"threads\":" << threads << "}";
        return o.str();
    }

    std::string browserDoneJson(const ErosionSimulation& sim, const std::string& terrain, const std::string& outputDir)
    {
        const SimulationStatistics& st = sim.statistics();
        std::ostringstream o;
        o << "{\"state\":\"gotovo\",\"terrain\":" << jsonString(terrain) << ",\"fraction\":1"
          << ",\"aborted\":" << (st.aborted ? "true" : "false") << ",\"steps\":" << st.steps
          << ",\"simulatedSeconds\":" << jsonNumber(st.simulatedSeconds) << ",\"wallSeconds\":" << jsonNumber(st.wallSeconds)
          << ",\"erodedVolume\":" << jsonNumber(st.netLoweredVolume) << ",\"depositedVolume\":" << jsonNumber(st.netRaisedVolume)
          << ",\"maxLowering\":" << jsonNumber(st.maxLowering) << ",\"maxRaise\":" << jsonNumber(st.maxRaise)
          << ",\"outputDir\":" << jsonString(pathToUtf8(fs::absolute(pathFromUtf8(outputDir)))) << "}";
        return o.str();
    }

    void printResults(std::ostream& out, const Job& job, const ErosionSimulation& sim, const ExportResult& ex)
    {
        const SimulationStatistics& st = sim.statistics();
        section(out, "REZULTATI");
        out << "Ulaz: " << job.inputPath << "\n"
            << "Izlaz: " << ex.erodedPng << "\n\n"
            << "Simulirano vrijeme: " << num(st.simulatedSeconds / 3600.0) << " h (" << num(job.config.rainfall.durationHours)
            << " h kiše + " << num(job.config.runoffHours) << " h oticanja)\n"
            << "Vrijeme izvršavanja: " << fixed(st.wallSeconds, 2) << " s (" << st.steps << " vremenskih koraka, dt "
            << num(st.minTimeStep, 3) << " .. " << num(st.maxTimeStep, 3) << " s)\n";
        if (!st.localTimeStepping)
        {
            static const char* names[SimulationStatistics::kPhaseCount] = {"kiša", "protoci (cijevi)", "voda i brzina",
                                                                            "erozija", "transport sedimenta", "gubici"};
            out << "Vrijeme po fazama:";
            for (int k = 0; k < SimulationStatistics::kPhaseCount; ++k)
                if (st.phaseSeconds[k] >= 0.005)
                    out << (k ? ", " : " ") << names[k] << " " << fixed(st.phaseSeconds[k], 2) << " s";
            out << "\n";
        }
        out << "\n"
            << "Ukupno erodirani materijal: " << fixed(st.grossErodedVolume, 2) << " m3 (zbir svih događaja erozije)\n"
            << "Ukupno istaloženi materijal: " << fixed(st.grossDepositedVolume + st.settledAtEndVolume, 2)
            << " m3 (uključujući " << fixed(st.settledAtEndVolume, 2) << " m3 istaloženo na kraju)\n"
            << "Neto promjena terena: " << fixed(st.netLoweredVolume, 2) << " m3 snižen, " << fixed(st.netRaisedVolume, 2)
            << " m3 podignut\n"
            << "Najveća promjena visine: -" << num(st.maxLowering, 4) << " m (erozija) / +" << num(st.maxRaise, 4)
            << " m (taloženje)\n"
            << "Ćelija promijenjeno za više od 1 mm: " << st.cellsChangedMoreThan1mm << "\n"
            << "Greška bilansa vode: " << sci(st.waterBalanceError()) << " m3 (relativno " << sci(st.waterBalanceRelativeError())
            << ")\n"
            << "Greška bilansa materijala: " << sci(st.materialBalanceError) << " m3 (relativno "
            << sci(st.materialBalanceRelativeError()) << ")\n"
            << "Najveća dubina vode / brzina: " << num(st.peakWaterDepth, 4) << " m / " << num(st.peakSpeed, 4) << " m/s\n"
            << "Voda preostala na terenu: " << fixed(st.finalWaterVolume, 2) << " m3, otjecanje preko ruba: "
            << fixed(st.boundaryWaterOutflow, 2) << " m3\n";
        if (!ex.warnings.empty())
        {
            out << "\nUPOZORENJA:\n";
            for (const auto& w : ex.warnings)
                out << "  - " << w << "\n";
        }
        out << "\nFajlovi su zapisani u " << pathToUtf8(std::filesystem::absolute(pathFromUtf8(job.outputDirectory))) << ":\n";
        for (const auto& f : ex.files)
            out << "  " << pathToUtf8(pathFromUtf8(f).filename()) << "\n";
        out << "  simulation_report.txt\n  simulation_report.json\n";
        out << (st.aborted ? "\nSimulacija je PREKINUTA: " + st.abortReason + "\n" : "\nRezultat je uspješno sačuvan.\n");
    }

    // Izlaz programa: erodirani teren (i original za poređenje) u prozoru renderera. Vraća se kad se prozor zatvori.
    void showInRenderer(std::ostream& out, const Job& job, const ErosionSimulation& sim)
    {
        if (!viewer::rendererAvailable())
        {
            out << "\nPrikaz kroz renderer nije dostupan: " << viewer::showErodedTerrain({}) << ".\n";
            return;
        }
        viewer::ErodedTerrainView view;
        view.name = baseNameOf(job.inputPath);
        view.width = sim.state().width;
        view.height = sim.state().height;
        view.cellSizeMeters = job.scale.cellSizeMeters;
        const auto toFloat = [](const Grid2D<double>& g) { return std::vector<float>(g.values().begin(), g.values().end()); };
        view.originalMeters = toFloat(sim.initialTerrain());
        view.erodedMeters = toFloat(sim.state().terrain);
        view.waterDepthMeters = toFloat(sim.state().water);
        view.velocityX = toFloat(sim.state().velocityX);
        view.velocityY = toFloat(sim.state().velocityY);
        view.waterMaxDepthMeters = toFloat(sim.state().maxWaterDepth);
        view.runtimeDirectory = rendererRuntimeDirectory();
        // Opciona tekstura terena pored height mape: <ime>.tekstura.png / .jpg (npr. satelitski snimak istog područja).
        for (const char* ext : {".tekstura.png", ".tekstura.jpg", ".tekstura.jpeg"})
        {
            std::filesystem::path candidate = pathFromUtf8(job.inputPath);
            candidate.replace_extension();
            candidate += ext;
            std::error_code ec;
            if (std::filesystem::is_regular_file(candidate, ec))
            {
                view.texturePath = pathToUtf8(std::filesystem::absolute(candidate, ec));
                out << "Tekstura terena: " << view.texturePath << "\n";
                break;
            }
        }
        if (view.runtimeDirectory.empty())
        {
            out << "\n  ! Prikaz kroz renderer nije moguć: nije pronađen folder renderer/ (shaderi) pored programa.\n"
                   "    Ponovo izgradite projekat (CMake ga kopira pri svakom buildu).\n";
            return;
        }
        out << "\nOtvaram renderer sa erodiranim terenom (crveno = erozija).\n"
               "Dugmad na vrhu prozora: teren prije / poslije erozije i crvena oznaka erozije.\n"
               "Kamera: WASD + miš, TAB oslobađa miš, X sakriva panel. Zatvorite prozor za nastavak.\n"
            << std::flush;
        const std::string error = viewer::showErodedTerrain(view);
        if (error.empty())
            out << "Prozor renderera je zatvoren.\n";
        else
            out << "\n  ! Prikaz kroz renderer nije uspio: " << error << ".\n    Rezultati su sačuvani u fajlovima (vidi iznad).\n";
    }

    // Učitavanje + simulacija + izvoz + prikaz. Vraća izlazni kod (0 = uspjeh).
    // browser != nullptr: napredak se šalje i stranici birača (traka napretka u pregledniku).
    int runJob(Job job, const Heightmap& map, const RasterInfo& info, std::ostream& out, TerrainReceiver* browser = nullptr)
    {
        if (job.outputDirectory.empty())
            job.outputDirectory = defaultOutputDirectory(job.inputPath);
        const std::string terrainName = baseNameOf(job.inputPath);

        out << "\nPokrećem simulaciju (" << (browser ? "napredak se prati u pregledniku" : "napredak se osvježava svakih nekoliko sekundi")
            << "; prekid: Ctrl+C)...\n\n";
        std::optional<ErosionSimulation> sim;
        try
        {
            sim.emplace(map, job.config);
            ProgressCallback progress = consoleProgress(out);
            if (browser)
            {
#ifdef _OPENMP
                const int threads = omp_get_max_threads();
#else
                const int threads = 1;
#endif
                progress = [console = std::move(progress), browser, terrainName, threads](const SimulationProgress& p) {
                    browser->setProgress(browserProgressJson(p, terrainName, threads));
                    if (p.milestone) // u konzoli ostaju samo trajni redovi (svakih 5 %), detalji su u pregledniku
                        console(p);
                };
                browser->setProgress(browserState("radi", terrainName, "Pripremam simulaciju..."));
            }
            // U pregledniku se napredak osvježava svakih pola sekunde, u konzoli je dovoljno svake 3 s.
            sim->run(progress, 20, browser ? 0.5 : 3.0);
        }
        catch (const std::exception& e)
        {
            out << "\nGREŠKA: simulacija nije uspjela: " << e.what() << "\n";
            if (browser)
                browser->setProgress(browserState("greska", terrainName, std::string("simulacija nije uspjela: ") + e.what()));
            return 3;
        }
        if (browser)
            browser->setProgress(browserState("izvoz", terrainName, "Upisujem rezultate..."));
        out << (sim->statistics().aborted ? "\nSimulacija je prekinuta!\n" : "\nSimulacija je završena!\n");

        RunDescription run;
        run.inputPath = job.inputPath;
        run.raster = info;
        run.scale = job.scale;
        run.inverted = false; // birač terena uvijek pravi crno = najniže
        run.config = job.config;
        run.programVersion = kProgramVersion;
        ExportOptions options;
        options.outputDirectory = job.outputDirectory;
        options.baseName = baseNameOf(job.inputPath);
        options.writeCsv = job.writeCsv;
        try
        {
            out << "Upisujem rezultate...\n";
            const ExportResult ex = exportResults(options, run, *sim);
            printResults(out, job, *sim, ex);
            if (browser)
                browser->setProgress(browserDoneJson(*sim, terrainName, job.outputDirectory));
        }
        catch (const std::exception& e)
        {
            out << "\nGREŠKA: izvoz rezultata nije uspio: " << e.what() << "\n";
            if (browser)
                browser->setProgress(browserState("greska", terrainName, std::string("izvoz rezultata nije uspio: ") + e.what()));
            return 4;
        }
        if (job.render)
            showInRenderer(out, job, *sim);
        return sim->statistics().aborted ? 3 : 0;
    }

    // ------------------------------------------------------------------ interaktivni način
    // Teren primljen iz birača: učita sliku, njene metapodatke (skala terena) i padavine s oblakom (sve uneseno u
    // pregledniku), pa pokrene simulaciju. Vraća false ako je korisnik zatvorio ulaz (EOF).
    bool interactiveSession(std::ostream& out, const std::string& terrainPath, TerrainReceiver* browser)
    {
        Job job;
        job.inputPath = terrainPath;
        // Ako se teren ne može pripremiti (svaki rani `return` ispod), stranica to dobija kao grešku.
        struct BrowserFailure
        {
            TerrainReceiver* browser;
            std::string terrain;
            bool started = false;
            ~BrowserFailure()
            {
                if (browser && !started)
                    browser->setProgress(browserState("greska", terrain, "teren ili padavine nisu upotrebljivi – detalji su u konzoli"));
            }
        } failure{browser, baseNameOf(terrainPath)};
        if (browser)
            browser->setProgress(browserState("radi", failure.terrain, "Učitavam teren..."));
        out << "\nUčitavam teren...\n";
        LoadedRaster raster;
        try
        {
            raster = loadRaster(terrainPath);
        }
        catch (const std::exception& e)
        {
            out << "  ! Teren nije učitan: " << e.what() << "\n";
            return true;
        }
        const RasterInfo info = raster.info;
        printRasterInfo(out, info);

        // Skala terena dolazi isključivo iz metapodataka birača (stvarne visine i razmjera).
        section(out, "TEREN");
        const auto meta = findTerrainMetadata(out, job.inputPath, info, {});
        if (!meta)
        {
            out << "  ! Teren nema upotrebljive metapodatke (" << pathToUtf8(terrainMetadataSidecar(pathFromUtf8(terrainPath)).filename())
                << "); odaberite teren ponovo na karti.\n";
            return true;
        }
        job.scale = meta->scale;
        if (const std::string problem = job.scale.validate(); !problem.empty())
        {
            out << "  ! " << problem << "\n";
            return true;
        }

        // 3) kiša i oblak – uneseni u pregledniku (<ime>.kisa.json), u konzoli se ništa ne pita
        section(out, "KIŠA I OBLAK (iz preglednika)");
        try
        {
            const RainSettings rain = loadRainSettings(rainSettingsSidecar(pathFromUtf8(terrainPath)));
            if (const std::string areaProblem = applyRainSettings(rain, job.config, info.width, info.height); !areaProblem.empty())
            {
                out << "  ! " << areaProblem << "\n";
                return true;
            }
        }
        catch (const std::exception& e)
        {
            out << "  ! Podaci o padavinama nisu upotrebljivi: " << e.what() << "\n";
            return true;
        }
        out << "Kiša: " << num(job.config.rainfall.totalMillimeters) << " L/m2 za " << num(job.config.rainfall.durationHours)
            << " h (" << num(job.config.rainfall.intensityMillimetersPerHour()) << " mm/h), oblak: " << job.config.rainArea.describe()
            << "\n";
        if (!job.config.erosionMask.empty())
            out << "Četkica erozije: " << job.config.erosionMaskCells() << " ćelija (erozija samo u obojenom dijelu)\n";

        const std::string problem = job.config.validate();
        if (!problem.empty())
        {
            out << "  ! " << problem << "\n";
            return true;
        }

        const Heightmap map = makeHeightmap(raster.normalized, job.scale, false, baseNameOf(job.inputPath));
        printSummary(out, job, info);
        failure.started = true;
        runJob(job, map, info, out, browser); // pokrenuto dugmetom „Pokreni simulaciju“ u pregledniku

        return true;
    }

    int interactive()
    {
        Prompter ask(std::cin, std::cout);
        printBanner(std::cout);
        // Lokalni server za birač radi u pozadinskoj dretvi dok je program otvoren: stranica preko njega šalje
        // teren i prati napredak simulacije, i dok glavna dretva računa.
        TerrainReceiver server;
        while (true)
        {
            std::cout << "\n[1] Odaberi teren na karti (otvara preglednik)\n[2] Izlaz\n\n";
            const auto choice = ask.readLine("Odaberite opciju:");
            if (!choice)
                return 0;
            const std::string c = console::trim(*choice);
            if (c == "1")
            {
                const auto html = findPickerHtml();
                if (!html)
                {
                    std::cout << "  ! Nije pronađen tools/terrain_picker.html (tražen u folderu programa i tekućem folderu).\n"
                                 "    Pokrenite program iz foldera projekta.\n";
                    continue;
                }
                if (!server.running())
                {
                    if (const std::string error = server.start(*html); !error.empty())
                    {
                        std::cout << "\n  ! Lokalni server za birač terena nije pokrenut (" << error << ").\n";
                        continue;
                    }
                    server.startBackground();
                }
                const bool pageOpened = openUrl(server.url());
                std::cout << "\n" << (pageOpened ? "Otvaram birač terena u pregledniku:" : "  ! Preglednik se nije otvorio automatski. Otvorite ovu adresu:")
                          << "\n  " << server.url() << "\n\n"
                          << "Odaberite područje i kliknite „Generiši teren“, pa na pregledu terena nacrtajte oblak, upišite\n"
                          << "padavine i kliknite „Pokreni simulaciju“ – sve stiže u program automatski, a napredak\n"
                          << "simulacije se prikazuje na istoj stranici.\n";
                while (true) // nakon simulacije u istoj kartici može se odmah odabrati sljedeći teren
                {
                    bool eof = false;
                    const auto received = receiveFromBrowser(ask, std::cout, server, eof);
                    if (eof)
                        return 0;
                    if (!received)
                        break;
                    server.setBusy(true);
                    const bool more = interactiveSession(std::cout, *received, &server);
                    server.setBusy(false);
                    if (!more)
                        return 0;
                    std::cout << "\nU pregledniku možete odabrati sljedeći teren (ili pritisnite Enter za povratak u meni).\n";
                }
            }
            else if (c == "2" || c == "q" || c == "exit" || c == "izlaz")
            {
                std::cout << "Doviđenja.\n";
                return 0;
            }
            else
                std::cout << "  ! Nepoznata opcija \"" << c << "\". Odaberite 1 ili 2.\n";
        }
    }

    // ------------------------------------------------------------------ komandna linija
    void printHelp(std::ostream& out)
    {
        const SimulationConfig d;
        out << kProgramVersion << "\n\n"
            << "Upotreba:\n"
            << "  prs_erosion                          interaktivni meni (teren se bira na karti u pregledniku)\n"
            << "  prs_erosion --input FAJL --rain MM --hours H [opcije]\n\n"
            << "Obavezno u načinu komandne linije:\n"
            << "  --input FAJL        teren iz birača terena (npr. tereni/<ime>.png); uz njega mora postojati\n"
            << "                      <ime>.terrain.json sa skalom terena (nema ručnog unosa skale)\n"
            << "  --rain MM           ukupna količina kiše u L/m2 (= mm), >= 0\n"
            << "  --hours H           trajanje kiše u satima, > 0\n"
            << "  (ili umjesto --rain/--hours) --rain-config F   padavine i oblak iz birača terena (<ime>.kisa.json)\n\n"
            << "Teren:\n"
            << "  --terrain-json F    metapodaci terena iz birača (zadano: <ime slike>.terrain.json pored slike)\n\n"
            << "Kiša:\n"
            << "  --rain-config F     <ime>.kisa.json iz birača: količina, trajanje, oticanje, rubni uslov i oblak\n"
            << "  --cloud OBLIK:x0,y0,x1,y1  oblak (kiša samo ispod njega); OBLIK = ellipse/elipsa ili rectangle/pravougaonik,\n"
            << "                      koordinate u pikselima height mape (okvir oblaka); zadano: kiša na cijelu mapu\n\n"
            << "Simulacija:\n"
            << "  --runoff H          period oticanja nakon kiše, bez padavina (sati) [zadano 0]\n"
            << "  --boundary B        closed | open (ili zatvoren | otvoren)  [zadano closed]\n"
            << "  --manning N         Manningov koeficijent hrapavosti n [zadano " << d.flow.manningN << "]\n"
            << "  --infiltration R    brzina infiltracije (mm/h)     [zadano 0]\n"
            << "  --evaporation R     brzina isparavanja (mm/h)      [zadano 0]\n"
            << "  --kc K              koeficijent kapaciteta Kc (s/m) [zadano " << d.erosion.capacityCoefficient << "]\n"
            << "  --ks K              brzina rastvaranja Ks (1/s)    [zadano " << d.erosion.dissolvingRate << "]\n"
            << "  --kd K              brzina taloženja Kd (1/s)      [zadano " << d.erosion.depositionRate << "]\n"
            << "  --max-concentration C  gornja granica koncentracije [zadano " << d.erosion.maxConcentration << "]\n"
            << "  --min-slope S       donja granica sin(alfa)        [zadano " << d.erosion.minimumSlope << "]\n"
            << "  --erodible-depth M  debljina erodibilnog sloja (m), 0 = neograničeno [zadano " << d.erosion.erodibleDepthMeters << "]\n"
            << "  --no-erosion        samo tok vode\n"
            << "  --no-settle         ne taloži preostali suspendovani sediment na kraju\n"
            << "  --courant C         Courantov broj (0, 1]          [zadano " << d.flow.courantNumber << "]\n"
            << "  --max-dt S          najveći vremenski korak (s)    [zadano " << d.flow.maxTimeStepSeconds << "]\n"
            << "  --max-froude F      granica brzine vode u Froudeovim brojevima, 0 = bez granice [zadano " << d.flow.maxFroudeNumber << "]\n"
            << "  --wave-depth-cap H  dubina (m) iznad koje se brzina talasa ne povećava, 0 = bez granice [zadano " << d.flow.waveDepthCapMeters << "]\n"
            << "  --local-dt          PROTOTIP: lokalni vremenski korak po blokovima (voda i sediment se čuvaju)\n"
            << "  --lts-block N       veličina bloka u ćelijama      [zadano " << d.localStepping.blockSize << "]\n"
            << "  --lts-levels K      najveći nivo (korak bloka do 2^K puta finiji) [zadano " << d.localStepping.maxLevel << "]\n\n"
            << "Izlaz:\n"
            << "  --out FOLDER        izlazni folder                 [zadano output/<ime ulaza>]\n"
            << "  --csv               dodatno upiši erodirane visine kao CSV (17 značajnih cifara)\n"
            << "  --no-render         ne otvaraj renderer na kraju (samo fajlovi; za skripte)\n"
            << "  --help, --version\n\n"
            << "Izlazni kodovi: 0 uspjeh, 1 neispravni argumenti, 2 heightmapa nije učitana, 3 simulacija nije uspjela/prekinuta, 4 izvoz nije uspio.\n";
    }

    struct CommandLine
    {
        Job job;
        bool help = false;
        bool version = false;
        bool rainGiven = false;
        bool hoursGiven = false;
        bool cloudGiven = false; // --cloud (ima prednost pred oblakom iz --rain-config)
        double localBlock = 16.0;  // --lts-block (cijeli broj)
        double localLevels = 6.0;  // --lts-levels (cijeli broj)
    };

    // Vraća poruku greške ili prazan string.
    std::string parseCommandLine(const std::vector<std::string>& args, CommandLine& cl)
    {
        Job& job = cl.job;
        const std::map<std::string, double*> numbers = {
            {"--rain", &job.config.rainfall.totalMillimeters},
            {"--hours", &job.config.rainfall.durationHours},
            {"--runoff", &job.config.runoffHours},
            {"--manning", &job.config.flow.manningN},
            {"--infiltration", &job.config.flow.infiltrationMillimetersPerHour},
            {"--evaporation", &job.config.flow.evaporationMillimetersPerHour},
            {"--kc", &job.config.erosion.capacityCoefficient},
            {"--ks", &job.config.erosion.dissolvingRate},
            {"--kd", &job.config.erosion.depositionRate},
            {"--max-concentration", &job.config.erosion.maxConcentration},
            {"--min-slope", &job.config.erosion.minimumSlope},
            {"--erodible-depth", &job.config.erosion.erodibleDepthMeters},
            {"--courant", &job.config.flow.courantNumber},
            {"--max-dt", &job.config.flow.maxTimeStepSeconds},
            {"--max-froude", &job.config.flow.maxFroudeNumber},
            {"--wave-depth-cap", &job.config.flow.waveDepthCapMeters},
            {"--lts-block", &cl.localBlock},
            {"--lts-levels", &cl.localLevels},
        };
        for (std::size_t i = 1; i < args.size(); ++i)
        {
            const std::string& a = args[i];
            const auto needValue = [&]() -> std::optional<std::string> {
                if (i + 1 >= args.size())
                    return std::nullopt;
                return args[++i];
            };
            if (a == "--help" || a == "-h" || a == "/?")
                cl.help = true;
            else if (a == "--version")
                cl.version = true;
            else if (a == "--no-render")
                job.render = false;
            else if (a == "--cell" || a == "--min" || a == "--max" || a == "--invert")
                return "Opcija " + a + " više ne postoji: skala terena dolazi iz metapodataka birača terena (<ime>.terrain.json).";
            else if (a == "--csv")
                job.writeCsv = true;
            else if (a == "--local-dt")
                job.config.localStepping.enabled = true;
            else if (a == "--no-erosion")
                job.config.erosion.enabled = false;
            else if (a == "--no-settle")
                job.config.erosion.settleSuspendedSedimentAtEnd = false;
            else if (a == "--cloud")
            {
                const auto v = needValue();
                if (!v)
                    return "Opcija --cloud traži vrijednost (npr. ellipse:10,20,200,150).";
                const std::size_t colon = v->find(':');
                const auto shape = parseRainShape(colon == std::string::npos ? *v : v->substr(0, colon));
                if (!shape)
                    return "--cloud: nepoznat oblik (ellipse/elipsa, rectangle/pravougaonik, everywhere/cijela).";
                job.config.rainArea = RainArea{};
                job.config.rainArea.shape = *shape;
                if (*shape != RainArea::Shape::Everywhere)
                {
                    double c[4] = {};
                    std::string rest = colon == std::string::npos ? std::string{} : v->substr(colon + 1);
                    for (int k = 0; k < 4; ++k)
                    {
                        const std::size_t comma = rest.find(k < 3 ? ',' : '\0');
                        const auto value = console::parseNumber(rest.substr(0, comma));
                        if (!value)
                            return "--cloud: koordinate moraju biti 4 broja x0,y0,x1,y1 (npr. ellipse:10,20,200,150).";
                        c[k] = *value;
                        rest = comma == std::string::npos ? std::string{} : rest.substr(comma + 1);
                    }
                    job.config.rainArea.x0 = c[0];
                    job.config.rainArea.y0 = c[1];
                    job.config.rainArea.x1 = c[2];
                    job.config.rainArea.y1 = c[3];
                }
                cl.cloudGiven = true;
            }
            else if (a == "--input" || a == "--out" || a == "--boundary" || a == "--terrain-json" || a == "--rain-config")
            {
                const auto v = needValue();
                if (!v)
                    return "Opcija " + a + " traži vrijednost.";
                if (a == "--input")
                    job.inputPath = console::stripQuotes(*v);
                else if (a == "--out")
                    job.outputDirectory = console::stripQuotes(*v);
                else if (a == "--terrain-json")
                    job.terrainJson = console::stripQuotes(*v);
                else if (a == "--rain-config")
                    job.rainJson = console::stripQuotes(*v);
                else if (*v == "closed" || *v == "zatvoren")
                    job.config.flow.boundary = BoundaryCondition::Closed;
                else if (*v == "open" || *v == "otvoren")
                    job.config.flow.boundary = BoundaryCondition::Open;
                else
                    return "--boundary mora biti closed/zatvoren ili open/otvoren.";
            }
            else if (const auto it = numbers.find(a); it != numbers.end())
            {
                const auto v = needValue();
                if (!v)
                    return "Opcija " + a + " traži brojnu vrijednost.";
                const auto parsed = console::parseNumber(*v);
                if (!parsed)
                    return "Neispravan broj za " + a + ": \"" + *v + "\"";
                *it->second = *parsed;
                cl.rainGiven |= (a == "--rain");
                cl.hoursGiven |= (a == "--hours");
            }
            else
                return "Nepoznata opcija: " + a + " (pogledajte --help)";
        }
        job.config.localStepping.blockSize = static_cast<int>(std::lround(cl.localBlock));
        job.config.localStepping.maxLevel = static_cast<int>(std::lround(cl.localLevels));
        return {};
    }

    int commandLineMode(const std::vector<std::string>& args)
    {
        CommandLine cl;
        const std::string error = parseCommandLine(args, cl);
        if (!error.empty())
        {
            std::cerr << "GREŠKA: " << error << "\n";
            return 1;
        }
        if (cl.help)
        {
            printHelp(std::cout);
            return 0;
        }
        if (cl.version)
        {
            std::cout << kProgramVersion << "\n";
            return 0;
        }
        Job& job = cl.job;
        if (job.inputPath.empty() || (job.rainJson.empty() && (!cl.rainGiven || !cl.hoursGiven)))
        {
            std::cerr << "GREŠKA: komandna linija traži --input i --rain s --hours (ili --rain-config), ili pokrenite program bez argumenata.\n";
            return 1;
        }
        if (const auto rainProblem = validateRainfallInput(job.config.rainfall.totalMillimeters, job.config.rainfall.durationHours))
        {
            std::cerr << "GREŠKA: " << *rainProblem << "\n";
            return 1;
        }
        if (const std::string configProblem = job.config.validate(); !configProblem.empty())
        {
            std::cerr << "GREŠKA: " << configProblem << "\n";
            return 1;
        }

        printBanner(std::cout);
        std::cout << "\nUčitavam heightmapu: " << job.inputPath << "\n";
        LoadedRaster raster;
        try
        {
            raster = loadRaster(job.inputPath);
        }
        catch (const std::exception& e)
        {
            std::cerr << "GREŠKA: " << e.what() << "\n";
            return 2;
        }
        const RasterInfo info = raster.info;
        printRasterInfo(std::cout, info);

        // Padavine i oblak iz birača (--rain-config); --rain, --hours i --cloud iz komandne linije imaju prednost.
        if (!job.rainJson.empty())
        {
            try
            {
                const RainSettings rain = loadRainSettings(pathFromUtf8(job.rainJson));
                const SimulationConfig given = job.config;
                applyRainSettings(rain, job.config, info.width, info.height);
                if (cl.rainGiven)
                    job.config.rainfall.totalMillimeters = given.rainfall.totalMillimeters;
                if (cl.hoursGiven)
                    job.config.rainfall.durationHours = given.rainfall.durationHours;
                if (cl.cloudGiven)
                    job.config.rainArea = given.rainArea;
            }
            catch (const std::exception& e)
            {
                std::cerr << "GREŠKA: " << e.what() << "\n";
                return 1;
            }
        }
        if (const std::string areaProblem = job.config.rainArea.validate(info.width, info.height); !areaProblem.empty())
        {
            std::cerr << "GREŠKA: " << areaProblem << "\n";
            return 1;
        }

        // Skala terena dolazi isključivo iz metapodataka birača terena (--terrain-json ili <ime>.terrain.json pored slike).
        std::string metaError;
        const auto meta = findTerrainMetadata(std::cout, job.inputPath, info, job.terrainJson, &metaError);
        if (!meta)
        {
            std::cerr << "GREŠKA: " << (metaError.empty() ? "uz teren nema upotrebljivih metapodataka (" +
                                                                 pathToUtf8(terrainMetadataSidecar(pathFromUtf8(job.inputPath)).filename()) +
                                                                 "); teren odaberite na karti (prs_erosion bez argumenata)"
                                                           : metaError)
                      << "\n";
            return 1;
        }
        job.scale = meta->scale;
        if (const std::string scaleProblem = job.scale.validate(); !scaleProblem.empty())
        {
            std::cerr << "GREŠKA: " << scaleProblem << "\n";
            return 1;
        }
        const Heightmap map = makeHeightmap(raster.normalized, job.scale, false, baseNameOf(job.inputPath));
        printSummary(std::cout, job, info);
        return runJob(job, map, info, std::cout);
    }

    // Argumenti kao UTF-8 (na Windowsu iz UTF-16 komandne linije, da rade i putanje s dijakriticima).
    std::vector<std::string> utf8Arguments(int argc, char** argv)
    {
        std::vector<std::string> args;
#if defined(_WIN32)
        int count = 0;
        LPWSTR* wide = CommandLineToArgvW(GetCommandLineW(), &count);
        if (wide)
        {
            for (int i = 0; i < count; ++i)
            {
                const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, nullptr, 0, nullptr, nullptr);
                std::string s(bytes > 0 ? static_cast<std::size_t>(bytes - 1) : 0u, '\0');
                if (bytes > 1)
                    WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, s.data(), bytes, nullptr, nullptr);
                args.push_back(std::move(s));
            }
            LocalFree(wide);
            return args;
        }
#endif
        for (int i = 0; i < argc; ++i)
            args.emplace_back(argv[i]);
        return args;
    }
}

int main(int argc, char** argv)
{
#if defined(_WIN32)
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif
    try
    {
        const std::vector<std::string> args = utf8Arguments(argc, argv);
        if (args.size() > 1)
            return commandLineMode(args);
        return interactive();
    }
    catch (const std::exception& e)
    {
        std::cerr << "Neočekivana greška: " << e.what() << "\n";
        return 5;
    }
}
