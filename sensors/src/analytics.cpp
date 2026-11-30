// ============================================================================
//  analytics.cpp — generiske, game-agnostiske afledte mål fra rå prøver:
//  tyngdekraft/ hældning (EMA), lineær bevægelse, ryk (shake), puls (bpm via
//  autokorrelation) og rolighed (calm). Spillene bestemmer selv betydningen.
// ============================================================================
#include "../include/sensors/sensors.hpp"

#include <algorithm>
#include <cmath>

namespace skyggelund::sensors {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kRad2Deg = 180.0 / kPi;

// Fælles puls-estimat (autokorrelation pr. akse på uniformt gitter) — bruges af
// både AccelAnalytics (lineær bevægelse) og MagAnalytics (magnetfelt).
// C = vilkårlig container med size()/at(i) (RingBuffer) — læses DIREKTE, så der
// hverken allokeres eller kopieres i puls-beregningen; g = genbrugt gitter-buffer.
template <typename C>
void pulseFromSeries(const C& w, double* g, int n, double hz, double minHz, double maxHz,
                     double minConf, double& bpm, double& conf) {
    if (n < 8 || w.size() < 2) {
        bpm = 0.0;
        conf = 0.0;
        return;
    }
    const double t0 = w.at(0).t;
    // Resample hver akse af den SIGNEDE serie til uniformt gitter (|lin| ville
    // fordoble frekvensen, derfor pr. akse).
    for (size_t i = 0; i + 1 < w.size(); ++i) {
        const double ta = w.at(i).t, tb = w.at(i + 1).t;
        if (tb <= ta) continue;
        int ia = static_cast<int>(std::floor((ta - t0) * hz));
        int ib = static_cast<int>(std::ceil((tb - t0) * hz));
        if (ia < 0) ia = 0;
        if (ib > n - 1) ib = n - 1;
        const double va[3] = {w.at(i).x, w.at(i).y, w.at(i).z};
        const double vb[3] = {w.at(i + 1).x, w.at(i + 1).y, w.at(i + 1).z};
        for (int k = ia; k <= ib; ++k) {
            double wt = (t0 + k / hz - ta) / (tb - ta);
            if (wt < 0.0) wt = 0.0;
            if (wt > 1.0) wt = 1.0;
            for (int axis = 0; axis < 3; ++axis)
                g[static_cast<size_t>(k) * 3 + axis] = va[axis] + wt * (vb[axis] - va[axis]);
        }
    }
    int kMin = static_cast<int>(hz / maxHz);
    int kMax = static_cast<int>(hz / minHz);
    if (kMin < 1) kMin = 1;
    if (kMax > n - 2) kMax = n - 2;
    double best = 0.0;
    int bestK = 0;
    for (int axis = 0; axis < 3; ++axis) {
        double mean = 0.0;
        for (int i = 0; i < n; ++i) mean += g[static_cast<size_t>(i) * 3 + axis];
        mean /= n;
        double denom = 0.0;
        for (int i = 0; i < n; ++i) {
            const double d = g[static_cast<size_t>(i) * 3 + axis] - mean;
            denom += d * d;
        }
        if (denom < 1e-9) continue;
        for (int k = kMin; k <= kMax; ++k) {
            double num = 0.0;
            for (int i = k; i < n; ++i)
                num += (g[static_cast<size_t>(i) * 3 + axis] - mean) *
                       (g[static_cast<size_t>(i - k) * 3 + axis] - mean);
            const double c = num / denom;
            if (c > best) {
                best = c;
                bestK = k;
            }
        }
    }
    if (bestK > 0 && best >= minConf) {
        bpm = 60.0 * hz / bestK;
        conf = best;
    } else {
        bpm = 0.0;
        conf = best;
    }
}
}  // namespace

AccelAnalytics::AccelAnalytics(Config cfg) : cfg_(cfg) {}

void AccelAnalytics::reset() {
    init_ = false;
    lastT_ = 0.0;
    gx_ = gy_ = gz_ = 0.0;
    plx_ = ply_ = plz_ = 0.0;
    lastShakeT_ = -1e9;
    shakeWin_.clear();
    shakeTimes_.clear();
    pulseWin_.clear();
    calmWin_.clear();
    lastPulseCalcT_ = -1e9;
    bpm_ = 0.0;
    bpmConf_ = 0.0;
}

void AccelAnalytics::computePulse() {
    // Læser vinduet DIREKTE fra ringbufferen (at(i)) — ingen kopi, ingen allokering;
    // gitter-buffer genbruges (resize reallokerer ikke ved samme størrelse).
    const int n = static_cast<int>(cfg_.pulseWindowSec * cfg_.pulseGridHz);
    if (pulseGrid_.size() < static_cast<size_t>(n) * 3) pulseGrid_.resize(static_cast<size_t>(n) * 3);
    pulseFromSeries(pulseWin_, pulseGrid_.data(), n, static_cast<double>(cfg_.pulseGridHz),
                    cfg_.pulseMinHz, cfg_.pulseMaxHz, cfg_.bpmMinConf, bpm_, bpmConf_);
}

Frame AccelAnalytics::push(const AccelSample& s) {
    Frame f;
    f.t = s.t;
    f.x = s.x;
    f.y = s.y;
    f.z = s.z;
    f.mag = std::sqrt(s.x * s.x + s.y * s.y + s.z * s.z);

    if (!init_) {
        gx_ = s.x;
        gy_ = s.y;
        gz_ = s.z;
        plx_ = ply_ = plz_ = 0.0;
        init_ = true;
        lastT_ = s.t;
    } else {
        double dt = s.t - lastT_;
        if (dt < 1e-4) dt = 1e-4;
        if (dt > 0.5) dt = 0.5;
        const double alpha = 1.0 - std::exp(-dt / cfg_.gravityTauSec);
        gx_ += alpha * (s.x - gx_);
        gy_ += alpha * (s.y - gy_);
        gz_ += alpha * (s.z - gz_);
        const double lx = s.x - gx_, ly = s.y - gy_, lz = s.z - gz_;
        f.lx = lx;
        f.ly = ly;
        f.lz = lz;
        f.lin = std::sqrt(lx * lx + ly * ly + lz * lz);
        const double dl = std::sqrt((lx - plx_) * (lx - plx_) + (ly - ply_) * (ly - ply_) +
                                    (lz - plz_) * (lz - plz_));
        f.jerk = dl / dt;
        plx_ = lx;
        ply_ = ly;
        plz_ = lz;
        lastT_ = s.t;
    }
    f.gx = gx_;
    f.gy = gy_;
    f.gz = gz_;

    f.rollDeg = std::atan2(gy_, gz_) * kRad2Deg;
    f.pitchDeg = std::atan2(-gx_, std::sqrt(gy_ * gy_ + gz_ * gz_)) * kRad2Deg;

    shakeWin_.push({s.t, f.lin});
    while (!shakeWin_.empty() && s.t - shakeWin_.front().t > cfg_.shakeWindowSec) shakeWin_.popFront();
    f.shakePeak = 0.0;
    shakeWin_.forEach([&](const Pt& p) { f.shakePeak = std::max(f.shakePeak, p.v); });
    if (f.lin > cfg_.shakeThresholdG && s.t - lastShakeT_ > cfg_.shakeRefractorySec) {
        shakeTimes_.push(s.t);
        lastShakeT_ = s.t;
    }
    while (!shakeTimes_.empty() && s.t - shakeTimes_.front() > cfg_.shakeWindowSec)
        shakeTimes_.popFront();
    f.shakeCount = static_cast<unsigned>(shakeTimes_.size());

    calmWin_.push({s.t, f.rollDeg, f.pitchDeg});
    while (!calmWin_.empty() && s.t - calmWin_.front().t > cfg_.calmWindowSec) calmWin_.popFront();
    if (calmWin_.size() >= 5) {
        double mr = 0.0, mp = 0.0;
        calmWin_.forEach([&](const TiltPt& p) {
            mr += p.roll;
            mp += p.pitch;
        });
        mr /= static_cast<double>(calmWin_.size());
        mp /= static_cast<double>(calmWin_.size());
        double vr = 0.0, vp = 0.0;
        calmWin_.forEach([&](const TiltPt& p) {
            vr += (p.roll - mr) * (p.roll - mr);
            vp += (p.pitch - mp) * (p.pitch - mp);
        });
        const double sd = std::sqrt((vr + vp) / static_cast<double>(calmWin_.size()));
        f.calm = 1.0 / (1.0 + sd);
    } else {
        f.calm = 1.0;
    }

    pulseWin_.push({s.t, f.lx, f.ly, f.lz});
    while (!pulseWin_.empty() && s.t - pulseWin_.front().t > cfg_.pulseWindowSec) pulseWin_.popFront();
    if (s.t - lastPulseCalcT_ >= 0.25 && !pulseWin_.empty() &&
        s.t - pulseWin_.front().t >= 3.0) {
        lastPulseCalcT_ = s.t;
        computePulse();
    }
    f.bpm = bpm_;
    f.bpmConf = bpmConf_;
    return f;
}

// ---------------------------------------------------------------------------
//  MagAnalytics — generiske afledte mål for rå magnetometer-prøver.
//  Ingen nord-retning fortolkes her; headingDeg er rå atan2(y, x).
// ---------------------------------------------------------------------------
MagAnalytics::MagAnalytics(Config cfg) : cfg_(cfg) {}

void MagAnalytics::reset() {
    init_ = false;
    lastT_ = 0.0;
    smooth_ = 0.0;
    prevMag_ = 0.0;
    lastDistT_ = -1e9;
    distWin_.clear();
    distTimes_.clear();
    pulseWin_.clear();
    calmWin_.clear();
    lastPulseCalcT_ = -1e9;
    bpm_ = 0.0;
    bpmConf_ = 0.0;
}

void MagAnalytics::computePulse() {
    const int n = static_cast<int>(cfg_.pulseWindowSec * cfg_.pulseGridHz);
    if (pulseGrid_.size() < static_cast<size_t>(n) * 3) pulseGrid_.resize(static_cast<size_t>(n) * 3);
    pulseFromSeries(pulseWin_, pulseGrid_.data(), n, static_cast<double>(cfg_.pulseGridHz),
                    cfg_.pulseMinHz, cfg_.pulseMaxHz, cfg_.bpmMinConf, bpm_, bpmConf_);
}

MagFrame MagAnalytics::push(const MagSample& s) {
    return push(s, 0.0, 0.0, 0.0);  // ingen tyngdekraft → flad antagelse
}

MagFrame MagAnalytics::push(const MagSample& s, double gx, double gy, double gz) {
    MagFrame f;
    f.t = s.t;
    f.x = s.x;
    f.y = s.y;
    f.z = s.z;
    f.mag = std::sqrt(s.x * s.x + s.y * s.y + s.z * s.z);
    // Nål-konvention (kompasnål der viser nord på skærmen): skærm-vinkel med uret
    // fra skærm-top = atan2(x, y) for en vektor (x=højre, y=op) i sensor-frame
    // (skærmens højre/ op antages sensor +x/+y). Ved flad telefon peger nålen op
    // når toppen peger mod nord. + konfigurerbar aksekonvention; [0, 360)
    double h = std::atan2(s.x, s.y) * kRad2Deg + cfg_.headingOffsetDeg;
    h = std::fmod(h + 360.0, 360.0);
    f.headingDeg = h;
    // Tilt-kompenseret heading via vektor-projektion (robust ved ALLE vinkler,
    // ingen to-vinkel-gimbal): op = g/|g| (accel måler reaktion = op); magnetisk
    // nord = m projiceret væk fra op; øst = nord × op; skærm-top antages sensor +y
    // (konstant pr. enhed — resten klares af headingOffsetDeg). Nål-vinklen måles
    // på skærmen fra top med uret: atan2(top·øst, top·nord).
    const double gmag = std::sqrt(gx * gx + gy * gy + gz * gz);
    if (gmag > 1e-6) {
        const double ux = gx / gmag, uy = gy / gmag, uz = gz / gmag;
        const double mdotu = s.x * ux + s.y * uy + s.z * uz;
        double nx = s.x - mdotu * ux, ny = s.y - mdotu * uy, nz = s.z - mdotu * uz;
        const double nl = std::sqrt(nx * nx + ny * ny + nz * nz);
        // top (0,1,0) projiceret væk fra op:
        const double tdotu = uy;
        double tx = -tdotu * ux, ty = 1.0 - tdotu * uy, tz = -tdotu * uz;
        const double tl = std::sqrt(tx * tx + ty * ty + tz * tz);
        f.tiltDegenerate = !(nl > 1e-9 && tl > 1e-9);
        if (!f.tiltDegenerate) {
            nx /= nl; ny /= nl; nz /= nl;
            // skærm-højre (vandret) = top0 × op; nål-vinkel = atan2(nord·højre, nord·top)
            const double rx = ty * uz - tz * uy, ry = tz * ux - tx * uz, rz = tx * uy - ty * ux;
            tx /= tl; ty /= tl; tz /= tl;
            double ht = std::atan2(nx * rx + ny * ry + nz * rz, tx * nx + ty * ny + tz * nz) *
                            kRad2Deg +
                        cfg_.headingOffsetDeg;
            f.headingTiltDeg = std::fmod(ht + 360.0, 360.0);
        } else {
            f.headingTiltDeg = f.headingDeg;  // degenereret (felt lodret / top langs op)
        }
    } else {
        f.headingTiltDeg = f.headingDeg;
    }

    if (!init_) {
        smooth_ = f.mag;
        prevMag_ = f.mag;
        init_ = true;
        lastT_ = s.t;
    } else {
        double dt = s.t - lastT_;
        if (dt < 1e-4) dt = 1e-4;
        if (dt > 0.5) dt = 0.5;
        const double alpha = 1.0 - std::exp(-dt / cfg_.smoothTauSec);
        smooth_ += alpha * (f.mag - smooth_);
        f.jerk = std::fabs(f.mag - prevMag_) / dt;
        prevMag_ = f.mag;
        lastT_ = s.t;
    }
    f.smooth = smooth_;

    const double dev = std::fabs(f.mag - smooth_);
    distWin_.push({s.t, dev});
    while (!distWin_.empty() && s.t - distWin_.front().t > cfg_.distWindowSec) distWin_.popFront();
    f.distPeak = 0.0;
    distWin_.forEach([&](const Pt& p) { f.distPeak = std::max(f.distPeak, p.v); });
    if (dev > cfg_.distThreshold && s.t - lastDistT_ > cfg_.distRefractorySec) {
        distTimes_.push(s.t);
        lastDistT_ = s.t;
    }
    while (!distTimes_.empty() && s.t - distTimes_.front() > cfg_.distWindowSec)
        distTimes_.popFront();
    f.distCount = static_cast<unsigned>(distTimes_.size());

    calmWin_.push({s.t, f.mag});
    while (!calmWin_.empty() && s.t - calmWin_.front().t > cfg_.calmWindowSec) calmWin_.popFront();
    if (calmWin_.size() >= 5) {
        double mean = 0.0;
        calmWin_.forEach([&](const Pt& p) { mean += p.v; });
        mean /= static_cast<double>(calmWin_.size());
        double var = 0.0;
        calmWin_.forEach([&](const Pt& p) { var += (p.v - mean) * (p.v - mean); });
        const double sd = std::sqrt(var / static_cast<double>(calmWin_.size()));
        const double cv = mean > 1e-9 ? sd / mean : 0.0;
        f.calm = 1.0 / (1.0 + 10.0 * cv);
    } else {
        f.calm = 1.0;
    }

    pulseWin_.push({s.t, s.x, s.y, s.z});
    while (!pulseWin_.empty() && s.t - pulseWin_.front().t > cfg_.pulseWindowSec) pulseWin_.popFront();
    if (s.t - lastPulseCalcT_ >= 0.25 && !pulseWin_.empty() &&
        s.t - pulseWin_.front().t >= 3.0) {
        lastPulseCalcT_ = s.t;
        computePulse();
    }
    f.bpm = bpm_;
    f.bpmConf = bpmConf_;
    return f;
}

// ---------------------------------------------------------------------------
//  SensorFusion — accel + mag: rå målinger bevares, heading stabiliseres via
//  tyngdekraft (tilt-kompensation) + cirkulær udjævning (sin/cos, wrap-sikker).
// ---------------------------------------------------------------------------
SensorFusion::SensorFusion(Config cfg) : cfg_(cfg) {
    MagAnalytics::Config mc;
    mc.headingOffsetDeg = cfg.headingOffsetDeg;
    magAn_ = MagAnalytics(mc);
}

void SensorFusion::reset() {
    accelAn_.reset();
    magAn_.reset();
    f_ = Fused{};
    hSin_ = 0.0;
    hCos_ = 1.0;
    lastMagT_ = 0.0;
    haveAccel_ = false;
    haveMag_ = false;
}

void SensorFusion::pushAccel(const AccelSample& s) {
    f_.accelRaw = s;
    f_.accel = accelAn_.push(s);
    f_.rollDeg = f_.accel.rollDeg;
    f_.pitchDeg = f_.accel.pitchDeg;
    haveAccel_ = true;
}

void SensorFusion::pushMag(const MagSample& s) {
    f_.magRaw = s;
    // Tilt-kompensation med aktuel tyngdekrafts-EMA fra accel-analytikken.
    f_.mag = magAn_.push(s, f_.accel.gx, f_.accel.gy, f_.accel.gz);
    haveMag_ = true;
    // Nål vises så snart mag flyder (headingValid = haveMag_). Tilt-kompensation
    // bruges når accel giver en gyldig tyngdekraft — ellers rå heading; skiftet er
    // glat. Heading opdateres ved ALLE orienteringer og fryses aldrig.
    const double gmag = std::sqrt(f_.accel.gx * f_.accel.gx + f_.accel.gy * f_.accel.gy +
                                 f_.accel.gz * f_.accel.gz);
    f_.headingTiltValid = haveAccel_ && gmag > 1e-6;
    f_.headingValid = true;
    // Ved degenereret projektion (>90° vip, skærm mod horisonten) beholdes sidste
    // gode heading — nålen er så korrekt igen med det samme ved tilbagevenden.
    if (!f_.mag.tiltDegenerate) {
        const double raw = f_.headingTiltValid ? f_.mag.headingTiltDeg : f_.mag.headingDeg;
        double dt = s.t - lastMagT_;
        if (dt < 1e-4) dt = 1e-4;
        if (dt > 0.5) dt = 0.5;
        lastMagT_ = s.t;
        const double rad = raw * kPi / 180.0;
        if (cfg_.headingTauSec > 0.0) {
            const double alpha = 1.0 - std::exp(-dt / cfg_.headingTauSec);
            hSin_ += alpha * (std::sin(rad) - hSin_);
            hCos_ += alpha * (std::cos(rad) - hCos_);
        } else {
            hSin_ = std::sin(rad);
            hCos_ = std::cos(rad);
        }
        f_.headingDeg = std::fmod(std::atan2(hSin_, hCos_) * kRad2Deg + 360.0, 360.0);
    }
}

}  // namespace skyggelund::sensors
