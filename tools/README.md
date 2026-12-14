# tools/

## terrain_picker.html – birač terena na karti

Samostalna HTML stranica (bez servera i instalacije): odaberi dio Zemlje na karti, a ona napravi
16-bitnu height mapu i `.terrain.json` sa stvarnom razmjerom (veličina ćelije, najniža i najviša visina u metrima).
`prs_erosion` ih zajedno učita.

Otvara se iz programa (meni **[1] Odaberi teren na karti**): program je servira sa svog lokalnog servera
(`http://127.0.0.1:<port>/?token=...`, vidi `include/LocalTerrainServer.hpp`). Nakon „Generiši teren“ stranica prikaže
sjenčeni pregled terena na kojem se **mišem crta oblak** (elipsa, pravougaonik ili cijela mapa – kiša pada samo ispod
njega) i unose padavine (količina, trajanje, oticanje, rubni uslov). „Pokreni simulaciju“ šalje programu PNG,
`.terrain.json` i `.kisa.json` (padavine i oblak u pikselima slike), a program odmah pokreće simulaciju. Otvorena
dvoklikom (kao fajl) radi samostalno – tada se sva tri fajla preuzimaju ručno (`--rain-config <ime>.kisa.json`). Potreban je internet i noviji
Chrome, Edge ili Firefox (koristi `CompressionStream` i `createImageBitmap`).

- Visine: AWS Terrain Tiles (Mapzen), Terrarium, https://registry.opendata.aws/terrain-tiles/
  (SRTM data courtesy of the U.S. Geological Survey; Produced using Copernicus data and information funded by the
  European Union - EU-DEM layers).
- Karta: OpenTopoMap (CC-BY-SA, © OpenStreetMap contributors) i Esri (topografska/satelitska); biblioteka Leaflet 1.9.4 (BSD-2) sa cdnjs-a.
  Standardne OSM pločice se ne koriste: tile.openstreetmap.org odbija zahtjeve bez Referera, a stranica otvorena
  kao lokalni fajl ga ne šalje.
- Jezgro (preuzimanje, uzorkovanje, kodiranje PNG-a) je dostupno kao `window.TerrainPicker` i testirano je u
  headless pregledniku s lažnim serverom pločica (poznata analitička funkcija visine: najveća greška 2 mm).
- Format metapodataka: vidi `include/TerrainMetadata.hpp`; primjer: `tests/data/terrain_picker_sample.terrain.json`.
- **Proceduralni teren** (izvor „Proceduralni teren“): bez interneta, iz šuma. Tipovi: planine (grebenasti šum), brda
  (fraktalni šum), visoravni s terasama, vijugave doline (iskrivljeni šum, *domain warping*), kupe i kotline (Voronoi),
  ravnica i **mješavina bioma** – mapa se podijeli na područja različitog tipa s mekim prelazima (kao biomi u Minecraftu).
  Dva sjemena: *sjeme bioma* bira raspored i tip područja, *sjeme detalja* sitni reljef, pa se jedno može mijenjati a drugo
  zadržati. Isto sjeme uvijek daje isti teren (`TerrainPicker.buildProcedural`). Rezultat je isti par PNG + `.terrain.json`
  (bez `bbox`, s poljem `procedural`).
- **Četkica erozije** (alat na pregledu terena): mišem se oboji dio terena (narandžasto), gumicom briše. Program tada
  eroziju računa samo u obojenom dijelu – izvan njega teren se ne snižava, a voda teče i sediment se taloži svuda, pa
  erodirani materijal tok nosi i niz padinu. Bez obojenog dijela erozija je na cijeloj mapi (kao prije). Maska ide u
  `.kisa.json` kao `erosionMaskRle` (dužine nizova, red po red, naizmjenično neobojeno/obojeno).
- Format padavina i oblaka (`<ime>.kisa.json`): vidi `RainSettings` u `include/TerrainMetadata.hpp`; ćelija je pod oblakom ako
  joj je središte unutar oblika – isto pravilo je u stranici (`TerrainPicker.cloudCovers`) i u programu (`RainArea::covers`).
