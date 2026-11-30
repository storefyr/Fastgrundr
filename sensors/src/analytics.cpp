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
    const int n = static_cast<int>(cfg_.pulseWindowSec * cfg_.pulseGridHz);
    if (n < 8 || pulseWin_.size() < 2) {
        bpm_ = 0.0;
        bpmConf_ = 0.0;
        return;
    }
    const double hz = static_cast<double>(cfg_.pulseGridHz);
    const double t0 = pulseWin_.front().t;
    // Resample hver akse af den SIGNEDE lineære acceleration til uniformt gitter
    // (størrelsen |lin| ville fordoble frekvensen, derfor pr. akse).
    std::vector<double> g(static_cast<size_t>(n) * 3, 0.0);
    for (size_t i = 0; i + 1 < pulseWin_.size(); ++i) {
        const double ta = pulseWin_[i].t, tb = pulseWin_[i + 1].t;
        if (tb <= ta) continue;
        int ia = static_cast<int>(std::floor((ta - t0) * hz));
        int ib = static_cast<int>(std::ceil((tb - t0) * hz));
        if (ia < 0) ia = 0;
        if (ib > n - 1) ib = n - 1;
        const double va[3] = {pulseWin_[i].x, pulseWin_[i].y, pulseWin_[i].z};
        const double vb[3] = {pulseWin_[i + 1].x, pulseWin_[i + 1].y, pulseWin_[i + 1].z};
        for (int k = ia; k <= ib; ++k) {
            double w = (t0 + k / hz - ta) / (tb - ta);
            if (w < 0.0) w = 0.0;
            if (w > 1.0) w = 1.0;
            for (int axis = 0; axis < 3; ++axis)
                g[static_cast<size_t>(k) * 3 + axis] = va[axis] + w * (vb[axis] - va[axis]);
        }
    }
    int kMin = static_cast<int>(hz / cfg_.pulseMaxHz);
    int kMax = static_cast<int>(hz / cfg_.pulseMinHz);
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
    if (bestK > 0 && best >= cfg_.bpmMinConf) {
        bpm_ = 60.0 * hz / bestK;
        bpmConf_ = best;
    } else {
        bpm_ = 0.0;
        bpmConf_ = best;
    }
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

    shakeWin_.push_back({s.t, f.lin});
    while (!shakeWin_.empty() && s.t - shakeWin_.front().t > cfg_.shakeWindowSec)
        shakeWin_.erase(shakeWin_.begin());
    f.shakePeak = 0.0;
    for (const Pt& p : shakeWin_) f.shakePeak = std::max(f.shakePeak, p.v);
    if (f.lin > cfg_.shakeThresholdG && s.t - lastShakeT_ > cfg_.shakeRefractorySec) {
        shakeTimes_.push_back(s.t);
        lastShakeT_ = s.t;
    }
    while (!shakeTimes_.empty() && s.t - shakeTimes_.front() > cfg_.shakeWindowSec)
        shakeTimes_.erase(shakeTimes_.begin());
    f.shakeCount = static_cast<unsigned>(shakeTimes_.size());

    calmWin_.push_back({s.t, f.rollDeg, f.pitchDeg});
    while (!calmWin_.empty() && s.t - calmWin_.front().t > cfg_.calmWindowSec)
        calmWin_.erase(calmWin_.begin());
    if (calmWin_.size() >= 5) {
        double mr = 0.0, mp = 0.0;
        for (const TiltPt& p : calmWin_) {
            mr += p.roll;
            mp += p.pitch;
        }
        mr /= static_cast<double>(calmWin_.size());
        mp /= static_cast<double>(calmWin_.size());
        double vr = 0.0, vp = 0.0;
        for (const TiltPt& p : calmWin_) {
            vr += (p.roll - mr) * (p.roll - mr);
            vp += (p.pitch - mp) * (p.pitch - mp);
        }
        const double sd = std::sqrt((vr + vp) / static_cast<double>(calmWin_.size()));
        f.calm = 1.0 / (1.0 + sd);
    } else {
        f.calm = 1.0;
    }

    pulseWin_.push_back({s.t, f.lx, f.ly, f.lz});
    while (!pulseWin_.empty() && s.t - pulseWin_.front().t > cfg_.pulseWindowSec)
        pulseWin_.erase(pulseWin_.begin());
    if (s.t - lastPulseCalcT_ >= 0.25 && !pulseWin_.empty() &&
        s.t - pulseWin_.front().t >= 3.0) {
        lastPulseCalcT_ = s.t;
        computePulse();
    }
    f.bpm = bpm_;
    f.bpmConf = bpmConf_;
    return f;
}

}  // namespace skyggelund::sensors
