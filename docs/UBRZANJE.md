# Kako je ubrzana simulacija: OpenMP pragme i SIMD (AVX2)

Ovaj dokument jednostavno objašnjava kako je ubrzan algoritam virtuelnih cijevi u `prs_erosion`: koje su pragme
(dekoratori petlji) korištene, zašto baš te, kako izgledaju u kodu i koliko je ubrzanje izmjereno.

Sažetak u tri rečenice:

1. **Niti (OpenMP):** mreža se dijeli po redovima na sve jezgre procesora (`#pragma omp parallel for`).
2. **Vektori (SIMD):** unutar reda jedna instrukcija računa **4 ćelije odjednom** (AVX2, `__m256d` = 4 × double).
3. **Manje skupih operacija:** kubni korijen u formuli trenja je prepisan **bez dijeljenja**, jer je dijeljenje bilo
   usko grlo i širi vektori bez toga ne bi mnogo pomogli.

Rezultat je **bit po bit isti** za 1, 2, 4 ili 6 niti i sa ili bez AVX2 (provjereno MD5 sažetkom izlaznih visina).

## Ukupno ubrzanje u odnosu na naivnu implementaciju

**Naivna implementacija** je prva radna verzija simulatora (commit `2d5585b`, „faza 2“): serijski kod, bez OpenMP-a,
bez vektorizacije i bez kasnijih optimizacija algoritma (kubni korijen sa dijeljenjima, dva dijeljenja u formuli
trenja, provjere ruba u svakoj ćeliji, računaju se i suhi dijelovi mape). Izgrađena je istim kompajlerom (MSVC,
Release) i pokrenuta na istom računaru, sa istim terenom i istom kišom.

| Teren i kiša | Naivna (1 nit) | Konačna (6 niti, AVX2) | Ubrzanje | Vrijeme kraće za |
|---|---|---|---|---|
| 512 × 306, 100 mm / 1 h | 98,89 s | 9,89 s | **10,0 ×** | **90,0 %** |
| 1024 × 611, 50 mm / 15 min | 63,44 s | 4,43 s | **14,3 ×** | **93,0 %** |

Drugim riječima, konačna verzija je **9 do 13 puta (900–1330 %) brža** od naivne, odnosno ista simulacija traje
**90–93 % kraće**.

Kako je nastalo ovo ubrzanje (približno, teren 512 × 306):

| Korak | Vrijeme | Ubrzanje od naivne |
|---|---|---|
| naivna verzija (serijski) | 98,9 s | 1,0 × |
| + optimizacije algoritma i OpenMP, 1 nit (verzija prije ovog rada) | 52,0 s | 1,9 × |
| + AVX2 i korijen bez dijeljenja, 1 nit | 32,4 s | 3,1 × |
| + 6 niti (OpenMP) | 9,9 s | 10,0 × |

Napomena o mjerenju: naivna verzija nema ograničenje brzine talasa u dubokoj vodi i Froudeovo ograničenje brzine
(dodani kasnije), pa za isti događaj pravi više vremenskih koraka (5599 prema 3923, odnosno 878 prema 433). Gornja
tabela poredi ono što korisnika zanima: **koliko traje ista simulacija**. Ako se poredi samo brzina jednog koraka
(vrijeme / broj koraka), ubrzanje je **7,0 ×** na oba terena (17,7 ms → 2,5 ms, odnosno 72,3 ms → 10,2 ms po
koraku), tj. jedan korak je **86 % kraći**.

## Rezultat ukratko (prije i poslije ovog rada)

Procesor Intel i5-9400 (6 jezgri, AVX2), MSVC 19.51, Release, `/openmp:llvm`. Teren 512 × 306, 100 mm kiše za 1 h
(3923 koraka):

| Verzija | 1 nit | 6 niti |
|---|---|---|
| prije (samo OpenMP) | 52,0 s | 12,3 s |
| **poslije (OpenMP + AVX2 + korijen bez dijeljenja)** | **32,4 s** | **9,9 s** |
| ubrzanje poslije / prije | **1,61 ×** | **1,24 ×** |

Od prvobitne jednonitne verzije (52,0 s) do nove na 6 niti (9,9 s) ubrzanje je **5,3 ×**. Sama faza protoka (najskuplji
dio) je sa ~27 s pala na 14,2 s na jednoj niti i na **3,1 s** na šest niti.


---

## 1. Gdje se troši vrijeme

Jedan vremenski korak simulacije ima šest faza (Mei i dr. 2007). Program sada mjeri vrijeme svake faze i ispisuje ga
na kraju (`Vrijeme po fazama: ...`). Prije ubrzanja, na terenu 512 × 306, 100 mm kiše za 1 h, jedna nit:

| Faza | Funkcija | Vrijeme | Udio |
|---|---|---|---|
| kiša | `VirtualPipesSolver::addRain` | 0,3 s | 1 % |
| **protoci kroz cijevi** | `computeOutflowFlux` | **27,4 s** | **52 %** |
| voda i brzina | `updateWaterAndVelocity` | 10,6 s | 20 % |
| erozija | `HydraulicErosion::erodeAndDeposit` | 9,7 s | 18 % |
| transport sedimenta | `transportSediment` | 4,6 s | 9 % |

Zaključak: više od pola vremena odlazi na **protoke kroz virtuelne cijevi**, pa je tu ubrzanje najvažnije. Za svaku
ćeliju se računaju 4 cijevi, a u svakoj cijevi Manningovo trenje traži `h^(7/3)`, tj. kubni korijen.

---

## 2. Petlje prije i poslije: šta pragma zapravo radi

U ovom poglavlju su tri petlje iz simulatora, svaka u dvije verzije: **prije** (naivna, serijska verzija, commit
`2d5585b`) i **poslije** (sadašnji kod). Uz svaku je objašnjeno šta tačno radi pragma iznad petlje i zašto je
petlja zbog nje brža. Kod je malo skraćen (bez komentara), ali logika je ista kao u fajlovima.

### 2.1 Šta kompajler napravi od `#pragma omp parallel for`

Pragma je uputstvo kompajleru. Bez OpenMP-a (`/openmp` isključen) kompajler je jednostavno preskoči i petlja radi
serijski, kao i prije. Sa OpenMP-om, petlja

```cpp
#pragma omp parallel for schedule(static)
for (int i = 0; i < n; ++i)
    d[i] += kisa;
```

postaje (pojednostavljeno) ovo:

```cpp
// 1. "parallel": pokreni tim od T niti (T = broj jezgri ili OMP_NUM_THREADS)
{
    const int t = omp_get_thread_num();     // redni broj ove niti: 0, 1, ..., T-1
    const int T = omp_get_num_threads();
    // 2. "for" + schedule(static): svaka nit dobije svoj, unaprijed određen komad iteracija
    const int komad = (n + T - 1) / T;
    const int od = t * komad, doo = std::min(n, od + komad);
    for (int i = od; i < doo; ++i)          // ista petlja, ali samo nad svojim komadom
        d[i] += kisa;
    // 3. implicitna barijera: nit čeka ostale; tek kad SVE završe, program ide dalje
}
```

Za mrežu od 156 672 ćelije i 6 niti to izgleda ovako:

```text
nit 0: i =      0 ..  26 111  ─┐
nit 1: i =  26 112 ..  52 223   │
nit 2: i =  52 224 ..  78 335   ├─ rade ISTOVREMENO, svaka na svojoj jezgri
nit 3: i =  78 336 .. 104 447   │
nit 4: i = 104 448 .. 130 559   │
nit 5: i = 130 560 .. 156 671  ─┘  -> barijera -> nastavak programa
```

Svaka nit obavi šestinu posla, pa petlja traje (u idealnom slučaju) šest puta kraće. Pravilo koje to omogućava:
**iteracije ne smiju zavisiti jedna od druge** (ćelija `i` ne smije čitati ono što u istoj petlji piše ćelija `j`).

### 2.2 Petlja 1: kiša (najjednostavnija)

**Prije** – jedna nit prolazi kroz sve ćelije:

```cpp
for (std::size_t i = 0; i < n; ++i)
    d[i] += depthMeters;               // kiša pada svuda, jednako
```

**Poslije** – niti dijele mrežu, a kiša pada samo ispod oblaka:

```cpp
#pragma omp parallel for schedule(static) if (s.cellCount() >= kMinCelijaZaParalelizaciju)
for (std::ptrdiff_t i = 0; i < n; ++i)
    d[i] += depthMeters * static_cast<double>(m[i]);   // m[i] = 1 ispod oblaka, 0 izvan
```

Šta radi svaki dio:

| Dio | Šta radi | Zašto pomaže |
|---|---|---|
| `parallel for` | dijeli iteracije na niti (kao u 2.1) | 6 jezgri radi istovremeno |
| `schedule(static)` | podjela na jednake komade unaprijed | sve iteracije traju isto, pa nema potrebe za usklađivanjem tokom rada (najmanja režija) |
| `if (...)` | na maloj mreži petlja ostaje serijska | pokretanje niti košta nekoliko µs; za 1 200 ćelija to je skuplje od samog računa |
| `std::ptrdiff_t` | označen brojač | MSVC u OpenMP petlji ne prihvata `std::size_t` |
| `* m[i]` umjesto `if (m[i])` | bez grananja | procesor ne mora pogađati granu, a kompajler lakše vektorizuje |

### 2.3 Petlja 2: protoci kroz cijevi (najskuplja faza)

**Prije** – dvostruka petlja; za svaku ćeliju četiri provjere ruba i `continue` za suhu ćeliju:

```cpp
for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x)
    {
        const std::size_t i = s.water.index(x, y);
        if (d[i] <= 0.0) { fL[i] = fR[i] = fT[i] = fB[i] = 0.0; continue; }   // suha ćelija
        const double left   = (x > 0)     ? pipeOutflow(fL[i], ..., b[i - 1], ...) : rub(...);
        const double right  = (x < W - 1) ? pipeOutflow(fR[i], ..., b[i + 1], ...) : rub(...);
        const double top    = (y > 0)     ? pipeOutflow(fT[i], ..., b[i - W], ...) : rub(...);
        const double bottom = (y < H - 1) ? pipeOutflow(fB[i], ..., b[i + W], ...) : rub(...);
        const double k = ...;              // odljev ne smije premašiti vodu u ćeliji
        fL[i] = left * k;  fR[i] = right * k;  fT[i] = top * k;  fB[i] = bottom * k;
    }
```

**Poslije** – redovi se dijele nitima, rub je izdvojen, suhi blokovi se preskaču, a 4 ćelije se računaju odjednom:

```cpp
#pragma omp parallel for schedule(guided) if (s.cellCount() >= kMinCelijaZaParalelizaciju)
for (int y = 1; y < H - 1; ++y)                 // (1) svaki red je jedan posao za nit
{
    celijaNaRubu(0, y);                         // (2) rubne ćelije posebno
    celijaNaRubu(W - 1, y);
    for (int x0 = 1; x0 < W - 1; x0 += 64)      // (3) blokovi od 64 ćelije
    {
        const int x1 = std::min(x0 + 64, W - 1);
        if (nemaVodeU(x0, x1)) { upisiNule(x0, x1); continue; }   // suh blok
        // (4) AVX2: po 4 ćelije; vrati prvu neobrađenu ćeliju
        int x = kernels::fluxInteriorAvx2(args, red + x0, red + x1) - red;
        for (; x < x1; ++x)                     // ostatak bloka (< 4 ćelije) skalarno
            ... ista formula kao prije, bez grananja (mokra ? left * k : 0.0) ...
    }
}
```

Šta je donijela svaka promjena:

| Promjena | Šta radi | Zašto je petlja brža |
|---|---|---|
| (1) `parallel for` po redovima `y` | svaka nit dobije cijele redove | redovi su nezavisni (ćelija piše samo svoje protoke, a čita teren i vodu koji se u ovoj fazi ne mijenjaju) |
| (1) `schedule(guided)` | prvo veliki komadi redova, pa sve manji; nit koja završi uzme sljedeći | redovi nisu jednako skupi (suhi blokovi se preskaču); sa `static` bi nit sa „mokrim“ redovima kasnila, a ostale čekale na barijeri |
| (2) rub izdvojen | unutrašnja petlja nema `x > 0`, `x < W-1`, ... | 4 poređenja manje po ćeliji, a petlja je ista za svaku ćeliju (preduslov za SIMD) |
| (3) suhi blokovi | blok od 64 ćelije bez vode se samo popuni nulama | na suhom dijelu mape (npr. izvan oblaka) nema računa |
| (4) AVX2 | jedna instrukcija računa 4 ćelije | 4 puta manje instrukcija za isti posao (vidi poglavlje 4) |
| bez `continue` | `mokra ? x : 0.0` umjesto preskakanja | petlja bez skokova se može vektorizovati |

**Zašto nije `collapse(2)` nad `y` i `x`:** tada bi niti dobile pojedinačne ćelije iz sredine reda, pa ne bi bilo
ni blokova od 64 ćelije ni AVX2 petlje kroz red. Redova ima stotine (mnogo više nego niti), pa je posla dovoljno.

### 2.4 Petlja 3: voda i brzina (redukcija)

Ova petlja osim nove dubine računa i **najveću brzinu talasa** u cijeloj mreži (od nje zavisi sljedeći Δt).

**Prije** – jedna nit, pa jedna promjenjiva `maxWave` nije problem:

```cpp
for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x)
    {
        ...                                              // nova dubina i brzina ćelije
        const double wave = 2.0 * std::sqrt(g * after) + std::max(std::abs(ui), std::abs(vi));
        st.maxWaveSpeed = std::max(st.maxWaveSpeed, wave);
    }
```

**Pogrešno paralelizovano** – samo dodata pragma:

```cpp
#pragma omp parallel for                // GREŠKA: sve niti čitaju i pišu ISTU promjenjivu
for (int y = 0; y < H; ++y)
    ... maxWave = std::max(maxWave, wave); ...
```

Dvije niti mogu istovremeno pročitati staru vrijednost (npr. 3,0), jedna upiše 5,0, a druga odmah zatim 4,0 – i
maksimum 5,0 je izgubljen (**utrka**, engl. race condition). Rezultat bi se mijenjao od pokretanja do pokretanja.

**Poslije** – `reduction`:

```cpp
#pragma omp parallel for schedule(guided) if (s.cellCount() >= kMinCelijaZaParalelizaciju) \
    reduction(+ : boundaryOut, negCorrection) reduction(max : maxWave, maxSpeed2, maxDepth)
for (int y = 0; y < H; ++y)
{
    // lambda je UNUTAR petlje (vidi ispod)
    const auto cell = [&](int x) { ...; maxWave = std::max(maxWave, wave); };
    cell(0);                                         // prva ćelija reda skalarno
    kernels::waterInteriorAvx2(args, red + 1, red + W - 1, acc);   // unutrašnjost po 4 ćelije
    ...                                              // ostatak reda skalarno
}
```

Šta `reduction(max : maxWave)` radi „ispod haube“:

```cpp
// svaka nit dobije PRIVATNU kopiju, početna vrijednost = najmanji mogući broj (za + bi bila 0)
double maxWave_nit = std::numeric_limits<double>::lowest();
for (moji redovi) ... maxWave_nit = std::max(maxWave_nit, wave);   // bez čekanja na druge niti
// na kraju petlje OpenMP spoji kopije: maxWave = max(maxWave, maxWave_nit_0, ..., maxWave_nit_5)
```

Niti dakle nikad ne pišu u istu memoriju tokom petlje (nema utrke i nema čekanja), a spajanje na kraju je samo
6 poređenja. Maksimum ne zavisi od redoslijeda spajanja, pa je Δt bit po bit isti za bilo koji broj niti.

Lambda `cell` je namjerno definisana **unutar** petlje: tako uhvati privatnu kopiju `maxWave` te niti. Da je
definisana prije pragme, uhvatila bi zajedničku promjenjivu i utrka bi se vratila.

### 2.5 Isti račun skalarno i sa AVX2 (4 ćelije odjednom)

Pojednostavljen primjer: visina vodene površine η = b + d, koju petlja protoka računa za svaku ćeliju.

**Skalarno** – jedna ćelija po iteraciji, jedno sabiranje po instrukciji:

```cpp
for (int x = x0; x < x1; ++x)
    eta[x] = b[x] + d[x];               // 1 instrukcija = 1 sabiranje
```

**AVX2** – petlja ide u koracima od 4, a registar `__m256d` drži 4 broja:

```cpp
int x = x0;
for (; x + 4 <= x1; x += 4)
{
    const __m256d bv = _mm256_loadu_pd(b + x);           // učitaj b[x], b[x+1], b[x+2], b[x+3]
    const __m256d dv = _mm256_loadu_pd(d + x);           // učitaj d[x .. x+3]
    _mm256_storeu_pd(eta + x, _mm256_add_pd(bv, dv));    // 1 instrukcija = 4 sabiranja
}
for (; x < x1; ++x)                                      // ostatak (0–3 ćelije) skalarno
    eta[x] = b[x] + d[x];
```

```text
registar bv:  [ b0 | b1 | b2 | b3 ]
registar dv:  [ d0 | d1 | d2 | d3 ]
_mm256_add_pd ─────────────────────
rezultat:     [ b0+d0 | b1+d1 | b2+d2 | b3+d3 ]   <- jedna instrukcija
```

`if` unutar petlje se ne može izvršiti „za pola registra“, pa se zamjenjuje **maskom**: uslov daje masku (sve
jedinice ili sve nule po kanalu), a rezultat se bira sa `_mm256_blendv_pd` ili `_mm256_and_pd` (detalji u 4.2).

### 2.6 Kako se sve slaže

```text
6 niti (OpenMP)        ×  4 ćelije po instrukciji (AVX2)  ×  manje posla (rub, suhi blokovi)
redovi mreže idu na       unutar reda                        svaka ćelija jeftinija
različite jezgre
```

Niti dijele mrežu na jezgre, AVX2 ubrzava rad svake jezgre, a optimizacije algoritma smanjuju sam posao. Zato se
ubrzanja množe: faza protoka je sa ~27 s (1 nit, prije ovog rada) pala na 3,1 s (6 niti, AVX2).

---

## 3. OpenMP: podjela posla na niti (jezgre)

### 3.1 Zašto se petlje uopšte smiju paralelizovati

Svaka faza je napisana tako da ćelija **piše samo svoje podatke**, a od susjeda samo **čita** podatke koji se u toj
fazi ne mijenjaju. Gdje bi ćelija čitala nešto što susjed u istoj fazi mijenja (teren u fazi erozije, sediment u
fazi transporta), koristi se **dvostruki bafer** (čita se stari niz, piše novi, pa se zamijene sa `swap`).
Zato redoslijed obilaska ne utiče na rezultat i nisu potrebni `critical` ni `atomic` (koji bi niti tjerali da čekaju
jedna drugu).

### 3.2 `#pragma omp parallel for` – osnovna pragma

Iteracije petlje se podijele nitima. Najjednostavniji primjer je kiša (`VirtualPipesSolver.cpp`):

```cpp
#pragma omp parallel for schedule(static) if (s.cellCount() >= kMinCelijaZaParalelizaciju)
for (std::ptrdiff_t i = 0; i < n; ++i)
    d[i] += depthMeters * static_cast<double>(m[i]);   // m[i] = 1 ispod oblaka, 0 izvan
```

- Brojač petlje je **označen** tip (`std::ptrdiff_t`, `int`): MSVC u OpenMP petlji ne prihvata `std::size_t`.
- Bez grananja (`if (m[i]) ...`) petlja ostaje jednostavna, a `d + 0` je bit-tačno jednako `d`.

### 3.3 `schedule(...)` – kako se iteracije dijele

| Raspored | Kako dijeli | Gdje je korišten i zašto |
|---|---|---|
| `schedule(static)` | unaprijed, na jednake komade | kiša, gubici vode, maska oblaka: svaka iteracija traje isto |
| `schedule(guided)` | prvo veliki komadi, pa sve manji; slobodna nit uzima sljedeći | protoci, voda, erozija, transport: redovi **nisu jednako skupi** (suhi dijelovi reda se preskaču, vidi 3.7), pa bi `static` ostavio neke niti bez posla |
| `schedule(dynamic, 1)` | po jedan komad, na zahtjev | lokalni vremenski korak (blokovi vrlo različite cijene) |

Primjer (protoci, `computeOutflowFlux`):

```cpp
#pragma omp parallel if (s.cellCount() >= kMinCelijaZaParalelizaciju)
{
#pragma omp for schedule(guided)
    for (int y = 1; y < H - 1; ++y)   // svaki red je jedan posao
    {
        ...
    }
}
```

### 3.4 `if (...)` – paralelno samo kad se isplati

Pokretanje i usklađivanje niti košta nekoliko mikrosekundi. Na malim mrežama (testovi 40 × 30, 96 × 96) to je bilo
skuplje od samog računa, pa paralelizacija kreće tek od 16 384 ćelija (128 × 128):

```cpp
inline constexpr std::size_t kMinCelijaZaParalelizaciju = 16384;
#pragma omp parallel for ... if (s.cellCount() >= kMinCelijaZaParalelizaciju)
```

### 3.5 `reduction(+ : ...)` i `reduction(max : ...)` – zbir i maksimum preko svih niti

Faza vode, osim nove dubine, računa i **najveću brzinu talasa** (za sljedeći Δt, CFL uslov) i zbir korekcija.
Kad bi sve niti pisale u istu promjenjivu, rezultat bi bio pogrešan (utrka). `reduction` svakoj niti da **privatnu
kopiju**, a na kraju ih spoji:

```cpp
double negCorrection = 0.0, maxWave = 0.0, maxSpeed2 = 0.0, maxDepth = 0.0;
#pragma omp parallel for schedule(guided) if (s.cellCount() >= kMinCelijaZaParalelizaciju) \
    reduction(+ : boundaryOut, negCorrection) reduction(max : maxWave, maxSpeed2, maxDepth)
for (int y = 0; y < H; ++y)
{
    ...
    maxWave = std::max(maxWave, wave);
}
```

- `reduction(max : ...)` postoji tek od OpenMP 3.1, pa MSVC treba prekidač **`/openmp:llvm`** (klasični `/openmp` je
  OpenMP 2.0).
- Maksimum ne zavisi od redoslijeda, pa je Δt **isti** za bilo koji broj niti. Zbir realnih brojeva zavisi od
  redoslijeda u posljednjoj cifri, ali ti zbirovi ulaze samo u statistiku (izvještaj), nikad u stanje simulacije.
- Isto je urađeno i za gubitke vode (`applyLosses`): `reduction(+ : removed) reduction(max : remaining)`.

**Zamka:** pomoćna lambda koja dira redukcijske promjenjive mora biti definisana **unutar** tijela petlje. Lambda
definisana prije `#pragma omp parallel for` uhvatila bi zajedničku (a ne privatnu) promjenjivu i nastala bi utrka:

```cpp
for (int y = 0; y < H; ++y)
{
    // Lambda je NAMJERNO unutar petlje: hvata privatne (po niti) kopije redukcija.
    const auto cell = [&](int x) { ... maxWave = std::max(maxWave, wave); };
    ...
}
```

### 3.6 `parallel` + `for` + `nowait` + `barrier`

`#pragma omp parallel for` je skraćenica za dvije pragme: `parallel` (napravi tim niti) i `for` (podijeli petlju).
U fazi protoka su napisane odvojeno, jer mjerna verzija (`-DPRS_PROFIL_NITI=1`) bilježi kad je **svaka nit završila
svoj dio**, prije čekanja na ostale. Za to se uklanja implicitna barijera na kraju petlje (`nowait`), vrijeme se
zabilježi, pa se barijera postavi ručno:

```cpp
#pragma omp parallel
{
    const double tPocetak = omp_get_wtime();
#pragma omp for schedule(guided) nowait
    for (int y = 1; y < H - 1; ++y) { ... }
    profil::zabiljezi(omp_get_thread_num(), tPocetak, omp_get_wtime());
#pragma omp barrier
}
```

### 3.7 Preskakanje suhih blokova (manje posla, ne više niti)

Ćelija bez vode ne može ništa poslati, pa su njene četiri cijevi nula. Red se dijeli na blokove od 64 ćelije; ako u
bloku nema vode, cijeli račun se preskače. Zato su redovi nejednako skupi i zato `schedule(guided)`. Sa oblakom koji
pokriva samo dio mape ovo štedi još više (na suhom dijelu mape protoci se uopšte ne računaju).

### 3.8 `collapse(2)` – spajanje ugniježđenih petlji

`collapse(2)` dvije ugniježđene petlje pretvori u jedan prostor od `H · W` iteracija, pa se posao dobro dijeli i
kad redova ima malo. Korišten je pri pravljenju maske oblaka (`RainArea::mask`):

```cpp
#pragma omp parallel for collapse(2) schedule(static) if (width * height >= 16384)
for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
        m[y * width + x] = covers(x, y) ? 1 : 0;
```

U glavnim petljama `collapse` **namjerno nije** korišten: redova ima stotine (više nego niti), a unutrašnja petlja
po `x` mora ostati cijela jer se ona vektorizuje (4 ćelije odjednom) i jer su prva i posljednja kolona rubne ćelije
koje se računaju posebno.

### 3.9 `#pragma omp simd` – i zašto nije dovoljna na MSVC-u

`#pragma omp simd` kaže kompajleru: iteracije ove petlje su nezavisne, vektorizuj je. Na GCC-u i Clangu se koristi
(makro `PRS_OMP_SIMD`). Na MSVC-u je provjereno:

```
cl /openmp:llvm t.cpp            -> error C7660: 'simd': requires '-openmp:experimental'
cl /openmp:llvm /openmp:experimental  -> info C5002: Omp simd loop not vectorized due to reason '1200'
```

Dakle, uz `/openmp:llvm` (potreban za `reduction(max)`) MSVC `omp simd` ne prihvata, a i kad ga prihvati, petlju s
`std::max`, `? :` i dijeljenjem **ne vektorizuje**. Zato su dvije najskuplje petlje napisane ručno, AVX2 intrinzicima.

---

## 4. SIMD: 4 ćelije u jednoj instrukciji (AVX2)

### 4.1 Ideja

AVX2 registar (`__m256d`) drži 4 broja tipa `double`. `_mm256_add_pd(a, b)` sabere 4 para brojeva odjednom. Petlja
po ćelijama reda zato ide u koracima od 4; ostatak reda (< 4 ćelije) i rubne ćelije računa obični (skalarni) kod.

Isto kao na vježbama (`vektorizacija/src/particle_update_avx2.cpp`):

- AVX2 kod je u **zasebnom fajlu** (`src/VirtualPipesAvx2.cpp`) koji se jedini prevodi sa `/arch:AVX2`
  (GCC/Clang: `-mavx2`), pa ostatak programa radi i na procesoru bez AVX2;
- program pri pokretanju **provjeri procesor** (`__cpuid`, `_xgetbv`) i AVX2 petlje koristi samo ako postoje;
- **grananje se zamjenjuje maskama**: uslov daje masku (`_mm256_cmp_pd`), a vrijednost se bira sa
  `_mm256_blendv_pd` ili `_mm256_and_pd`.

### 4.2 Primjer: jedna cijev za 4 ćelije

Skalarno (jedna ćelija):

```cpp
const double h  = std::max(etaHere, etaNb) - std::max(bHere, bNb);  // dubina toka
const double f0 = fOld + gravityDt * std::min(h, depthCap) * dEta;   // ubrzanje
const bool vrijedi = (fOld > 0.0 || dEta > 0.0) && (h > minDepth) && (f0 > 0.0);
return vrijedi ? f : 0.0;
```

AVX2 (četiri ćelije, `VirtualPipesAvx2.cpp`):

```cpp
const __m256d h  = _mm256_sub_pd(maxd(etaHere, etaNb), maxd(bHere, bNb));
const __m256d f0 = _mm256_add_pd(fOld,
                     _mm256_mul_pd(_mm256_mul_pd(gravityDt, mind(h, depthCap)), dEta));
const __m256d vrijedi = _mm256_and_pd(_mm256_and_pd(_mm256_or_pd(gt(fOld, zero), gt(dEta, zero)),
                                                    gt(h, minDepth)), gt(f0, zero));
return _mm256_and_pd(vrijedi, f);   // maska ? f : 0
```

### 4.3 Kako je sačuvana bit-identičnost

AVX2 verzija daje **potpuno iste bitove** kao skalarna, jer:

- svaka operacija je ista IEEE-754 operacija istim redoslijedom (`(a + b) + c`, ne `a + (b + c)`);
- nema FMA (`a·b + c` u jednoj instrukciji zaokružuje drugačije); za GCC/Clang je dodano `-ffp-contract=off`;
- `std::max(a, b)` se piše kao `_mm256_max_pd(b, a)` – obje vraćaju `a` kad su brojevi jednaki (važno za +0 i −0);
- izbor `uslov ? x : 0` je `_mm256_and_pd(maska, x)` – daje tačno `+0.0` kao skalarni kod.

Varijablom okruženja `PRS_SIMD=0` AVX2 se isključuje (radi poređenja); rezultat je isti, samo sporiji.

---

## 5. Uklanjanje dijeljenja iz kubnog korijena

Manningovo trenje traži `h^(7/3) = h² · ∛h` u **svakoj cijevi u svakom koraku**. Ranija verzija je računala `∛h`
Halleyevim iteracijama, sa **dva dijeljenja** po korijenu, plus jedno za samo trenje. Dijeljenje je najsporija
aritmetička operacija (latencija ~14 ciklusa, a jedinica za dijeljenje ne radi više dijeljenja istovremeno), pa je
petlja čekala na nju. Širi vektor malo pomaže ako je usko grlo dijeljenje.

Nova verzija (`MathUtils.hpp`) računa **recipročni** kubni korijen `r = h^(-1/3)` samo množenjem:

```cpp
// 1. procjena iz bitova float broja (isti trik kao poznati brzi 1/√x), greška < 3,5 %
const std::uint32_t bits = std::bit_cast<std::uint32_t>(static_cast<float>(x));
double r = static_cast<double>(std::bit_cast<float>(kInvCbrtMagic - bits / 3u));
// 2. četiri Newtonove iteracije, BEZ dijeljenja: greška 3e-2 -> 2e-3 -> 2e-5 -> 5e-10 -> 1e-16
for (int k = 0; k < 4; ++k)
    r = r * (4.0 / 3.0 - (x * (r * r * r)) * (1.0 / 3.0));
return x * (r * r);   // ∛x = x · r²
```

- Relativna greška je < 1·10⁻¹⁵ (test `Erosion / kubni_korijen` traži < 1·10⁻¹³; izmjereno 6,7·10⁻¹⁶).
- Cjelobrojno dijeljenje sa 3 u AVX2 verziji je tačno (`x · 0xAAAAAAAB >> 33`), pa obje verzije daju isti broj.
- Po cijevi ostaje **jedno** dijeljenje (u formuli trenja), a u AVX2 se ono radi za 4 cijevi jednom instrukcijom.

Napomena: bez AVX2 ova verzija je na jednoj niti **sporija** od stare (više množenja nego što je uštedjeno
dijeljenja), ali radi na svim procesorima isto, a na x86-64 procesorima posljednjih ~10 godina AVX2 postoji.

---

## 6. Izmjerena ubrzanja

Svako mjerenje je jedno pokretanje `prs_erosion.exe --no-render` (bez crtanja slika). „SIMD 0" znači `PRS_SIMD=0`
(samo skalarni kod), „SIMD 1" je normalan rad sa AVX2. Vremena faza su iz ispisa `Vrijeme po fazama`.

### Teren 512 × 306, 100 mm / 1 h, 3923 koraka

| Verzija | Niti | Ukupno | Protoci | Voda | Erozija | Transport |
|---|---|---|---|---|---|---|
| prije | 1 | 51,99 s | | | | |
| prije | 2 | 26,74 s | | | | |
| prije | 4 | 15,13 s | | | | |
| prije | 6 | 12,27 s | | | | |
| poslije, SIMD 0 | 1 | 69,23 s | 44,53 | 10,36 | 9,55 | 4,48 |
| poslije, SIMD 0 | 6 | 15,20 s | 8,64 | 2,44 | 1,99 | 1,99 |
| **poslije, SIMD 1** | 1 | **32,39 s** | 14,19 | 3,98 | 9,42 | 4,51 |
| **poslije, SIMD 1** | 2 | **17,39 s** | 7,37 | 2,35 | 4,84 | 2,64 |
| **poslije, SIMD 1** | 4 | **10,91 s** | 3,95 | 2,16 | 2,59 | 2,04 |
| **poslije, SIMD 1** | 6 | **9,89 s** | 3,13 | 2,33 | 2,14 | 2,11 |

### Teren 1024 × 611, 50 mm / 15 min, 433 koraka

| Verzija | Niti | Ukupno | Protoci | Voda | Erozija | Transport |
|---|---|---|---|---|---|---|
| prije | 1 | 23,05 s | | | | |
| prije | 2 | 12,33 s | | | | |
| prije | 4 | 6,80 s | | | | |
| prije | 6 | 5,31 s | | | | |
| poslije, SIMD 0 | 1 | 31,94 s | 20,51 | 4,55 | 4,57 | 2,12 |
| poslije, SIMD 0 | 6 | 10,31 s | 5,39 | 1,93 | 1,36 | 1,41 |
| **poslije, SIMD 1** | 1 | **16,11 s** | 6,71 | 2,01 | 4,77 | 2,39 |
| **poslije, SIMD 1** | 2 | **8,11 s** | 3,15 | 1,16 | 2,32 | 1,32 |
| **poslije, SIMD 1** | 4 | **5,42 s** | 1,69 | 1,17 | 1,40 | 1,02 |
| **poslije, SIMD 1** | 6 | **4,43 s** | 1,25 | 1,20 | 0,90 | 0,96 |

### Ubrzanje i efikasnost po broju niti (nova verzija, SIMD 1)

Ubrzanje S(p) = T(1) / T(p), efikasnost E(p) = S(p) / p.

| Niti | 512 × 306: S | E | 1024 × 611: S | E |
|---|---|---|---|---|
| 2 | 1,86 | 93 % | 1,99 | 99 % |
| 4 | 2,97 | 74 % | 2,97 | 74 % |
| 6 | 3,28 | 55 % | 3,64 | 61 % |

Šta se vidi iz tabela:

- **AVX2 + korijen bez dijeljenja** ubrzava protoke **3,1 ×** na jednoj niti (44,5 s → 14,2 s), a fazu vode 2,6 ×.
- **Bez AVX2** nova verzija je na jednoj niti sporija od stare (69 s prema 52 s): korijen bez dijeljenja ima više
  množenja, a dobit dolazi tek kad se 4 ćelije računaju odjednom. Zato program AVX2 uključuje automatski.
- **Niti i vektori se sabiraju**: na 6 niti ukupno 9,9 s prema 12,3 s stare verzije (1024 × 611: 4,4 s prema 5,3 s).

### Zašto 6 niti ne daje 6 × ubrzanja

Jedan korak čita i piše ~40 nizova veličine mreže (teren, voda, 4 protoka, brzine, sediment, pomoćni baferi). Za
teren 512 × 306 to je oko 50 MB prometa sa memorijom po koraku – mnogo više nego što stane u keš procesora (9 MB).
Kad je račun ubrzan vektorima, jezgre **čekaju memoriju**, a memorijska magistrala je zajednička za sve jezgre. Zato
faze voda/erozija/transport sa 4 na 6 niti skoro da se ne ubrzavaju (npr. voda 2,16 s → 2,33 s), dok protoci (najviše
računa po bajtu) i dalje rastu. Stara verzija je imala bolju efikasnost (4,2 × na 6 niti) upravo zato što je bila
sporija u računu, pa memorija nije bila usko grlo.

---

## 7. Provjera da su rezultati isti

Za svako pokretanje je izračunat MD5 sažetak fajla izlaznih visina terena (prvih 10 znakova u tabeli):

| Teren | Stara verzija (1, 2, 4, 6 niti) | Nova verzija (1, 2, 4, 6 niti, SIMD 0 i 1) |
|---|---|---|
| 512 × 306 | `2285670CED` (svih 4 isto) | `A9D34D5E5E` (svih 6 isto) |
| 1024 × 611 | `D30E752953` (svih 4 isto) | `9E43E2A39A` (svih 6 isto) |

- Unutar nove verzije rezultat je **bit po bit isti** za bilo koji broj niti i sa ili bez AVX2.
- Stara i nova verzija se razlikuju u posljednjim decimalama, jer se kubni korijen računa drugim postupkom (oba su
  tačna na ~10⁻¹⁵, ali ne zaokružuju isto). To nije greška paralelizacije; svih 57 testova (bilans mase vode i
  sedimenta, simetrija, velika mreža na kojoj rade niti) prolazi.


---

## 8. Kako ponoviti mjerenja

```powershell
# Windows, iz korijena projekta, nakon .\Pokreni test
$env:OMP_NUM_THREADS = 6      # broj niti (1 = serijski)
$env:PRS_SIMD = 1             # 0 = bez AVX2 (samo skalarni kod)
build-vs\Release\prs_erosion.exe --input tereni\<teren>.png --rain 100 --hours 1 `
    --no-render --csv --out output\mjerenje
```

Program na kraju ispiše `Vrijeme izvršavanja` i `Vrijeme po fazama`. Bit-identičnost se provjerava poređenjem
`<ime>_eroded_heights.csv` (17 značajnih cifara) između pokretanja, npr. `Get-FileHash ... -Algorithm MD5`.
