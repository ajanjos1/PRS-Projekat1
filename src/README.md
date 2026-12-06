# `src/` – implementacija

Opšti opis projekta: [korijenski README](../README.md); objašnjenje modela: [docs/ALGORITHM_EXPLANATION.md](../docs/ALGORITHM_EXPLANATION.md).

## Faza 2: simulator erozije (`prs_erosion`)

| Fajl | Linija | Uloga |
|---|---|---|
| `main.cpp` | 626 | Konzolni interfejs: meni `[1] Odaberi teren na karti [2] Izlaz`, pitanja (kiša, oticanje, rub; skala terena samo iz metapodataka), sažetak, napredak, rezultati, prikaz kroz renderer; komandna linija (`--input --rain --hours ...`). Nema numerike. |
| `ErosionSimulation.cpp` | 268 | Vremenska petlja: izbor Δt, redoslijed faza u koraku, faze kiša/oticanje, bilansi i završne statistike |
| `VirtualPipesSolver.cpp` | 520 | Kiša (samo pod oblakom), protoci kroz virtuelne cijevi (Mei 2007) s Manningovim trenjem, ograničenje K, nova dubina i brzina, gubici, CFL; OpenMP po redovima |
| `VirtualPipesAvx2.cpp` | 200 | AVX2 verzija unutrašnjih petlji protoka i vode (4 ćelije odjednom), bit-identična skalarnoj; prevodi se sa `/arch:AVX2` |
| `HydraulicErosion.cpp` | 177 | Kapacitet transporta, erozija/depozicija (double buffer terena), konzervativni transport sedimenta (double buffer), taloženje |
| `Rainfall.cpp` | 49 | Preklop koraka s periodom kiše, validacija unosa |
| `SimulationConfig.cpp` | 56 | Validacija parametara |
| `Heightmap.cpp` | 46 | Validacija skale, normalizovano → metri (i inverzija) |
| `HeightmapIO.cpp` | 206 | Čitanje datoteke (UTF-8 putanje), prepoznavanje formata iz sadržaja, stb_image dekodiranje, sivo, 16-bitni izvoz |
| `ImageWriter.cpp` | 229 | Vlastiti PNG koder (8/16 bita, filteri, CRC32) uz zlib iz stb_image_write; JPEG zapis |
| `viewer/ErosionViewer.cpp` | ~330 | Prikaz erodiranog terena kroz OpenGL renderer (scena, panel, boje erozije); `viewer/ErosionViewerStub.cpp` kad je `PRS_WITH_RENDERER=OFF` |
| `ResultExport.cpp` | 625 | Izvoz: 16-bitne height mape, mapa razlike, hillshade poređenje, mapa dubine vode, `.npy`, CSV, TXT/JSON izvještaj |
| `ConsoleInput.cpp` | 153 | Parsiranje i validacija konzolnog unosa (testabilno preko `std::istream`) |

Gradnja: svi fajlovi faze 2 osim `main.cpp` čine statičku biblioteku **`prs_erosion_core`**; `main.cpp` je
program **`prs_erosion`**. Zastavice su `-Wall -Wextra -Wpedantic` (MSVC `/W4 /utf-8 /permissive-`) plus OpenMP
(`-fopenmp`, MSVC `/openmp:llvm`); bez `-mavx2` / `/arch:AVX2`. Sa `-DPRS_ENABLE_OPENMP=OFF` kod je serijski
(raniji zahtjev AC7), a rezultat je isti bit-za-bit.

Redoslijed jednog koraka (`ErosionSimulation::step`):

```
addRain ─► computeOutflowFlux ─► updateWaterAndVelocity ─► erodeAndDeposit ─► transportSediment ─► applyLosses
   (kiša)            (cijevi, K)            (d, u, v, CFL max)        (b → b_next)        (s → s_next)       (opciono)
```
