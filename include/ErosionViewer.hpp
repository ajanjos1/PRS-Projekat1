#pragma once
// Prikaz rezultata erozije kroz OpenGL renderer (bazman11/opengl-forward-renderer-erosion).
//
// Ovaj interfejs namjerno koristi samo standardne tipove: main.cpp ne vidi ni OpenGL ni renderer, a program se
// može izgraditi i bez renderera (PRS_WITH_RENDERER=OFF) – tada showErodedTerrain samo vrati razlog.
#include <string>
#include <vector>

namespace prs::viewer
{
    struct ErodedTerrainView
    {
        std::string name;                 // naziv terena (naslov prozora i panel)
        int width = 0;                    // broj ćelija po x (kolone slike)
        int height = 0;                   // broj ćelija po y (redovi slike, red 0 = sjever)
        double cellSizeMeters = 1.0;      // l [m]
        std::vector<float> originalMeters; // teren prije simulacije b0 [m], red po red (width * height)
        std::vector<float> erodedMeters;   // teren nakon simulacije b [m]
        std::vector<float> waterDepthMeters;     // opciono: dubina vode na kraju simulacije [m] (prazno = nema)
        std::vector<float> velocityX, velocityY; // opciono: brzina vode na kraju [m/s] (x = istok, y = jug)
        std::vector<float> waterMaxDepthMeters; // opciono: najveća dubina vode [m] (prazno = nema)
        std::string runtimeDirectory;     // folder sa assets/shaders, assets/textures i config/settings.json renderera
        std::string texturePath;          // opciono: slika koja se odmah stavi na teren (npr. <ime>.tekstura.png); apsolutna putanja
    };

    // true ako je program izgrađen s rendererom.
    bool rendererAvailable();

    // Otvara prozor renderera sa erodiranim terenom i vraća se kad ga korisnik zatvori.
    // Vraća prazan string ako je sve u redu, inače opis greške (na bosanskom).
    std::string showErodedTerrain(const ErodedTerrainView& view);
}
