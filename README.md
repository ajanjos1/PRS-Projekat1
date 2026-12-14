# PRS – Shallow-water and Terrain Erosion

Seminarski projekat iz predmeta **Paralelni računarski sistemi** (ETF Sarajevo).

Članovi tima:

`prs_erosion` je **simulator hidrauličke erozije terena** zasnovan na **metodi virtuelnih cijevi**
(Virtual Pipes / hydrostatic pipe model; Mei, Decaudin, Hu 2007; Šťava i dr. 2008). Teren se **odabere na karti
svijeta** (stvarne visine i razmjera se preuzimaju automatski) ili učita iz height mape (PNG ili JPEG). Korisnik
zatim u pregledniku na pregledu terena **nacrta oblak** (površinu na koju pada kiša) i unese ukupnu količinu kiše u
L/m² i trajanje u satima, a program numerički simulira tok vode, eroziju,
transport i taloženje sedimenta i zapiše **erodiranu height mapu** – istih dimenzija i u istoj visinskoj skali, sa
stvarno promijenjenim visinama terena.

Ovo je **faza 2** (simulator erozije; ranija faza 1, CPU benchmark `prs_swe`, zamijenjena je ovim – vidi
[odjeljak 13](#13-razlike-u-odnosu-na-fazu-1)). Petlje po ćelijama su paralelizovane pomoću **OpenMP-a**
(`#pragma omp parallel for` + `omp simd`), a najskuplje petlje metode virtuelnih cijevi imaju i ručnu **AVX2**
verziju (4 broja odjednom); rezultat je **bit-identičan za bilo koji broj niti** i sa ili bez AVX2. Objašnjenje
ubrzanja s primjerima i mjerenjima: **[docs/UBRZANJE.md](docs/UBRZANJE.md)**. Broj niti se
ograničava varijablom `OMP_NUM_THREADS` (npr. `set OMP_NUM_THREADS=1` za serijsko izvršavanje); sa
`-DPRS_ENABLE_OPENMP=OFF` program se gradi i radi serijski. Mreže manje od 16384 ćelija ostaju serijske.

Detaljno objašnjenje modela za odbranu: **[docs/ALGORITHM_EXPLANATION.md](docs/ALGORITHM_EXPLANATION.md)**.

## Sadržaj

1. [Šta aplikacija radi](#1-šta-aplikacija-radi)
2. [Brzi start](#2-brzi-start)
3. [Pokretanje simulacije](#3-pokretanje-simulacije)
4. [Kako se učitava height mapa](#4-kako-se-učitava-height-mapa)
5. [Kako se interpretiraju padavine](#5-kako-se-interpretiraju-padavine)
6. [Kako funkcioniše metoda virtuelnih cijevi](#6-kako-funkcioniše-metoda-virtuelnih-cijevi)
7. [Kako nastaju erozija i depozicija](#7-kako-nastaju-erozija-i-depozicija)
8. [Kako se izvozi erodirana mapa](#8-kako-se-izvozi-erodirana-mapa)
9. [Kompajliranje](#9-kompajliranje)
10. [Testovi](#10-testovi)
11. [Izmjereni rezultati](#11-izmjereni-rezultati)
12. [Ograničenja numeričkog modela](#12-ograničenja-numeričkog-modela)
13. [Razlike u odnosu na fazu 1](#13-razlike-u-odnosu-na-fazu-1)
14. [Struktura projekta](#14-struktura-projekta)
15. [Literatura, reference i licence](#15-literatura-reference-i-licence)

---

## 1. Šta aplikacija radi

```
teren s karte (birač u pregledniku) ──┐  PNG + .terrain.json (stvarna razmjera i visine u metrima)
  ili height mapa iz fajla (PNG/JPEG) ┤
kiša i oblak (u pregledniku) ─────────┼─► voda teče kroz virtuelne cijevi ─► erozija ─► transport ─► depozicija
skala: m/piksel, min/max (ako nije ───┘          (adaptivni korak Δt, fizičko vrijeme: npr. 5 h = 18000 s)
       došla s karte)                                              │
                                                                   ▼
      erodirana height mapa (16-bitni PNG, ista skala) + mapa razlike + poređenje + dubina vode + izvještaj
```

- **Ulaz:** teren odabran na karti u pregledniku ili height mapa `.png` / `.jpg` / `.jpeg` (crno = najniže,
  bijelo = najviše), oblak (elipsa, pravougaonik ili cijela mapa – kiša pada samo ispod njega), ukupna kiša
  [L/m²], trajanje kiše [h], opcioni period oticanja bez kiše [h] i rubni uslov – sve se unosi u pregledniku. Fizička skala
  (veličina ćelije, min/max visina) dolazi s karte ili je zadaje korisnik.
- **Izlaz:** `<ime>_eroded.png` – ista height mapa nakon erozije (16 bita, iste dimenzije i orijentacija, ista
  visinska skala kao ulaz), plus vizualizacije, sirovi podaci i izvještaj s bilansima vode i materijala.
- Promjene visine nastaju **isključivo iz modela** (voda → protok → erozija → transport → depozicija), a ne iz
  filtera slike.

## 2. Brzi start

Zahtjevi: **CMake ≥ 3.16** i **C++20 kompajler** (MSVC iz Visual Studio 2022/2026, GCC ≥ 11 ili Clang ≥ 14).
Nema vanjskih zavisnosti – biblioteka za slike (stb) je u `third_party/`. Python je potreban samo za opcione
skripte (`scripts/`).

### Windows (Visual Studio)

**Najkraće:** u PowerShellu u folderu projekta ukucaj `.\Pokreni`; odmah se otvori birač terena u pregledniku. Skripta sama izgradi samo izmijenjene fajlove
(prvi put i konfiguriše CMake) i pokrene program. `.\Pokreni test` pokreće testove, a argumenti se prosljeđuju
programu (`.\Pokreni --input teren.png --rain 100 --hours 3`).

Da bude dovoljno samo `Pokreni` (bez `.\`, iz bilo kojeg foldera), jednom pokreni `scripts\instaliraj_pokreni.cmd`:
dodaje folder projekta u korisnički PATH (bez administratora; poništava se sa `scripts\ukloni_pokreni.cmd`), pa
otvori novi terminal.

Demo (build → testovi → simulacija na priloženom primjeru → slike):

```bat
scripts\erosion_demo.cmd
```

Ili ručno, iz korijena projekta (**Developer PowerShell** ili obični terminal sa CMake-om u `PATH`):

```bat
cmake -S . -B build-vs -G "Visual Studio 17 2022" -A x64
cmake --build build-vs --config Release
build-vs\Release\prs_erosion_tests.exe
build-vs\Release\prs_erosion.exe
```

(Za Visual Studio 2026 generator je `"Visual Studio 18 2026"`; postojeći `build-vs` folder se samo ponovo
izgradi drugom komandom.)

### Linux / macOS

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/prs_erosion_tests        # 44 testa, očekuje se "neuspjelih provjera: 0"
./build/prs_erosion              # otvara birač terena u pregledniku
```

## 3. Pokretanje simulacije

Program se pokreće **iz korijena projekta** (rezultati idu u `output/<ime_mape>/`). Ručnog učitavanja height mape i
unosa njenih metapodataka (veličina ćelije, min/max visina, invertovanje) **više nema**: teren se bira na karti, a
njegova skala uvijek dolazi iz metapodataka birača (`<ime>.terrain.json`). **Izlaz programa je prozor renderera** s
erodiranim terenom (vidi [odjeljak 3.1](#31-izlaz-kroz-renderer)); fajlovi u `output/` se i dalje upisuju.

| Način | Kako | Skala terena |
|---|---|---|
| **Karta** (bez argumenata) | program odmah otvori birač u pregledniku; teren, oblak i padavine stižu automatski | automatski (`.terrain.json`, `.kisa.json`) |
| **Komandna linija** | `--input tereni/<ime>.png --rain-config tereni/<ime>.kisa.json` ili `--rain … --hours … [--cloud …]` | obavezno `<ime>.terrain.json` pored slike |

### Odabir terena na karti (birač terena)

Umjesto da veličinu ćelije i visine unosiš napamet, teren biraš na karti. Pokreni program bez argumenata
(ili dvoklikom); nema menija, birač se odmah otvori:

1. Program pokrene mali **lokalni server** (samo `127.0.0.1`, nije dostupan s mreže) i otvori birač u pregledniku na
   adresi `http://127.0.0.1:<port>/?token=<nasumični token>`. Na vrhu stranice piše „Povezano s programom“.
2. Pronađi mjesto (pretraga ili pomjeranje karte) i **nacrtaj pravougaonik** ili uzmi „Koristi trenutni pogled“.
   Umjesto stvarnog terena možeš odabrati **Proceduralni teren**: tip terena (planine, brda, visoravni s terasama,
   vijugave doline, kupe i kotline, ravnica ili **mješavina bioma**), *sjeme bioma* (raspored područja) i *sjeme
   detalja* (sitni reljef), veličinu ćelije i raspon visina. Isto sjeme uvijek daje isti teren; ne treba internet.
3. Izaberi najveću dimenziju slike (zadano 512 px) i klikni **Generiši teren**. Stranica preuzme visinske pločice i
   napravi 16-bitni PNG i metapodatke, pa prikaže sjenčeni **pregled terena** (korak 4).
4. **Oblak i padavine.** Na pregledu terena **povuci mišem** – nacrta se oblak (elipsa ili pravougaonik; „Cijela mapa“
   = kiša svuda). Kiša pada **samo na ćelije ispod oblaka** (ćelija je pod oblakom ako joj je središte unutar oblika).
   Ispod pregleda upiši ukupnu količinu kiše [L/m² = mm], trajanje [h], oticanje nakon kiše [h] i rubni uslov;
   stranica odmah pokaže površinu oblaka (km², % mape), intenzitet [mm/h] i ukupnu zapreminu vode [m³] i odbije
   neispravan unos (negativna kiša, trajanje 0, oblak izvan terena).
   **Četkica erozije** (opciono): izaberi alat „Četkica erozije“ i oboji mišem dio terena (narandžasto; „Gumica“
   briše). Erozija se tada računa **samo u obojenom dijelu** – izvan njega se teren ne snižava, dok voda teče i
   sediment se taloži svuda. Bez obojenog dijela erozija je na cijeloj mapi.
5. Klikni **Pokreni simulaciju**: stranica pošalje programu teren, metapodatke i padavine (`<ime>.kisa.json`).
   Program ih spremi u `tereni/` (`.png`, `.terrain.json`, `.kisa.json`), ispiše sažetak i **odmah pokrene
   simulaciju** – u konzoli se ništa ne unosi.
6. **Napredak se prati u pregledniku** (odjeljak „5. Napredak simulacije“): traka napretka, simulirano vrijeme,
   broj koraka i Δt, proteklo i procijenjeno preostalo vrijeme, broj niti; na kraju sažetak (erodirano/istaloženo,
   folder s rezultatima). Stranica to čita sa `GET /progress` svakih ~0,7 s; server odgovara iz pozadinske dretve,
   pa radi i dok glavna dretva računa. U konzoli ostaju samo trajni redovi na svakih 5 %. Nakon simulacije u istoj
   kartici se može odmah odabrati sljedeći teren.

Program radi dok se njegov prozor ne zatvori (ili `Ctrl+C`); tu je samo ispis toka rada. Ako je pokrenut dvoklikom,
prozor se spusti na traku zadataka. Nakon zatvaranja renderera program opet čeka teren iz iste kartice. Dok simulacija radi, novi upload se odbija (409). Upload bez ispravnog tokena ili s tuđim
`Host` zaglavljem server odbija, a ime fajla iz preglednika se čisti (nema izlaska iz foldera `tereni/`).

Isto vrijedi za komandnu liniju: uz sliku mora postojati `<ime>.terrain.json` (`--terrain-json FAJL` navodi drugi
fajl); bez njega program prijavi grešku i traži da se teren odabere na karti. Ako je slika kasnije **smanjena** (isti
omjer stranica), veličina ćelije se sama preračuna; za promijenjen omjer stranica program odbija metapodatke.

Kako radi i šta treba znati:
- **Podaci:** AWS Terrain Tiles (Mapzen), Terrarium pločice – javne, bez ključa. Visina je kodirana u boji piksela,
  `(R·256 + G + B/256) − 32768` m. Stranica ih čita direktno iz preglednika (bez vanjskog servera, ključa ili instalacije); lokalni server programa
  samo servira stranicu i prima rezultat.
- **Razmjera:** kvadratni pikseli u Web Mercatoru; veličina ćelije = metri po pikselu · cos(geografska širina centra).
- **Stvarna rezolucija podataka** je u većem dijelu svijeta (uključujući BiH) oko **30 m** (SRTM / EU-DEM), pa ćelije
  manje od toga samo interpoliraju i simulacija traje duže bez dodatnih detalja. Stranica na to upozorava.
- **Površinski model:** visine mogu uključivati krošnje/zgrade (SRTM), ne samo golo tlo.
- **Smanjenje slike** u editoru blago ublaži vrhove, pa najviša tačka u smanjenoj slici može biti malo niža od
  vrijednosti u JSON-u. Najbolje je odmah izvesti željenu dimenziju (npr. 512 px).
- **Treba internet** (karta, pločice). Pretraga mjesta koristi Nominatim. Atribucija se prikazuje na stranici i upisuje u
  JSON: „SRTM data courtesy of the U.S. Geological Survey“, „Produced using Copernicus data and information funded by
  the European Union - EU-DEM layers“, Mapzen/AWS Terrain Tiles, © OpenStreetMap contributors.
- Ako program ne može sam otvoriti preglednik, ispiše adresu `http://127.0.0.1:…`; otvori je ručno. Ako lokalni server
  ne može da se pokrene, program to prijavi i završi s kodom 1.

### Primjer ispisa programa

Sve poruke su na bosanskom. U konzoli se ništa ne unosi; sve se bira u pregledniku.

```
================================================
      SHALLOW-WATER AND TERRAIN EROSION
                  PRS PROJECT
================================================

Otvaram birač terena u pregledniku:
  http://127.0.0.1:52155/?token=…

Čekam teren iz preglednika... (izlaz: zatvorite ovaj prozor ili Ctrl+C)

Teren je primljen iz preglednika (312 KB) i spremljen:
  tereni/teren_N43.707_E018.266_512x512.png
  tereni/teren_N43.707_E018.266_512x512.terrain.json
  tereni/teren_N43.707_E018.266_512x512.kisa.json

Učitavam teren...
Heightmapa je uspješno učitana!

Rezolucija: 512 x 512
Format: PNG
Dubina boje: 16 bita po kanalu

----------------------------------------
TEREN
----------------------------------------
Pronađeni metapodaci terena (teren_N43.707_E018.266_512x512.terrain.json):
  Veličina ćelije: 11.3162 m
  Visina terena: 1002.97 .. 1901.26 m

----------------------------------------
KIŠA I OBLAK (iz preglednika)
----------------------------------------
Kiša: 100 L/m2 za 5 h (20 mm/h), oblak: elipsa x 120.4 .. 391.7, y 98.2 .. 402.9 (ćelije)

... SAŽETAK SIMULACIJE ...
Oblak (gdje pada kiša): elipsa x 120.4 .. 391.7, y 98.2 .. 402.9 (ćelije), 64903 ćelija = 24.8 % mape

Pokrećem simulaciju (napredak se prati u pregledniku; prekid: Ctrl+C)...

Napredak:   5.0% | t = 0.25 / 5.00 h (kiša)    | koraka 342 | dt 2.227 s | proteklo 1.4 s | preostalo ~27.3 s
...
Napredak: 100.0% | t = 5.00 / 5.00 h (gotovo)  | koraka 10546 | dt 0.252 s | proteklo 44.2 s | preostalo ~0.0 s

----------------------------------------
REZULTATI
----------------------------------------
Simulirano vrijeme: 5 h (5 h kiše + 0 h oticanja)
Vrijeme izvršavanja: 44.23 s (10546 vremenskih koraka, dt 1.3 .. 10 s)
Ukupno erodirani materijal: 161937.37 m3 (zbir svih događaja erozije)
Ukupno istaloženi materijal: 161937.37 m3 (uključujući 3823.65 m3 istaloženo na kraju)
Neto promjena terena: 155285.78 m3 snižen, 155285.78 m3 podignut
Najveća promjena visine: -0.4721 m (erozija) / +0.6399 m (taloženje)
Greška bilansa vode: 1.96e-08 m3 (relativno 2.39e-15)
Greška bilansa materijala: 1.07e-07 m3 (relativno 6.60e-13)
Rezultat je uspješno sačuvan.
```

Između pragova od 5 % program svake ~3 s osvježava isti red (znak `\r`), pa se odmah vidi da radi i kolika je procjena
preostalog vremena, čak i kad jedan prag traje minutama (velike mape, sitne ćelije).

(Skraćen ispis programa.) Neispravan unos (negativna kiša, trajanje 0, oblak izvan terena…) odbija već stranica, a
program ga provjerava još jednom pri prijemu (server odgovori greškom i stranica je prikaže).

### Komandna linija (bez pitanja – za skripte i ponovljive eksperimente)

```bat
prs_erosion --input assets\heightmaps\primjer_3\mali-otocic-height-map-16bit-texturemap-app-2026-11-08.png --rain 100 --hours 5
prs_erosion --input tereni\moj_teren.png --rain 50 --hours 2 --runoff 1 --boundary open
prs_erosion --input tereni\moj_teren.png --rain-config tereni\moj_teren.kisa.json --no-render
prs_erosion --input tereni\moj_teren.png --rain 80 --hours 1 --cloud ellipse:100,50,300,250
prs_erosion --input tereni\moj_teren.png --rain 100 --hours 1 --out output\moj_test --csv --no-render
prs_erosion --help
```

| Opcija | Značenje | Podrazumijevano |
|---|---|---|
| `--input`, `--rain`, `--hours` | teren iz birača (PNG + `.terrain.json`), ukupna kiša [L/m²], trajanje [h] | obavezno |
| `--terrain-json` | metapodaci iz birača terena (zadano `<ime slike>.terrain.json` pored slike) | – |
| `--rain-config` | padavine i oblak iz birača (`<ime>.kisa.json`): količina, trajanje, oticanje, rubni uslov, oblak; zamjenjuje `--rain`/`--hours` (koji, ako su navedeni, imaju prednost) | – |
| `--cloud` | oblak `OBLIK:x0,y0,x1,y1` u pikselima height mape (okvir; `ellipse`/`elipsa`, `rectangle`/`pravougaonik`, `everywhere`) | kiša na cijelu mapu |
| `--no-render` | ne otvaraj prozor renderera na kraju | renderer se otvara |
| `--runoff` | period oticanja nakon kiše [h] | 0 |
| `--boundary` | `closed` (zid) ili `open` (voda i sediment mogu izaći) | closed |
| `--manning` | Manningov koeficijent n [s/m^(1/3)] | 0.04 |
| `--infiltration`, `--evaporation` | gubici vode [mm/h] | 0, 0 |
| `--kc`, `--ks`, `--kd` | kapacitet [s/m], brzina erozije i taloženja [1/s] | 0.5, 0.02, 0.02 |
| `--max-concentration`, `--min-slope` | granice kapaciteta | 0.1, 0 |
| `--erodible-depth` | debljina erodibilnog sloja [m] (0 = neograničeno) | 5 |
| `--no-erosion`, `--no-settle` | samo tok vode / bez taloženja preostalog sedimenta na kraju | – |
| `--courant`, `--max-dt` | Courantov broj, najveći korak [s] | 0.7, 10 |
| `--wave-depth-cap` | dubina [m] iznad koje se brzina gravitacionog talasa ne povećava (`min(d, H)` u ubrzanju cijevi i u CFL uslovu); duboka jezera inače drže korak cijele mape na 0,2 – 0,4 s. 0 = izvorni model | 4 |
| `--max-froude` | gornja granica brzine vode, `\|u\| ≤ Fr·√(g d)` (0 = bez granice); sprječava da tanak sloj vode ("vodopad" u suhu ćeliju) skrati vremenski korak do prekida | 5 |
| `--local-dt` | **eksperimentalno**: lokalni (blokovski) vremenski korak, vidi odjeljak 11.1; u mjerenjima nije brži pri jednakoj tačnosti | isključeno |
| `--lts-block`, `--lts-levels` | veličina bloka [ćelija] i najveći nivo (korak bloka je 2^nivo · najmanji korak) za `--local-dt` | 16, 6 |
| `--out`, `--csv` | izlazni folder, dodatni CSV | `output/<ime>` |

Kodovi izlaza: 0 uspjeh, 1 neispravni argumenti, 2 mapa nije učitana, 3 simulacija prekinuta, 4 greška izvoza.

### 3.1 Izlaz kroz renderer

Kad simulacija završi i fajlovi su upisani, program otvara prozor **OpenGL forward renderera**
([bazman11/opengl-forward-renderer-erosion](https://github.com/bazman11/opengl-forward-renderer-erosion)) s
erodiranim terenom. Prozor se zatvara običnim zatvaranjem, nakon čega program čeka sljedeći teren iz preglednika.

- **Realan teren** (zadani prikaz): tlo je složeno u slojeve **trava → zemlja → šljunak → kamen**. Gdje je erozija
  snizila teren, gornji slojevi su odneseni i vidi se kamen; kamen ostaje kamen. Gdje se materijal istaložio vidi se
  nanos (pijesak i sitni šljunak). Strme padine su kamene i bez erozije. Slojevi su samo prikaz: simulacija ne zna za
  vrstu tla, nego se sloj bira iz nagiba i Δh = poslije − prije. Visine su **tačno** visine iz simulacije.
- Dugmad na vrhu prozora: **Prije erozije**, **Poslije erozije** i **Crvena oznaka**. Poslije erozije se na erodiranom
  dijelu vidi kamen obojen crveno; oznaka se može isključiti. Taloženje (plavo) se uključuje u panelu.
- **Voda**: dubina na kraju simulacije ili najveća dubina u toku simulacije (panel *Prikaz*), s talasima po brzini toka.
  Sloj tanji od 5 cm se ne crta. Prije erozije vode nema.
- **Trava**: izbliza (npr. u Street View) se crtaju vlati, samo tamo gdje je trava ostala.
- Panel **Terrain** (otvoren prema zadanim postavkama): isti izbor prije/poslije, *Dubina do kamena* (sniženje na kojem
  je kamen potpuno otkriven; zadano pola tipične promjene, najviše 1 m), način prikaza (realan teren, boje po visini,
  samo erozija/taloženje, visina, nagib, normale), prag pune boje, vertikalno uvećanje.
- Teksture tla se čitaju iz `renderer/assets/textures/terrain` (`grass`, `soil`, `gravel`, `rock`, `sediment` +
  `_diff.jpg`, `_nor_gl.jpg`, `_rough.jpg`, `_disp.jpg`). Sloj koji nema slike renderer napravi sam.
- Kamera: WASD + miš, `TAB` oslobađa miš, `X` sakriva panel, `F11` cijeli ekran.
- **Lijevi klik + povlačenje**: mapa se pomjera mišem (tačka terena ostaje pod kursorom, visina kamere se ne mijenja,
  osim kad treba preći brdo). U Street View isti pokret okreće pogled.
- **Srednji klik (točkić) + povlačenje**: kamera se okreće oko tačke terena pod kursorom.
- **Street View figura** (panel *Kamera*): prevuci žutu figuru na teren (ili klikni figuru pa tačku na terenu) – kamera
  stane na to mjesto na visini očiju (zadano 2 m), WASD hoda po terenu, „Nazad u pogled iz zraka“ vraća prethodni pogled.
- **Tekstura (opciono)** (panel *Tekstura*): PNG/JPG preko terena – cijela slika preko terena (npr. satelitski snimak
  istog područja; red 0 slike = sjeverni rub) ili ponavljanje kao pločice zadane veličine u metrima, s jačinom miješanja.
  Ako pored height mape postoji `<ime>.tekstura.png` (ili `.jpg`), učita se automatski.
- `--no-render` isključuje prozor (za skripte i testove); program izgrađen s `-DPRS_WITH_RENDERER=OFF` ga nema uopšte.
- Zahtjevi: OpenGL 3.3+ (renderer pokušava 4.6 pa niže). Na računaru bez GPU-a/prikaza prozor se ne može otvoriti –
  program tada ispiše razlog, a rezultati su ipak u `output/`.

## 4. Kako se učitava height mapa

- Podržano: **PNG** (8 i 16 bita; sivo, sivo+alfa, RGB, RGBA) i **JPEG** (`.jpg`, `.jpeg`). Format se
  prepoznaje iz sadržaja datoteke; dekodira se bibliotekom stb_image.
- **16-bitni PNG se čita bez gubitka** (65536 nivoa visine). 8-bitni ulaz ima samo 256 nivoa.
- Siva vrijednost: sivi kanal; za RGB slike u kojima je R = G = B uzima se R (bez gubitka), inače luma
  ITU-R BT.709 (`0.2126 R + 0.7152 G + 0.0722 B`). Alfa kanal se zanemaruje.
- Visine se interno čuvaju kao `double` u metrima: `h = min + (piksel / maks_vrijednost) · (max − min)`.
  Simulacija se nikad ne radi nad `uint8` pikselima.
- **Fizička skala:** slika ne zna koliko metara je piksel ni koliki je visinski raspon, pa je program uzima
  isključivo iz `.terrain.json` (stvarna razmjera i visine s karte). Ručnog unosa nema. Priloženi primjeri u
  `assets/heightmaps/` imaju uz sebe `.terrain.json` sa pretpostavkom **30 m po pikselu, 0–100 m**.
- **JPEG** je kompresija s gubicima: artefakti (blokovi 8×8, "zvonjenje" uz ivice) postaju lažne neravnine
  terena koje voda "vidi"; program na to upozorava. Za najbolje rezultate koristiti 16-bitni PNG.
- Primjeri iz priloga su u [`assets/heightmaps/`](assets/heightmaps/README.md) (412×221, 554×554, 736×736).
- Solver ne prima putanju do slike nego apstraktni teren (`Heightmap`). Birač terena na karti puni isti objekat
  preko 16-bitnog PNG-a i `.terrain.json` (veličina ćelije, min/max visina); isti objekat se na kraju prikazuje u rendereru.

## 5. Kako se interpretiraju padavine

```
1 L/m² = 1 mm vodenog stuba = 0.001 m
intenzitet = ukupno / trajanje:   100 L/m² za 5 h  →  20 mm/h  =  5.556·10⁻⁶ m/s
u svakom koraku:  Δd = intenzitet · (dio intervala [t, t+Δt] koji pada u period kiše)
```

Kiša je ravnomjerna u vremenu, a u prostoru pada ravnomjerno **ispod oblaka** nacrtanog u pregledniku (maska
ćelija; bez oblaka – na cijelu mapu). Izvan oblaka ne pada ništa, ali voda iz oblaka teče dalje po terenu.
Dodana zapremina je `dubina · l² · broj ćelija pod oblakom`. U koraku se dodaje samo voda koja padne **u tom koraku** (nikad
ukupna količina po koraku ili po satu), pa je zbir tačno jednak unesenoj količini bez obzira na adaptivni korak.
Trajanje kiše je **simulirano fizičko vrijeme** (5 h = 18000 s), ne vrijeme izvršavanja. Period oticanja je
**zaseban** parametar i ne skraćuje niti produžava kišu.

## 6. Kako funkcioniše metoda virtuelnih cijevi

Teren je mreža ćelija (jedan piksel = jedna ćelija). Svaka ćelija je virtuelnom cijevi povezana s 4 susjeda i
za svaku cijev pamti izlazni protok f [m³/s]. U svakom koraku:

1. **Visine vodenih površina** η = b + d (teren + voda) – voda teče prema nižoj **površini**, ne prema nižem terenu.
2. **Protok kroz cijev** raste zbog razlike hidrostatičkog pritiska i opada zbog trenja (Manning, poluimplicitno):
   ```
   f_novo = max(0, (f + Δt · g · h_f · Δη) / (1 + Δt · g · n² · f / (l · h_f^(7/3))))
   ```
   gdje je h_f stvarna dubina toka između dvije ćelije, a l veličina ćelije (Mei 2007 + Bates i dr. 2010).
3. **Ograničenje dostupnom vodom:** ako bi ćelija u koraku poslala više vode nego što ima, svi njeni izlazni
   protoci se skaliraju faktorom `K = min(1, d · l² / (Σf · Δt))` → dubina nikad ne postaje negativna.
4. **Nova dubina:** `d ← d + Δt · (Σ ulaz − Σ izlaz) / l²` – voda se samo premješta, pa je ukupna količina
   očuvana (zatvoreni rubovi: na kraju je na terenu tačno sva kiša; provjereno u svakom koraku).
5. **Brzina** iz neto protoka kroz ćeliju i srednje dubine: `u = ΔW_x / (l · d̄)`.

Korak Δt je **adaptivan**: `Δt = 0.7 · l / max(2√(g d) + |u|)` (uslov stabilnosti eksplicitne šeme; faktor 2
je posljedica dvije izlazne cijevi po paru ćelija u Mei modelu – vidi dokumentaciju). Rubovi su zatvoreni (zid)
ili otvoreni (slobodan izliv, izlaz se evidentira).

## 7. Kako nastaju erozija i depozicija

1. **Kapacitet transporta** – koliko materijala tekuća voda može nositi:
   `C = min(K_c · sin α · |v|, 0.1) · d` [m], gdje je α nagib vodene površine, |v| brzina, d dubina
   (Mei: `K_c · sin α · |v|`; množenje dubinom daje količinu materijala, a nagib površine sprječava da mirna
   duboka voda u jezeru kopa dno).
2. **Erozija** (voda nosi manje nego što može, C > s): teren se snižava, a sediment u vodi povećava za
   `(1 − e^(−K_s Δt)) · (C − s)`, najviše do debljine erodibilnog sloja (5 m).
3. **Depozicija** (voda nosi više nego što može, C < s): višak `(1 − e^(−K_d Δt)) · (s − C)` se taloži i
   povisuje teren.
4. **Transport sedimenta** kroz iste cijevi kao voda: ćelija šalje susjedu onaj dio sedimenta koji odgovara dijelu
   vode koji je otišao kroz tu cijev. Šta jedna ćelija pošalje, druga tačno primi → **materijal (teren +
   sediment) je očuvan**.
5. Na kraju se sediment koji je još u vodi taloži na mjestu gdje se nalazi.

Erozija se dešava tamo gdje voda brzo teče niz nagib (jaruge, padine), a taloženje tamo gdje usporava (doline,
bare, podnožje).

## 8. Kako se izvozi erodirana mapa

Za ulaz `planina.png` program pravi `output/planina/`:

| Datoteka | Sadržaj |
|---|---|
| **`planina_eroded.png`** | **erodirana height mapa**: 16-bitni sivi PNG, iste dimenzije i orijentacija, **ista visinska skala** (min/max) kao ulaz – nema nezavisne normalizacije, boje vode ni filtera |
| `planina_original.png` | ulaz zapisan na isti način (16 bita, ista skala) – za direktno poređenje |
| `planina_difference.png` | Δh = poslije − prije: crveno = sniženje (erozija), plavo = povišenje (depozicija); skala boja je u izvještaju |
| `planina_comparison.png` | sjenčeni reljef originala (lijevo) i rezultata (desno), isto osvjetljenje i isti z-faktor |
| `planina_water_max_depth.png` | najveća dubina vode tokom simulacije – gdje su nastali vodeni tokovi |
| `planina_*_m.npy` | sirovi podaci u metrima, float64 bez gubitka (original, eroded, difference, water_max_depth) |
| `planina_eroded_m.csv` | uz `--csv`: visine s 17 značajnih cifara |
| `simulation_report.txt`, `simulation_report.json` | parametri, broj koraka, Δt, vrijeme izvršavanja, bilansi vode i materijala, statistika promjena, upozorenja |

Ako erodirani teren izađe iz raspona `[min, max]` (npr. taloženje na najvišem pikselu), vrijednosti se u PNG-u
odsijeku **uz upozorenje** u konzoli i izvještaju, a tačne vrijednosti ostaju u `.npy`. Originalna ulazna
datoteka se nikad ne mijenja (izvoz se odbija ako bi izlaz imao istu putanju).

Python skripta za uporedni prikaz s bojama u metrima (opciono):

```bash
python scripts/visualize_results.py output/planina --save output/planina/figure.png
```

## 9. Kompajliranje

| Šta | Komanda / vrijednost |
|---|---|
| Konfiguracija (Windows) | `cmake -S . -B build-vs -G "Visual Studio 17 2022" -A x64` (ili `"Visual Studio 18 2026"`) |
| Build (Windows) | `cmake --build build-vs --config Release` → `build-vs\Release\prs_erosion.exe`, `prs_erosion_tests.exe` |
| Konfiguracija + build (Linux/macOS) | `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j` |
| Ciljevi | `prs_erosion_core` (biblioteka), `prs_viewer` (prikaz kroz renderer), `prs_erosion` (program), `prs_erosion_tests` (testovi) |
| Opcije | `PRS_BUILD_TESTS` (ON), `PRS_WITH_RENDERER` (ON), `PRS_RENDERER_SOURCE_DIR` (prazno = FetchContent), `PRS_RENDERER_GIT_TAG` |

**Renderer:** CMake ga sam preuzme (FetchContent) i izgradi zajedno s programom; prvi build traje duže jer gradi GLFW,
Assimp i ImGui (zahtijeva CMake ≥ 3.26 i internet; na Linuxu i `libgl-dev` te X11 razvojne pakete). Shaderi renderera se
kopiraju u `<folder programa>/renderer/`. Za lokalni klon: `-DPRS_RENDERER_SOURCE_DIR=C:/put/do/opengl-forward-renderer-erosion`.
Bez renderera: `-DPRS_WITH_RENDERER=OFF`.
| Zastavice | C++20; MSVC `/W4 /EHsc /utf-8 /permissive-`; GCC/Clang `-Wall -Wextra -Wpedantic`; Release optimizacija (`/O2`, `-O3`); OpenMP (`/openmp`, `-fopenmp`) ako je `PRS_ENABLE_OPENMP=ON` (zadano). `/arch:AVX2` (MSVC) ili `-mavx2 -ffp-contract=off` samo za `src/VirtualPipesAvx2.cpp` (ručne AVX2 petlje; program pri pokretanju provjeri procesor, `PRS_SIMD=0` ih isključuje, `-DPRS_ENABLE_AVX2=OFF` ih ne prevodi) |

**Šta je stvarno provjereno:**
- Linux (Intel Xeon 2.1 GHz, 2 vCPU): čist build od nule sa **GCC 13.3 + CMake 3.28** bez ijednog upozorenja,
  testovi **44/44 (306 provjera)**, program pokrenut na sva tri priložena primjera. Cijeli tok birač → lokalni
  server → program → simulacija provjeren u headless Chromiumu sa simuliranim visinskim pločicama (poznata funkcija
  visine, greška 2 mm); preuzimanje stvarnih pločica provjereno u Chromeu (Bjelašnica: 1000–2058 m, 1,9 s).
- Windows (Visual Studio 2026, MSBuild 18.11): projekat je izgrađen i pokrenut na računaru autora (meni, unos,
  simulacija). Kasnije dodani dijelovi (lokalni server s Winsockom, `Pokreni.cmd`) na Windowsu treba potvrditi s
  `.\Pokreni test`.

## 10. Testovi

`prs_erosion_tests` sadrži testove 1–10 iz specifikacije i dodatne provjere (44 testa, 306 provjera); svi
prolaze. Pokreće se iz korijena projekta (da nađe primjere u `assets/heightmaps`) ili preko CTest-a:

```bash
./build/prs_erosion_tests            # Windows: build-vs\Release\prs_erosion_tests.exe
ctest --test-dir build               # Windows: ctest --test-dir build-vs -C Release
```

| Test | Šta dokazuje |
|---|---|
| 1 – bez kiše | 0 L/m²: nema toka ni erozije, height mapa bit-identična |
| 2 – ravan teren | uniformna kiša na ravnom terenu: svi protoci i brzine tačno 0, voda svuda tačno jednaka |
| 3 – nagib | voda teče niz nagib i skuplja se dolje; padina se snižava, podnožje povisuje |
| 4 – planina | erozija lokalizovana na tokovima, depozicija niže; i na stvarnoj mapi iz priloga |
| 5 – količina kiše | 10/50/100/200 L/m²: tabela, bilansi; više kiše → više erozije (nelinearno) |
| 6 – trajanje | 100 L/m² za 1/5/10 h: vršni protok opada s trajanjem (manji intenzitet) |
| 7 – očuvanje vode | `voda na terenu = kiša` poslije svakog koraka (relativna greška ≤ 5·10⁻¹⁵) |
| 8 – očuvanje materijala | `Σ(teren + sediment)` konstantno u svakom koraku (rel. ~10⁻¹¹), i uz otvoren rub |
| 9 – stabilnost | strm teren, 200 L/m²: nema NaN/Inf, negativne vode/sedimenta ni eksplozije |
| 10 – uvoz/izvoz | PNG 8/16 bita, RGB, alfa, JPEG, nekvadratne mape, ista skala, ulaz netaknut |

Uz njih grupa `TerrainReceiver` (2 testa) provjerava lokalni server (stranica, upload s tokenom, odbijanje pogrešnog
tokena, tuđeg `Host` zaglavlja i neispravnih podataka, čišćenje imena), a grupa `TerrainMetadata` (7 testova) provjerava čitanje metapodataka birača terena, preračun razmjere kad se slika
smanji, traženje najnovijeg izvoza i učitavanje 16-bitnog PNG-a koji je napravio preglednik (`tests/data/`).

Detalji: [tests/README.md](tests/README.md) i [docs/ALGORITHM_EXPLANATION.md, odjeljak 10](docs/ALGORITHM_EXPLANATION.md#10-kako-je-provjerena-ispravnost).

## 11. Izmjereni rezultati

Stvarna pokretanja `prs_erosion` na priloženim 16-bitnim mapama, podrazumijevana skala (30 m po pikselu,
0–100 m), zatvoreni rubovi. Okruženje: Linux VM, Intel Xeon @ 2.1 GHz, GCC 13.3, Release, **jedna dretva**.
Na desktop procesoru (npr. i5-9400) očekuje se kraće vrijeme. Tabele se mogu ponovo dobiti skriptom
`python scripts/run_experiments.py --exe <putanja do prs_erosion>`.

**100 L/m², 1 h i 5 h (vrijeme izvršavanja):**

| Mapa | Mreža | 1 h kiše: koraka / vrijeme | 5 h kiše: koraka / vrijeme | Sniženo (1 h) | Max sniženje / povišenje (1 h) |
|---|---|---|---|---|---|
| primjer_1 | 412×221 | 2151 / 9.6 s | 10546 / 44–46 s | 222 663 m³ | 0.22 m / 0.73 m |
| primjer_2 | 554×554 | 2326 / 29.5 s | 12270 / 150 s | 650 380 m³ | 0.59 m / 1.00 m |
| primjer_3 | 736×736 | 2027 / 51.8 s | 10399 / 238 s | 440 511 m³ | 0.38 m / 0.80 m |

**Test 5 (primjer_1, 1 h):** 10 / 50 / 100 / 200 L/m² → sniženo 8 669 / 85 886 / 222 663 / 547 921 m³, max
sniženje 0.009 / 0.084 / 0.223 / 0.718 m. Erozija raste brže od količine kiše (20× više kiše → 63× više
sniženog materijala), jer dublji i brži tok ima veći kapacitet.

**Test 6 (primjer_1, 100 L/m²):** 1 / 5 / 10 h (100 / 20 / 10 mm/h) → sniženo 222 663 / 155 286 / 126 373 m³:
ista količina kiše jačeg intenziteta erodira više ukupno, dok duža kiša daje dublje lokalne usjeke
(max sniženje 0.22 / 0.47 / 0.44 m).

Bilansi u svim pokretanjima: relativna greška vode ≤ 4·10⁻¹³, materijala ≤ 5·10⁻¹⁰ (zaokruživanje u `double`).

![primjer_3, 100 L/m² za 1 h: original, erodirana mapa (ista skala), razlika u metrima, najveća dubina vode](docs/images/primjer_3_100mm_1h.png)

*primjer_3 (736×736), 100 L/m² za 1 h: erozija (crveno) prati kanale i obalu ostrva, taloženje (plavo) je u
dolinama i podnožju; gore desno je erodirana mapa u istoj skali boja kao original (promjene su reda cm–dm na
reljefu od 100 m, pa se vide tek na mapi razlike). Slika: `scripts/visualize_results.py`.*

### Koliko traje simulacija

```
trajanje ≈ broj ćelija × broj koraka × ~50 ns        broj koraka ≈ (sati kiše + sati oticanja) · 3600 / Δt
Δt = 0.7 · veličina ćelije / max(2·√(g·dubina) + brzina)   (najviše 10 s; određuje ga najdublja/najbrža voda)
```

Izmjereno na terenu u formatu birača (`tests/data/terrain_picker_sample`: sintetički reljef 5,8 × 5,8 km, visine
1000–1900 m; manje dimenzije su ista mapa smanjena), zatvoren rub, jedna dretva, Linux VM:

| Parametar | Pokretanja | Koraka | Vrijeme | Zaključak |
|---|---|---|---|---|
| **dimenzija slike** (100 mm, 1 h) | 128 / 256 / 512 px (ćelije 45 / 22,6 / 11,3 m) | 1 431 / 3 216 / 7 002 | 0,8 / 9,3 / 75 s | ×2 dimenzija → ×4 ćelija i ×2 koraka ≈ **×8 vremena** |
| **količina kiše** (256 px, 1 h) | 50 / 100 / 200 mm | 2 554 / 3 216 / 3 963 | 7,0 / 9,3 / 10,2 s | ×2 kiše → ~+25 % koraka (brzina talasa ~ √dubina) |
| **trajanje** (256 px, 100 mm) | 1 h / 2 h kiše / 1 h + 1 h oticanja | 3 216 / 7 093 / 8 263 | 9,3 / 21,7 / 21,0 s | linearno sa simuliranim vremenom; oticanje nije jeftinije |

Iz toga: 1024 px na istom području ≈ 10 min, 2048 px ≈ 80 min po satu kiše (procjena). Za probu je dovoljno
256–512 px; izvorni podaci karte ionako imaju rezoluciju oko 30 m. Ova zavisnost (dimenzija³ × vrijeme) je
motivacija za naredne faze (OpenMP, GPU): sve petlje po ćelijama su nezavisne unutar faze (vidi dokumentaciju,
odjeljak 13).

### 11.1 Ubrzanje: OpenMP i manji broj koraka

Vrijeme je ~ ćelije × koraci, pa se ubrzava na dva načina: **brži korak** (OpenMP po ćelijama, bit-identičan rezultat za bilo koji
broj niti) i **manje koraka** (dva ograničenja koja sprječavaju da jedna ćelija diktira vremenski korak cijele mape).

| Mjera | Šta radi | Opcija (zadano) |
|---|---|---|
| OpenMP | petlje po ćelijama na svim jezgrama; mreže < 16384 ćelija ostaju serijske | `OMP_NUM_THREADS`, `-DPRS_ENABLE_OPENMP` |
| Froudeov limit | `\|u\| ≤ Fr·√(g d)`; tanak sloj vode na strmini je davao brzinu ~ l/Δt pa je Δt kolabirao do prekida (`minDt` 1e-4 s) | `--max-froude 5` |
| Ograničenje dubine talasa | u brzini gravitacionog talasa i ubrzanju cijevi koristi se `min(d, 4 m)`; duboka jezera (20–40 m) inače drže Δt na 0,2–0,3 s za cijelu mapu | `--wave-depth-cap 4` |

Izmjereno (Linux VM, 4 niti, 100 L/m², zatvoren rub; "prije" = serijski `main`, "paralelno" = samo OpenMP bez ograničenja,
"sada" = ova verzija; "paralelno" i "sada" mjereni naizmjenično na istoj mašini, ±15 % šum):

| teren | prije, 1 nit | paralelno, 4 niti | sada, 4 niti | koraka paralelno → sada |
|---|---|---|---|---|
| ravnica_640, 1 h | 7,3 s | 2,8 s | 3,1 s | 454 → 454 |
| fraktal_256, 1 h | 11,4 s | 4,5 s | 3,1 s | 4459 → 3009 |
| otocic_736, 1 h | 52 s | 17–19 s | 15–16 s | 2027 → 1795 |
| karta_512, 1 h | 70 s | 23–26 s | 18–19 s | 7002 → 5074 |
| greben_768, 1 h | 421 s | 120 s | **64 s** | 16302 → 8398 |
| fraktal_1024, 0,5 h | 506 s, **prekinuto** | 70 s, **prekinuto** | **48 s, završeno** | 5212 (prekid) → 3482 |

Ukupno ≈ 2,4× (ravna mapa, bez dubokih bara) do ≈ 6,5× (strm teren s dubokim barama); na strmim terenima koji su ranije
prekidani simulacija sada stiže do kraja. **Cijena u tačnosti:** oba ograničenja mijenjaju model u rubnim režimima (vrlo
tanak i vrlo duboki sloj vode), pa se polje erozije pomjeri za ~2–3 % (RMS, glatki tereni) zbog Froudeovog limita i 0,1–3,4 %
zbog dubinskog ograničenja u odnosu na referencu s manjim Courantovim brojem; bilans vode i sedimenta ostaje tačan (testovi).
`--max-froude 0 --wave-depth-cap 0` vraća izvorni model.

**Lokalni (blokovski) vremenski korak** (`--local-dt`, eksperimentalno): mreža se dijeli na blokove od 16×16 ćelija, svaki dobije
korak 2^ℓ·δ, susjedni blokovi se razlikuju najviše za jedan nivo, a razmjena vode i sedimenta ide kroz registre protoka
(Berger–Colella), pa se masa čuva (testovi `LocalSteppingTests`). Teoretski broj ažuriranja ćelija pada 3,7–23× (npr. greben_768
9,3·10⁹ → 4,0·10⁸), ali u stvarnom mjerenju **nema dobitka pri jednakoj tačnosti**: ažuriranje ćelije je ~4× skuplje (granice
blokova, registri), a greška u vremenu raste s lokalnim Courantovim brojem. Zato je isključen; ostavljen je kao polazna tačka za
daljnji rad.

**AVX2 i kubni korijen bez dijeljenja:** ranije samo uključivanje `/arch:AVX2` nije donijelo ništa (petlje su bile ograničene dijeljenjem). Zato je kubni korijen u Manningovom trenju prepisan bez dijeljenja, a petlje protoka i vode ručno vektorizovane (AVX2 intrinzici) – vidi [docs/UBRZANJE.md](docs/UBRZANJE.md). Neiskorišteno: veći `--courant` (0,85–1,0) daje još 16–28 %
manje koraka, ali pogoršava tačnost, pa nije zadan.

## 12. Ograničenja numeričkog modela

- Hidraulika bez advekcijskog člana (lokalna inercijalna aproksimacija) – dobra za tok po terenu, manje tačna za
  nagle hidrauličke skokove.
- Erozija je empirijska: K_c, K_s, K_d i c_max su koeficijenti modela (kao kod Mei i Šťave), nisu kalibrisani
  na mjerenjima; apsolutne količine treba tumačiti kvalitativno.
- Za mape iz fajla skala terena je pretpostavka korisnika; rezultati zavise od veličine ćelije i visinskog raspona.
- Teren s karte: izvorni podaci (SRTM / EU-DEM) imaju rezoluciju ~30 m i opisuju površinu (moguće i krošnje),
  ne samo golo tlo; manje ćelije samo interpoliraju.
- Jedan materijal (bez slojeva tla, vegetacije), bez termalne erozije/klizanja kosina, kiša ravnomjerna u
  prostoru, infiltracija i isparavanje samo kao konstantne brzine (podrazumijevano isključeni).
- 8-bitni i JPEG ulazi imaju stepenice/artefakte koje model tretira kao stvarne neravnine.
- Eksplicitna šema: najdublja bara određuje Δt za cijelu mrežu, pa su velike mape i duge kiše spore
  (OpenMP ubrzava svaki korak; Froudeov limit i ograničenje dubine talasa smanjuju broj koraka, vidi odjeljak 11.1).
- Zatvoreni rub pravi bare uz rub mape; otvoreni rub je slobodan izliv.

Detaljnije: [docs/ALGORITHM_EXPLANATION.md, odjeljak 12](docs/ALGORITHM_EXPLANATION.md#12-ograničenja-modela).

## 13. Razlike u odnosu na fazu 1

**Zašto redizajn.** Raniji program `prs_swe` je bio benchmark performansi, a ne alat koji od height mape
pravi erodiranu height mapu:

| Zahtjev | Faza 1 (`prs_swe`) | Faza 2 (`prs_erosion`) |
|---|---|---|
| Ulaz: height mapa PNG/JPEG | nema – teren se generiše (fBm šum, `src/terrain.cpp`) | PNG 8/16 bita i JPEG, skala koju zadaje korisnik |
| Kiša u L/m² tokom zadatih sati | nema – konstanta u kodu `rain_rate = 0.002 m/s` (= 7200 mm/h) | ukupno [L/m²] + trajanje [h] → intenzitet, tačna raspodjela po koracima |
| Fizičko vrijeme | zadaje se broj koraka (Δt ≈ 0.05 s) | adaptivni Δt do kraja kiše i perioda oticanja (sati) |
| Izlaz | `.npy` snimci (float32) i CSV mjerenja | erodirana 16-bitna PNG height mapa u istoj skali + izvještaj |
| Tok vode | Mei cijevi s konstantnim presjekom A = 1 m², bez trenja | presjek l·h_f, Manningovo trenje, CFL s faktorom 2 |
| Erozija/transport | Mei bez Δt; konzervativni transport | relaksacija s Δt, kapacitet × dubina, nagib vodene površine; isti konzervativni transport |
| Fokus i izvršavanje | brzina 11 varijanti (SIMD, AVX2, OpenMP), ~3 min demo | ispravnost modela, serijski, testovi 1–10 |

Iz faze 1 su zadržane provjerene ideje: struktura Mei modela (protoci → voda → erozija → transport), ograničenje
odljeva K, konzervativni transport sedimenta kroz cijevi (`include/cell_ops.hpp`), dvostruko baferovanje i
raspored podataka po poljima (SoA) – sve prepisano čitljivije, u `double` preciznosti i bez SIMD/OpenMP koda.

Kod faze 1 (`src/kernels_*`, `src/driver_*`, `src/simulation.cpp`, `src/terrain.cpp`, `include/cell_ops.hpp`, …),
njeni testovi, benchmark skripte, rezultati mjerenja (`results/`) i generator ranijeg seminarskog dokumenta
**uklonjeni su iz radnog stabla**. Ništa nije izgubljeno: sve je u git historiji, posljednje stanje faze 1 je commit
`78e7b52` (`git show 78e7b52 --stat`, `git checkout 78e7b52 -- <putanja>`).

## 14. Struktura projekta

```
PRS-Projekat1/
├── CMakeLists.txt              biblioteka prs_erosion_core, program prs_erosion, testovi prs_erosion_tests
├── Pokreni.cmd                 izgradi (samo izmjene) i pokreni program; "Pokreni test" = testovi
├── assets/heightmaps/          primjeri height mapa iz priloga (3 × PNG 16-bit, PNG 8-bit, tekstura)
├── include/                    zaglavlja (Grid2D, Heightmap, HeightmapIO, Rainfall, SimulationConfig,
│                               SimulationState, VirtualPipesSolver, HydraulicErosion, ErosionSimulation,
│                               ImageWriter, ResultExport, ConsoleInput, TerrainMetadata, LocalTerrainServer, MathUtils)
├── src/                        implementacija (main.cpp = konzolni interfejs)
├── tests/                      prs_erosion_tests (testovi 1–10, metapodaci, lokalni server) + tests/data
├── third_party/stb/            stb_image, stb_image_write (MIT / Public Domain)
├── tools/                      terrain_picker.html – birač terena na karti (šalje PNG + .terrain.json programu)
├── scripts/                    erosion_demo.cmd/.ps1, run_experiments.py, visualize_results.py, (un)instaliraj_pokreni.cmd
├── docs/                       ALGORITHM_EXPLANATION.md, literature_review.md, slike
├── references/                 BibTeX literatura
├── output/                     rezultati simulacija (ne verzionišu se)
└── tereni/                     tereni primljeni iz birača (ne verzionišu se)
```

Slojevi: **numerika** (`VirtualPipesSolver`, `HydraulicErosion`, `ErosionSimulation`) ← **model terena**
(`Heightmap`, `TerrainMetadata`) ← **ulaz/izlaz** (`HeightmapIO`, `ImageWriter`, `ResultExport`,
`LocalTerrainServer`) ← **konzola** (`main.cpp`, `ConsoleInput`). Numerika ne zavisi od konzole, mreže ni od
biblioteke za slike.

## 15. Literatura, reference i licence

- X. Mei, P. Decaudin, B.-G. Hu, "Fast Hydraulic Erosion Simulation and Visualization on GPU", Pacific Graphics
  2007. DOI: 10.1109/PG.2007.15
- O. Šťava, B. Beneš, M. Brisbin, J. Křivánek, "Interactive Terrain Modeling Using Hydraulic Erosion", SCA 2008,
  str. 201–210. DOI: 10.2312/SCA/SCA08/201-210
- P. D. Bates, M. S. Horritt, T. J. Fewtrell, "A simple inertial formulation of the shallow water equations for
  efficient two-dimensional flood inundation modelling", Journal of Hydrology 387, 2010.
  DOI: 10.1016/j.jhydrol.2010.03.027
- Ostatak literature i obrazloženje svake razlike u odnosu na izvorne radove: [docs/ALGORITHM_EXPLANATION.md](docs/ALGORITHM_EXPLANATION.md#14-literatura).

Pregledane referentne implementacije (kod **nije** kopiran; implementacija je vlastita):
[dandrino/terrain-erosion-3-ways](https://github.com/dandrino/terrain-erosion-3-ways) (MIT; erozija česticama /
po gradijentu, nije model cijevi),
[juanguillermo-dev/terrain-erosion-simulation](https://github.com/juanguillermo-dev/terrain-erosion-simulation)
(DirectX prikaz terena s teselacijom; simulacija erozije nije implementirana),
[lanlou123/Webgl-Erosion](https://github.com/lanlou123/Webgl-Erosion) (MIT; GPU model cijevi po Mei 2007),
[Tangram Heightmapper](https://tangrams.github.io/heightmapper/) (MIT; uzor za birač terena – koristi iste
visinske pločice, ali izvozi sliku bez metapodataka o razmjeri).

Birač terena (`tools/terrain_picker.html`, vlastita implementacija): visine iz
[AWS Terrain Tiles](https://registry.opendata.aws/terrain-tiles/) (Mapzen, Terrarium format; SRTM data courtesy of
the U.S. Geological Survey; Produced using Copernicus data and information funded by the European Union - EU-DEM
layers), karta OpenTopoMap (CC-BY-SA, © OpenStreetMap contributors) i Esri, biblioteka Leaflet 1.9.4 (BSD-2).

Biblioteka **stb** (Sean Barrett, `third_party/stb`, MIT ili Public Domain po izboru) – vidi
[third_party/stb/README.md](third_party/stb/README.md).
