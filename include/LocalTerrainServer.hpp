#pragma once
// TerrainReceiver – mali lokalni HTTP server preko kojeg birač terena (tools/terrain_picker.html) šalje
// height mapu i metapodatke direktno programu, bez ručnog preuzimanja fajlova.
//
//   1. start(html): sluša samo na 127.0.0.1 (nije dostupan s mreže), port bira operativni sistem.
//   2. Program otvori url() u pregledniku: http://127.0.0.1:<port>/?token=<nasumični token>.
//      GET /  vraća stranicu birača; ona prepozna token i nakon „Generiši teren“ pošalje:
//      POST /upload/png?token=..&name=..   (tijelo = 16-bitni PNG)
//      POST /upload/json?token=..          (tijelo = .terrain.json)
//      POST /upload/rain?token=..          (tijelo = .kisa.json: padavine i oblak, unose se na stranici)
//   3. Program u petlji zove poll() (ili pozadinsku dretvu startBackground()); kad complete() postane true,
//      take() vraća primljene podatke.
//   4. Za vrijeme simulacije program javlja napredak sa setProgress(json); stranica ga čita sa
//      GET /progress?token=..  i prikazuje traku napretka. Dok je setBusy(true), novi upload se odbija (409).
//
// Zaštita: upload bez ispravnog tokena se odbija (403), kao i zahtjev čije Host zaglavlje nije 127.0.0.1/localhost
// (zaštita od DNS rebinding napada). Server je namjerno jednostavan: obrađuje jedan zahtjev po pozivu poll().
// U interaktivnom načinu poll() zove jedna pozadinska dretva (startBackground), da stranica dobija odgovore i dok
// glavna dretva računa simulaciju; zajednički podaci su zaštićeni mutexom.

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace prs
{
    struct ReceivedTerrain
    {
        std::string name;               // osnovno ime fajla (npr. teren_N43.707_E018.266_512x512), očišćeno
        std::vector<std::uint8_t> png;  // 16-bitni PNG
        std::string json;               // sadržaj .terrain.json (već provjeren parserom metapodataka)
        std::string rain;               // sadržaj .kisa.json (padavine i oblak, već provjereno)
    };

    class TerrainReceiver
    {
    public:
        TerrainReceiver() = default;
        ~TerrainReceiver();
        TerrainReceiver(const TerrainReceiver&) = delete;
        TerrainReceiver& operator=(const TerrainReceiver&) = delete;

        // Pokreće server. port 0 = slobodan port po izboru sistema. Vraća prazan string ili opis greške.
        std::string start(const std::filesystem::path& htmlFile, int port = 0);
        void stop();
        bool running() const { return _listen >= 0; }

        int port() const { return _port; }
        const std::string& token() const { return _token; }
        std::string url() const;

        // Čeka najviše timeoutMs na jedan zahtjev i obradi ga. Vraća true ako je obrađen neki zahtjev.
        bool poll(int timeoutMs);

        // Pozadinska dretva koja u petlji zove poll(); zaustavlja je stop() (ili destruktor).
        void startBackground();

        bool complete() const;
        ReceivedTerrain take();

        // Napredak simulacije za stranicu (JSON objekat, vraća ga GET /progress) i zastavica "simulacija u toku".
        void setProgress(std::string json);
        void setBusy(bool busy);

        // Posljednja poruka o odbijenom zahtjevu (za ispis/testove).
        std::string lastMessage() const;

    private:
        std::intptr_t _listen = -1;
        int _port = 0;
        std::string _token;
        std::filesystem::path _html;
        std::string _name;
        std::vector<std::uint8_t> _png;
        std::string _json;
        std::string _rain;
        std::string _lastMessage;
        std::string _progress = "{\"state\":\"ceka\"}";
        bool _busy = false;
        mutable std::mutex _mutex;      // štiti sva polja iznad (_name … _busy)
        std::thread _pump;              // pozadinska dretva (startBackground)
        std::atomic<bool> _pumpStop{false};

        bool completeLocked() const { return !_png.empty() && !_json.empty() && !_rain.empty(); }
    };

    // Ime fajla iz preglednika svedeno na [A-Za-z0-9._-] (najviše 120 znakova); prazno -> "teren".
    std::string sanitizeTerrainName(const std::string& name);
}
