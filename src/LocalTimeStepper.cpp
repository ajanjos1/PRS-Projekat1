#include "LocalTimeStepper.hpp"

#include "HydraulicErosion.hpp"
#include "MathUtils.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#ifdef _OPENMP
#include <omp.h>
#endif

namespace prs
{
    namespace
    {
        constexpr double kMaxTimeStepGrowth = 1.25; // isto kao u ErosionSimulation
        constexpr int kHardMaxLevel = 12;

        // Ista formula kao VirtualPipesSolver::pipeOutflow (Mei 2007 + poluimplicitno Manningovo trenje), bez
        // grananja. Kopija je namjerna: prototip ne mijenja postojeći solver.
        inline double pipe(double fOld, double bHere, double etaHere, double bNb, double etaNb, double gravityDt,
                           double frictionCoefficient, double minDepth, double depthCap)
        {
            const double dEta = etaHere - etaNb;
            const double h = std::max(etaHere, etaNb) - std::max(bHere, bNb);
            const double hs = std::max(h, minDepth);
            const double h73 = powSevenThirds(hs);
            const double f0 = fOld + gravityDt * std::min(h, depthCap) * dEta;
            const double fTrenje = f0 * h73 / (h73 + frictionCoefficient * fOld);
            const double f = (frictionCoefficient > 0.0 && fOld > 0.0) ? fTrenje : f0;
            const bool vrijedi = (fOld > 0.0 || dEta > 0.0) && (h > minDepth) && (f0 > 0.0);
            return vrijedi ? f : 0.0;
        }
    }

    LocalTimeStepper::LocalTimeStepper(const SimulationConfig& config, SimulationState& state)
        : _cfg(config), _s(state)
    {
        _block = std::max(4, config.localStepping.blockSize);
        _nbx = (state.width + _block - 1) / _block;
        _nby = (state.height + _block - 1) / _block;
        const std::size_t nb = static_cast<std::size_t>(_nbx) * static_cast<std::size_t>(_nby);
        _level.assign(nb, 0);
        _wave.assign(nb, 0.0);
        _blockDt.assign(nb, config.flow.maxTimeStepSeconds);
        _lastDelta = config.flow.maxTimeStepSeconds;
        for (Grid2D<double>* g : {&_rwL, &_rwR, &_rwT, &_rwB, &_rsL, &_rsR, &_rsT, &_rsB, &_pwL, &_pwR, &_pwT, &_pwB,
                                  &_psL, &_psR, &_psT, &_psB, &_sedConc})
            g->resize(state.width, state.height, 0.0);
        _finer.assign(4 * nb, 0);
        _coarser.assign(4 * nb, 0);
    }

    void LocalTimeStepper::assignLevels(double delta, int levelCap)
    {
        const int nb = _nbx * _nby;
        for (int b = 0; b < nb; ++b)
        {
            const double ratio = std::max(_blockDt[static_cast<std::size_t>(b)] / delta, 1.0);
            const int lv = static_cast<int>(std::floor(std::log2(ratio)));
            _level[static_cast<std::size_t>(b)] = std::max(0, std::min(lv, levelCap));
        }
        // Izravnavanje 2:1: susjedni blokovi (i dijagonalni) se razlikuju najviše za jedan nivo. Nivo samo pada,
        // pa petlja staje.
        bool changed = true;
        for (int pass = 0; changed && pass < 4 * kHardMaxLevel; ++pass)
        {
            changed = false;
            for (int by = 0; by < _nby; ++by)
                for (int bx = 0; bx < _nbx; ++bx)
                {
                    int& a = _level[static_cast<std::size_t>(by) * static_cast<std::size_t>(_nbx) + static_cast<std::size_t>(bx)];
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx)
                        {
                            const int xx = bx + dx, yy = by + dy;
                            if (xx < 0 || yy < 0 || xx >= _nbx || yy >= _nby)
                                continue;
                            const int nbLevel = _level[static_cast<std::size_t>(yy) * static_cast<std::size_t>(_nbx) + static_cast<std::size_t>(xx)];
                            if (a > nbLevel + 1)
                            {
                                a = nbLevel + 1;
                                changed = true;
                            }
                        }
                }
        }
    }

    LocalStepResult LocalTimeStepper::superstep(double time, double remaining)
    {
        SimulationState& s = _s;
        const WaterFlowParameters& fp = _cfg.flow;
        const ErosionParameters& ep = _cfg.erosion;
        const int W = s.width;
        const int H = s.height;
        const int B = _block;
        const int nb = _nbx * _nby;
        const double l = s.cellSize;
        const double area = s.cellArea();
        const double g = fp.gravity;
        const double c = fp.courantNumber;
        const double maxDt = fp.maxTimeStepSeconds;
        const double minDt = fp.minTimeStepSeconds;
        const bool open = fp.boundary == BoundaryCondition::Open;
        const bool erosionOn = ep.enabled;
        const bool parallel = s.cellCount() >= kMinCelijaZaParalelizaciju;

        LocalStepResult R;

        // ---- 1. najmanji korak δ i nivoi blokova iz zadnjeg mjerenja brzine talasa
        double delta = maxDt;
        for (int b = 0; b < nb; ++b)
        {
            const double wv = _wave[static_cast<std::size_t>(b)];
            const double dtb = (wv > 0.0) ? std::min(maxDt, c * l / wv) : maxDt;
            _blockDt[static_cast<std::size_t>(b)] = dtb;
            delta = std::min(delta, dtb);
        }
        delta = std::min(delta, _lastDelta * kMaxTimeStepGrowth);
        if (delta < minDt && remaining > minDt)
        {
            R.aborted = true;
            return R;
        }
        _lastDelta = delta;

        int levelCap = 0;
        if (delta < remaining * (1.0 - 1e-12))
        {
            levelCap = static_cast<int>(std::floor(std::log2(std::min(maxDt, remaining) / delta)));
            levelCap = std::max(0, std::min({levelCap, _cfg.localStepping.maxLevel, kHardMaxLevel}));
            assignLevels(delta, levelCap);
        }
        else
        {
            std::fill(_level.begin(), _level.end(), 0);
            delta = remaining; // posljednji korak faze pogađa kraj
        }
        int K = 0;
        for (int lv : _level)
            K = std::max(K, lv);
        double duration = delta * static_cast<double>(1 << K);
        if (duration >= remaining * (1.0 - 1e-12))
        {
            delta = remaining / static_cast<double>(1 << K);
            duration = remaining;
        }
        R.duration = duration;
        R.finestStep = delta;
        R.levels = K;
        R.subSteps = 1 << K;

        // ---- flagovi granica: sa koje strane bloka je susjedni blok finiji / grublji
        for (int by = 0; by < _nby; ++by)
            for (int bx = 0; bx < _nbx; ++bx)
            {
                const int b = by * _nbx + bx;
                const int lv = _level[static_cast<std::size_t>(b)];
                const int ox[4] = {-1, 1, 0, 0};
                const int oy[4] = {0, 0, -1, 1};
                for (int dir = 0; dir < 4; ++dir)
                {
                    const int xx = bx + ox[dir], yy = by + oy[dir];
                    unsigned char fin = 0, coa = 0;
                    if (xx >= 0 && yy >= 0 && xx < _nbx && yy < _nby)
                    {
                        const int nl = _level[static_cast<std::size_t>(yy) * static_cast<std::size_t>(_nbx) + static_cast<std::size_t>(xx)];
                        fin = nl < lv ? 1 : 0;
                        coa = nl > lv ? 1 : 0;
                    }
                    _finer[static_cast<std::size_t>(4 * b + dir)] = fin;
                    _coarser[static_cast<std::size_t>(4 * b + dir)] = coa;
                }
            }

        // ---- polja
        double* terrain = s.terrain.data();
        double* bNext = s.terrainNext.data();
        const double* bedrock = s.bedrock.data();
        double* d = s.water.data();
        double* d1 = s.waterBeforeFlow.data();
        double* sed = s.sediment.data();
        double* fL = s.fluxLeft.data();
        double* fR = s.fluxRight.data();
        double* fT = s.fluxTop.data();
        double* fB = s.fluxBottom.data();
        double* u = s.velocityX.data();
        double* v = s.velocityY.data();
        double* dMax = s.maxWaterDepth.data();
        double* rwL = _rwL.data();
        double* rwR = _rwR.data();
        double* rwT = _rwT.data();
        double* rwB = _rwB.data();
        double* rsL = _rsL.data();
        double* rsR = _rsR.data();
        double* rsT = _rsT.data();
        double* rsB = _rsB.data();
        double* pwL = _pwL.data();
        double* pwR = _pwR.data();
        double* pwT = _pwT.data();
        double* pwB = _pwB.data();
        double* psL = _psL.data();
        double* psR = _psR.data();
        double* psT = _psT.data();
        double* psB = _psB.data();
        double* sedConc = _sedConc.data();
        const std::size_t Wz = static_cast<std::size_t>(W);

        const double infRate = fp.infiltrationMillimetersPerHour * 1.0e-3 / 3600.0;
        const double evapRate = fp.evaporationMillimetersPerHour * 1.0e-3 / 3600.0;
        const double lossRate = infRate + evapRate;

        double rainVolume = 0.0, boundaryWater = 0.0, negWater = 0.0, boundarySed = 0.0, negSed = 0.0;
        double eroded = 0.0, deposited = 0.0, infiltrated = 0.0, evaporated = 0.0;
        double maxDepth = 0.0, maxSpeed2 = 0.0, maxRemain = 0.0;
        std::int64_t cellUpdates = 0;
        int violations = 0;

        std::vector<int> active(static_cast<std::size_t>(nb));

        const auto blockBounds = [&](int b, int& x0, int& x1, int& y0, int& y1) {
            const int bx = b % _nbx;
            const int by = b / _nbx;
            x0 = bx * B;
            x1 = std::min(x0 + B, W);
            y0 = by * B;
            y1 = std::min(y0 + B, H);
        };
        const auto idx = [&](int x, int y) { return static_cast<std::size_t>(y) * Wz + static_cast<std::size_t>(x); };

        for (int n = 0; n < R.subSteps; ++n)
        {
            int nActive = 0;
            for (int b = 0; b < nb; ++b)
            {
                const int lv = _level[static_cast<std::size_t>(b)];
                if ((n & ((1 << lv) - 1)) == 0)
                    active[static_cast<std::size_t>(nActive++)] = b;
            }
            const double tn = time + static_cast<double>(n) * delta;
            const auto stepOf = [&](int b) { return delta * static_cast<double>(1 << _level[static_cast<std::size_t>(b)]); };

            // ====== faza 1a: korekcija prema finijim susjedima (registar − predviđanje), kiša
#pragma omp parallel for schedule(dynamic, 1) if (parallel) reduction(+ : rainVolume, cellUpdates, negWater, negSed)
            for (int a = 0; a < nActive; ++a)
            {
                const int b = active[static_cast<std::size_t>(a)];
                int x0, x1, y0, y1;
                blockBounds(b, x0, x1, y0, y1);
                const double dtb = stepOf(b);

                // Korekcija: ono što su finiji susjedi stvarno poslali minus ono što je ova ćelija unaprijed dodala.
                const auto correct = [&](std::size_t i, double regW, double predW, double regS, double predS) {
                    double dn = d[i] + (regW - predW) / area;
                    if (dn < 0.0)
                    {
                        negWater += -dn * area;
                        dn = 0.0;
                    }
                    d[i] = dn;
                    double sn = sed[i] + (regS - predS);
                    if (sn < 0.0)
                    {
                        negSed += -sn * area;
                        sn = 0.0;
                    }
                    sed[i] = sn;
                };
                if (_finer[static_cast<std::size_t>(4 * b + 0)])
                    for (int y = y0; y < y1; ++y)
                    {
                        const std::size_t i = idx(x0, y);
                        correct(i, rwR[i - 1], pwL[i], rsR[i - 1], psL[i]);
                        rwR[i - 1] = 0.0; pwL[i] = 0.0; rsR[i - 1] = 0.0; psL[i] = 0.0;
                    }
                if (_finer[static_cast<std::size_t>(4 * b + 1)])
                    for (int y = y0; y < y1; ++y)
                    {
                        const std::size_t i = idx(x1 - 1, y);
                        correct(i, rwL[i + 1], pwR[i], rsL[i + 1], psR[i]);
                        rwL[i + 1] = 0.0; pwR[i] = 0.0; rsL[i + 1] = 0.0; psR[i] = 0.0;
                    }
                if (_finer[static_cast<std::size_t>(4 * b + 2)])
                    for (int x = x0; x < x1; ++x)
                    {
                        const std::size_t i = idx(x, y0);
                        correct(i, rwB[i - Wz], pwT[i], rsB[i - Wz], psT[i]);
                        rwB[i - Wz] = 0.0; pwT[i] = 0.0; rsB[i - Wz] = 0.0; psT[i] = 0.0;
                    }
                if (_finer[static_cast<std::size_t>(4 * b + 3)])
                    for (int x = x0; x < x1; ++x)
                    {
                        const std::size_t i = idx(x, y1 - 1);
                        correct(i, rwT[i + Wz], pwB[i], rsT[i + Wz], psB[i]);
                        rwT[i + Wz] = 0.0; pwB[i] = 0.0; rsT[i + Wz] = 0.0; psB[i] = 0.0;
                    }

                const double rd = _cfg.rainfall.depthAddedBetween(tn, tn + dtb);
                if (rd > 0.0 && s.rainMask.empty())
                {
                    for (int y = y0; y < y1; ++y)
                        for (int x = x0; x < x1; ++x)
                            d[idx(x, y)] += rd;
                    rainVolume += rd * area * static_cast<double>((x1 - x0) * (y1 - y0));
                }
                else if (rd > 0.0)
                {
                    // Oblak: kiša samo na ćelije pod maskom.
                    std::size_t wet = 0;
                    for (int y = y0; y < y1; ++y)
                        for (int x = x0; x < x1; ++x)
                            if (s.rainMask[idx(x, y)])
                            {
                                d[idx(x, y)] += rd;
                                ++wet;
                            }
                    rainVolume += rd * area * static_cast<double>(wet);
                }
                cellUpdates += static_cast<std::int64_t>((x1 - x0) * (y1 - y0));
            }

            // ====== faza 1b: protoci kroz cijevi; paketi u registar samo prema grubljem susjednom bloku
#pragma omp parallel for schedule(dynamic, 1) if (parallel) reduction(+ : boundaryWater)
            for (int a = 0; a < nActive; ++a)
            {
                const int b = active[static_cast<std::size_t>(a)];
                int x0, x1, y0, y1;
                blockBounds(b, x0, x1, y0, y1);
                const double dtb = stepOf(b);
                const double gravityDt = g * dtb;
                const double friction = gravityDt * fp.manningN * fp.manningN / l;
                const double minDepth = fp.pipeMinDepth;
                const double depthCap = (fp.waveDepthCapMeters > 0.0) ? fp.waveDepthCapMeters : std::numeric_limits<double>::infinity();
                const bool cL = _coarser[static_cast<std::size_t>(4 * b + 0)] != 0;
                const bool cR = _coarser[static_cast<std::size_t>(4 * b + 1)] != 0;
                const bool cT = _coarser[static_cast<std::size_t>(4 * b + 2)] != 0;
                const bool cB = _coarser[static_cast<std::size_t>(4 * b + 3)] != 0;
                for (int y = y0; y < y1; ++y)
                    for (int x = x0; x < x1; ++x)
                    {
                        const std::size_t i = idx(x, y);
                        const double di = d[i];
                        d1[i] = di;
                        if (di <= 0.0)
                        {
                            fL[i] = fR[i] = fT[i] = fB[i] = 0.0;
                            continue;
                        }
                        const double bi = terrain[i];
                        const double etai = bi + di;
                        const auto nbPipe = [&](double fOld, bool inside, std::size_t j) {
                            return inside ? pipe(fOld, bi, etai, terrain[j], terrain[j] + d[j], gravityDt, friction, minDepth, depthCap)
                                          : (open ? pipe(fOld, bi, etai, bi, bi, gravityDt, friction, minDepth, depthCap) : 0.0);
                        };
                        const double left = nbPipe(fL[i], x > 0, i - 1);
                        const double right = nbPipe(fR[i], x < W - 1, i + 1);
                        const double top = nbPipe(fT[i], y > 0, i - Wz);
                        const double bottom = nbPipe(fB[i], y < H - 1, i + Wz);

                        const double outVolume = (left + right + top + bottom) * dtb;
                        const double waterVolume = di * area;
                        const double k = (outVolume > waterVolume) ? waterVolume / outVolume : 1.0;
                        fL[i] = left * k;
                        fR[i] = right * k;
                        fT[i] = top * k;
                        fB[i] = bottom * k;

                        if (x == 0) boundaryWater += fL[i] * dtb; else if (cL && x == x0) rwL[i] += fL[i] * dtb;
                        if (x == W - 1) boundaryWater += fR[i] * dtb; else if (cR && x == x1 - 1) rwR[i] += fR[i] * dtb;
                        if (y == 0) boundaryWater += fT[i] * dtb; else if (cT && y == y0) rwT[i] += fT[i] * dtb;
                        if (y == H - 1) boundaryWater += fB[i] * dtb; else if (cB && y == y1 - 1) rwB[i] += fB[i] * dtb;
                    }
            }

            // ====== faza 2: nova dubina (izlaz odmah; ulaz = tok susjeda × vlastiti korak), brzina, brzina talasa
#pragma omp parallel for schedule(dynamic, 1) if (parallel) \
    reduction(+ : negWater, violations) reduction(max : maxDepth, maxSpeed2)
            for (int a = 0; a < nActive; ++a)
            {
                const int b = active[static_cast<std::size_t>(a)];
                int x0, x1, y0, y1;
                blockBounds(b, x0, x1, y0, y1);
                const double dtb = stepOf(b);
                const double minDepthV = fp.velocityMinDepth;
                const double froudeLimit2 = fp.maxFroudeNumber * fp.maxFroudeNumber * g;
                const double waveCap = (fp.waveDepthCapMeters > 0.0) ? fp.waveDepthCapMeters : std::numeric_limits<double>::infinity();
                const bool fnL = _finer[static_cast<std::size_t>(4 * b + 0)] != 0;
                const bool fnR = _finer[static_cast<std::size_t>(4 * b + 1)] != 0;
                const bool fnT = _finer[static_cast<std::size_t>(4 * b + 2)] != 0;
                const bool fnB = _finer[static_cast<std::size_t>(4 * b + 3)] != 0;
                double blockWave = 0.0;
                for (int y = y0; y < y1; ++y)
                    for (int x = x0; x < x1; ++x)
                    {
                        const std::size_t i = idx(x, y);
                        const double outL = fL[i], outR = fR[i], outT = fT[i], outB = fB[i];
                        const double inL = (x > 0) ? fR[i - 1] : 0.0;
                        const double inR = (x < W - 1) ? fL[i + 1] : 0.0;
                        const double inT = (y > 0) ? fB[i - Wz] : 0.0;
                        const double inB = (y < H - 1) ? fT[i + Wz] : 0.0;
                        const double inVol = (inL + inR + inT + inB) * dtb;
                        if (fnL && x == x0 && x > 0) pwL[i] = inL * dtb;
                        if (fnR && x == x1 - 1 && x < W - 1) pwR[i] = inR * dtb;
                        if (fnT && y == y0 && y > 0) pwT[i] = inT * dtb;
                        if (fnB && y == y1 - 1 && y < H - 1) pwB[i] = inB * dtb;
                        const double outVol = (outL + outR + outT + outB) * dtb;

                        const double before = d1[i];
                        double after = before + (inVol - outVol) / area;
                        if (after < 0.0)
                        {
                            negWater += -after * area;
                            after = 0.0;
                        }
                        d[i] = after;
                        if (after > dMax[i])
                            dMax[i] = after;

                        const double meanDepth = 0.5 * (before + after);
                        double ui = 0.0, vi = 0.0;
                        if (meanDepth > minDepthV)
                        {
                            const double inv = 1.0 / (l * meanDepth);
                            ui = 0.5 * ((inL - outL) + (outR - inR)) * inv;
                            vi = 0.5 * ((inT - outT) + (outB - inB)) * inv;
                        }
                        if (froudeLimit2 > 0.0)
                        {
                            const double sp2 = ui * ui + vi * vi;
                            const double lim2 = froudeLimit2 * std::max(before, after);
                            if (sp2 > lim2)
                            {
                                const double k = std::sqrt(lim2 / sp2);
                                ui *= k;
                                vi *= k;
                            }
                        }
                        u[i] = ui;
                        v[i] = vi;
                        const double wave = 2.0 * std::sqrt(g * std::min(after, waveCap)) + std::max(std::abs(ui), std::abs(vi));
                        blockWave = std::max(blockWave, wave);
                        maxSpeed2 = std::max(maxSpeed2, ui * ui + vi * vi);
                        maxDepth = std::max(maxDepth, after);
                    }
                _wave[static_cast<std::size_t>(b)] = blockWave;
                if (blockWave > 0.0 && c * l / blockWave < 0.5 * dtb)
                    ++violations;
            }

            if (erosionOn)
            {
                const double inv2l = 1.0 / (2.0 * l);
                const double invl = 1.0 / l;
                // ====== faza 3: kapacitet, erozija i depozicija (novi teren u bNext)
#pragma omp parallel for schedule(dynamic, 1) if (parallel) reduction(+ : eroded, deposited)
                for (int a = 0; a < nActive; ++a)
                {
                    const int b = active[static_cast<std::size_t>(a)];
                    int x0, x1, y0, y1;
                    blockBounds(b, x0, x1, y0, y1);
                    const double dtb = stepOf(b);
                    const double erodeFraction = 1.0 - std::exp(-ep.dissolvingRate * dtb);
                    const double depositFraction = 1.0 - std::exp(-ep.depositionRate * dtb);
                    for (int y = y0; y < y1; ++y)
                        for (int x = x0; x < x1; ++x)
                        {
                            const std::size_t i = idx(x, y);
                            const auto eta = [&](std::size_t k) { return terrain[k] + d[k]; };
                            double gx = 0.0, gy = 0.0;
                            if (W > 1)
                            {
                                if (x == 0) gx = (eta(i + 1) - eta(i)) * invl;
                                else if (x == W - 1) gx = (eta(i) - eta(i - 1)) * invl;
                                else gx = (eta(i + 1) - eta(i - 1)) * inv2l;
                            }
                            if (H > 1)
                            {
                                if (y == 0) gy = (eta(i + Wz) - eta(i)) * invl;
                                else if (y == H - 1) gy = (eta(i) - eta(i - Wz)) * invl;
                                else gy = (eta(i + Wz) - eta(i - Wz)) * inv2l;
                            }
                            const double speed = std::sqrt(u[i] * u[i] + v[i] * v[i]);
                            const double capacity =
                                HydraulicErosion::transportCapacity(ep, HydraulicErosion::sinSlope(gx, gy), speed, d[i]);
                            const double bi = terrain[i];
                            double si = sed[i];
                            double bn = bi;
                            if (capacity > si)
                            {
                                double amount = erodeFraction * (capacity - si);
                                const double available = bi - bedrock[i];
                                if (amount > available)
                                    amount = available > 0.0 ? available : 0.0;
                                bn = bi - amount;
                                si += amount;
                                eroded += amount;
                            }
                            else if (si > capacity)
                            {
                                const double amount = depositFraction * (si - capacity);
                                bn = bi + amount;
                                si -= amount;
                                deposited += amount;
                            }
                            bNext[i] = bn;
                            sed[i] = si;
                        }
                }

                // ====== faza 4a: upis novog terena; sediment napušta ćeliju s vodom (koncentracija × protok)
#pragma omp parallel for schedule(dynamic, 1) if (parallel) reduction(+ : boundarySed)
                for (int a = 0; a < nActive; ++a)
                {
                    const int b = active[static_cast<std::size_t>(a)];
                    int x0, x1, y0, y1;
                    blockBounds(b, x0, x1, y0, y1);
                    const double dtb = stepOf(b);
                    const bool cL = _coarser[static_cast<std::size_t>(4 * b + 0)] != 0;
                    const bool cR = _coarser[static_cast<std::size_t>(4 * b + 1)] != 0;
                    const bool cT = _coarser[static_cast<std::size_t>(4 * b + 2)] != 0;
                    const bool cB = _coarser[static_cast<std::size_t>(4 * b + 3)] != 0;
                    for (int y = y0; y < y1; ++y)
                        for (int x = x0; x < x1; ++x)
                        {
                            const std::size_t i = idx(x, y);
                            terrain[i] = bNext[i];
                            const double conc = (d1[i] > 0.0) ? sed[i] / (area * d1[i]) : 0.0;
                            sedConc[i] = conc;
                            if (conc <= 0.0)
                                continue;
                            const double pL = conc * fL[i] * dtb, pR = conc * fR[i] * dtb;
                            const double pT = conc * fT[i] * dtb, pB = conc * fB[i] * dtb;
                            if (x == 0) boundarySed += pL; else if (cL && x == x0) rsL[i] += pL;
                            if (x == W - 1) boundarySed += pR; else if (cR && x == x1 - 1) rsR[i] += pR;
                            if (y == 0) boundarySed += pT; else if (cT && y == y0) rsT[i] += pT;
                            if (y == H - 1) boundarySed += pB; else if (cB && y == y1 - 1) rsB[i] += pB;
                            sed[i] -= pL + pR + pT + pB;
                        }
                }

                // ====== faza 4b: prijem sedimenta (koncentracija susjeda × njegov protok × vlastiti korak)
#pragma omp parallel for schedule(dynamic, 1) if (parallel) reduction(+ : negSed)
                for (int a = 0; a < nActive; ++a)
                {
                    const int b = active[static_cast<std::size_t>(a)];
                    int x0, x1, y0, y1;
                    blockBounds(b, x0, x1, y0, y1);
                    const double dtb = stepOf(b);
                    const bool fnL = _finer[static_cast<std::size_t>(4 * b + 0)] != 0;
                    const bool fnR = _finer[static_cast<std::size_t>(4 * b + 1)] != 0;
                    const bool fnT = _finer[static_cast<std::size_t>(4 * b + 2)] != 0;
                    const bool fnB = _finer[static_cast<std::size_t>(4 * b + 3)] != 0;
                    for (int y = y0; y < y1; ++y)
                        for (int x = x0; x < x1; ++x)
                        {
                            const std::size_t i = idx(x, y);
                            double in = 0.0;
                            if (x > 0)
                            {
                                const double add = sedConc[i - 1] * fR[i - 1] * dtb;
                                in += add;
                                if (fnL && x == x0) psL[i] = add;
                            }
                            if (x < W - 1)
                            {
                                const double add = sedConc[i + 1] * fL[i + 1] * dtb;
                                in += add;
                                if (fnR && x == x1 - 1) psR[i] = add;
                            }
                            if (y > 0)
                            {
                                const double add = sedConc[i - Wz] * fB[i - Wz] * dtb;
                                in += add;
                                if (fnT && y == y0) psT[i] = add;
                            }
                            if (y < H - 1)
                            {
                                const double add = sedConc[i + Wz] * fT[i + Wz] * dtb;
                                in += add;
                                if (fnB && y == y1 - 1) psB[i] = add;
                            }
                            double sn = sed[i] + in;
                            if (sn < 0.0)
                            {
                                negSed += -sn * area;
                                sn = 0.0;
                            }
                            sed[i] = sn;
                        }
                }
            }

            // ====== faza 5: gubici vode (infiltracija / isparavanje)
            if (lossRate > 0.0)
            {
                const double infShare = infRate / lossRate;
#pragma omp parallel for schedule(dynamic, 1) if (parallel) reduction(+ : infiltrated, evaporated) reduction(max : maxRemain)
                for (int a = 0; a < nActive; ++a)
                {
                    const int b = active[static_cast<std::size_t>(a)];
                    int x0, x1, y0, y1;
                    blockBounds(b, x0, x1, y0, y1);
                    const double potential = lossRate * stepOf(b);
                    for (int y = y0; y < y1; ++y)
                        for (int x = x0; x < x1; ++x)
                        {
                            const std::size_t i = idx(x, y);
                            const double loss = std::min(d[i], potential);
                            d[i] -= loss;
                            infiltrated += loss * area * infShare;
                            evaporated += loss * area * (1.0 - infShare);
                            maxRemain = std::max(maxRemain, d[i]);
                        }
                }
            }
        }

        // ====== kraj superkoraka: korekcija (registar − predviđanje) za sve grublje primaoce
#pragma omp parallel for schedule(static) if (parallel) reduction(+ : negWater, negSed)
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x)
            {
                const std::size_t i = idx(x, y);
                double inW = 0.0, inS = 0.0;
                if (x > 0) { inW += rwR[i - 1] - pwL[i]; inS += rsR[i - 1] - psL[i]; rwR[i - 1] = 0.0; rsR[i - 1] = 0.0; pwL[i] = 0.0; psL[i] = 0.0; }
                if (x < W - 1) { inW += rwL[i + 1] - pwR[i]; inS += rsL[i + 1] - psR[i]; rwL[i + 1] = 0.0; rsL[i + 1] = 0.0; pwR[i] = 0.0; psR[i] = 0.0; }
                if (y > 0) { inW += rwB[i - Wz] - pwT[i]; inS += rsB[i - Wz] - psT[i]; rwB[i - Wz] = 0.0; rsB[i - Wz] = 0.0; pwT[i] = 0.0; psT[i] = 0.0; }
                if (y < H - 1) { inW += rwT[i + Wz] - pwB[i]; inS += rsT[i + Wz] - psB[i]; rwT[i + Wz] = 0.0; rsT[i + Wz] = 0.0; pwB[i] = 0.0; psB[i] = 0.0; }
                if (inW != 0.0)
                {
                    double dn = d[i] + inW / area;
                    if (dn < 0.0)
                    {
                        negWater += -dn * area;
                        dn = 0.0;
                    }
                    d[i] = dn;
                }
                if (inS != 0.0)
                {
                    double sn = sed[i] + inS;
                    if (sn < 0.0)
                    {
                        negSed += -sn * area;
                        sn = 0.0;
                    }
                    sed[i] = sn;
                }
            }

        R.rainVolume = rainVolume;
        R.boundaryWaterOutflow = boundaryWater;
        R.negativeDepthCorrection = negWater;
        R.sedimentBoundaryOutflow = boundarySed * area;
        R.sedimentNegativeCorrection = negSed;
        R.erodedVolume = eroded * area;
        R.depositedVolume = deposited * area;
        R.infiltratedVolume = infiltrated;
        R.evaporatedVolume = evaporated;
        R.maxDepth = maxDepth;
        R.maxSpeed = std::sqrt(maxSpeed2);
        R.waterRemains = (lossRate <= 0.0) ? true : (maxRemain > 0.0);
        R.cellUpdates = cellUpdates;
        R.levelViolations = violations;
        _cellUpdates += cellUpdates;
        return R;
    }
}
