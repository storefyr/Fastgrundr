// ============================================================================
//  evdev_decoder.hpp — intern: parsing af Linux input-event-strømme +
//  automatisk enheds-skalering til g. Kun de nødvendige dele af den
//  årtusindstabile input-ABI defineres lokalt, så cross-build ikke behøver
//  kernel-headers.
// ============================================================================
#pragma once

#include <algorithm>
#include <cstdint>
#include <sys/time.h>

#include "../include/sensors/sensors.hpp"

namespace skyggelund::sensors::detail {

struct SkInputEvent {
    struct timeval time;
    std::uint16_t type;
    std::uint16_t code;
    std::int32_t value;
};

constexpr std::uint16_t kEvSyn = 0x00;
constexpr std::uint16_t kEvAbs = 0x03;
constexpr std::uint16_t kSynReport = 0x00;
constexpr std::uint16_t kAbsX = 0x00;
constexpr std::uint16_t kAbsY = 0x01;
constexpr std::uint16_t kAbsZ = 0x02;

// Matcher kernelens struct input_absinfo (ABI-stabil).
struct SkAbsInfo {
    std::int32_t value;
    std::int32_t minimum;
    std::int32_t maximum;
    std::int32_t fuzz;
    std::int32_t flat;
    std::int32_t resolution;
};

// Dekoder én event-strøm. Akser sættes med setAxisResolution(code, enheder pr. LSB).
class EvdevDecoder {
public:
    void setAxisResolution(int code, double resolution) {
        if (resolution <= 0.0) resolution = 1.0;
        if (code == kAbsX) rx_ = resolution;
        else if (code == kAbsY) ry_ = resolution;
        else if (code == kAbsZ) rz_ = resolution;
    }
    void reset() { haveX_ = haveY_ = haveZ_ = anyAbs_ = false; }
    // Returnerer true når en SYN_REPORT afslutter en prøve med mindst én ABS-akse.
    bool feed(const SkInputEvent& ev, AccelSample& out) {
        if (ev.type == kEvAbs) {
            const double r = ev.code == kAbsX ? rx_ : ev.code == kAbsY ? ry_ : rz_;
            const double v = static_cast<double>(ev.value) / r;
            if (ev.code == kAbsX) { x_ = v; haveX_ = true; }
            else if (ev.code == kAbsY) { y_ = v; haveY_ = true; }
            else if (ev.code == kAbsZ) { z_ = v; haveZ_ = true; }
            anyAbs_ = true;
        } else if (ev.type == kEvSyn && ev.code == kSynReport && anyAbs_) {
            out.t = static_cast<double>(ev.time.tv_sec) +
                    static_cast<double>(ev.time.tv_usec) / 1.0e6;
            out.x = x_; out.y = y_; out.z = z_;
            reset();
            return true;
        }
        return false;
    }
private:
    bool haveX_ = false, haveY_ = false, haveZ_ = false, anyAbs_ = false;
    double x_ = 0.0, y_ = 0.0, z_ = 0.0;
    double rx_ = 1.0, ry_ = 1.0, rz_ = 1.0;
};

// Autokalibrering: de fleste accelerometre rapporterer m/s² (Android HAL /
// sensord), nogle få g eller mg. Median af |v| over de første prøver
// afgør skalaen, så uddata altid ender i g.
class AutoScaler {
public:
    static constexpr int kMinSamples = 100;
    void add(double mag) {
        if (n_ < kMinSamples) buf_[n_++] = mag;
        if (n_ == kMinSamples && !calibrated_) {
            calibrated_ = true;
            double sorted[kMinSamples];
            std::copy(buf_, buf_ + kMinSamples, sorted);
            std::sort(sorted, sorted + kMinSamples);
            const double m = sorted[kMinSamples / 2];
            if (m >= 8.0 && m <= 12.0) scale_ = 1.0 / 9.80665;       // m/s²
            else if (m >= 0.8 && m <= 1.2) scale_ = 1.0;               // allerede g
            else if (m >= 800.0 && m <= 1200.0) scale_ = 1.0 / 1000.0; // mg
            else if (m >= 0.08 && m <= 0.12) scale_ = 1.0 / 0.0980665;
            // ellers: behold default (m/s²)
        }
    }
    bool calibrated() const { return calibrated_; }
    double scale() const { return scale_; }
    double lastMedian() const {
        if (n_ < kMinSamples) return 0.0;
        double sorted[kMinSamples];
        std::copy(buf_, buf_ + kMinSamples, sorted);
        std::sort(sorted, sorted + kMinSamples);
        return sorted[kMinSamples / 2];
    }
private:
    double buf_[kMinSamples] = {0.0};
    int n_ = 0;
    bool calibrated_ = false;
    double scale_ = 1.0 / 9.80665;  // default: m/s² -> g
};

}  // namespace skyggelund::sensors::detail
