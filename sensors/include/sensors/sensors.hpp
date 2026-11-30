// ============================================================================
//  Skyggelund Saga / Fastgrundr — sensor-lag (accelerometer + magnetometer)
//
//  Generisk, game-agnostisk adgang til accelerometer- og kompas-data på Jolla
//  Phone 2026 (Sailfish OS 5.x, aarch64). Skyggelund Saga linker dette
//  bibliotek og bestemmer SELV, hvad data betyder i hvert scenarie:
//  Verdensbalance (rolig hældning), ryst af lygte, kugle-i-labyrint
//  (tyngdekraft), hjertebanken (rytmisk puls) — alt sammen bygger på de
//  samme rå prøver + de generiske afledte mål her.
//
//  Enheder: alle prøver og afledte mål er i g (1 g = 9.80665 m/s²),
//  tyngdekraft INKLUDERET i rå x/y/z.
//
//  Kilder (auto-rækkefølge i makeAutoSource):
//    - sensord: Sailfish sensor framework over system-D-Bus
//      (com.nokia.SensorService). Kører i en ISOLERET child-proces, der
//      skriver parse'de prøver på et pipe — et crash i D-Bus-koden kan
//      aldrig crashe spillet (samme mønster som GPU-proben i dual-path).
//      libdbus-1.so.3 dlopen'es ved køretid, så der er ingen
//      build/link-afhængighed.
//    - evdev:   direkte /dev/input/event* (hvis noden er tilgængelig).
//    - file:    tekstlinjer "t x y z" (replay/test).
//
//  SOP "Fastgrundr-filteret": ingen kilde må kunne crashe parent-processen;
//  ved fejl returnerer open() false og næste kilde prøves.
// ============================================================================
#pragma once

#include <memory>
#include <string>
#include <vector>

namespace skyggelund::sensors {

namespace detail {

// Fast ringbuffer med O(1) push/pop — sliding windows uden flytning af elementer.
template <typename T, size_t N>
class RingBuffer {
public:
    void push(const T& v) {
        if (count_ == N) {
            buf_[head_] = v;
            head_ = (head_ + 1) % N;
        } else {
            buf_[(head_ + count_) % N] = v;
            ++count_;
        }
    }
    void popFront() {
        if (count_ > 0) {
            head_ = (head_ + 1) % N;
            --count_;
        }
    }
    const T& front() const { return buf_[head_]; }
    const T& at(size_t i) const { return buf_[(head_ + i) % N]; }  // logisk indeks — O(1), ingen kopi
    bool empty() const { return count_ == 0; }
    size_t size() const { return count_; }
    void clear() {
        head_ = 0;
        count_ = 0;
    }
    template <typename F>
    void forEach(F&& f) const {
        for (size_t i = 0; i < count_; ++i) f(buf_[(head_ + i) % N]);
    }

private:
    T buf_[N];
    size_t head_ = 0;
    size_t count_ = 0;
};

}  // namespace detail

// Én accelerometer-prøve. t = sekunder (vilkårlig, men monoton oprindelse).
struct AccelSample {
    double t = 0.0;
    double x = 0.0, y = 0.0, z = 0.0;  // rå acceleration i g (inkl. tyngdekraft)
};

// Kilde-interface: ikke-blokerende læsning med timeout.
class IAccelSource {
public:
    virtual ~IAccelSource() = default;
    virtual std::string name() const = 0;    // "sensord" | "evdev" | "file"
    virtual std::string detail() const = 0;  // enhedssti / D-Bus-detaljer / filsti
    virtual bool open() = 0;                 // false = ikke tilgængelig (aldrig crash)
    virtual bool read(AccelSample& out, int timeoutMs) = 0;  // false = timeout/EOF
    virtual void close() = 0;
};

std::unique_ptr<IAccelSource> makeSensordSource();                          // sensord via system-D-Bus (child-proces)
std::unique_ptr<IAccelSource> makeIioSource(const std::string& root = "");  // /sys/bus/iio/devices (tom = default/env)
std::unique_ptr<IAccelSource> makeEvdevSource(const std::string& device = "");  // tom = autoscan /dev/input/event*
std::unique_ptr<IAccelSource> makeFileSource(const std::string& path, bool loop = false);
std::unique_ptr<IAccelSource> makeAutoSource();  // sensord -> iio -> evdev (første der virker)

// ---------------------------------------------------------------------------
//  Generisk analytik — afledte mål som spillene frit kan bruge:
//    hældning (roll/pitch), lineær bevægelse, ryk/energi (shake),
//    dominerende puls i slag/min (bpm) og rolighed (calm).
// ---------------------------------------------------------------------------
struct Frame {
    double t = 0.0;
    double x = 0.0, y = 0.0, z = 0.0;   // rå prøve i g
    double gx = 0.0, gy = 0.0, gz = 0.0;  // tyngdekrafts-estimat (EMA) i g
    double lx = 0.0, ly = 0.0, lz = 0.0;  // lineær bevægelse (rå minus tyngdekraft) i g
    double mag = 0.0;   // |rå| i g
    double lin = 0.0;   // |lineær| i g
    double jerk = 0.0;  // |d(lineær)/dt| i g/s
    double rollDeg = 0.0;   // hældning omkring x-aksen udledt af tyngdekraft, grader
    double pitchDeg = 0.0;  // hældning omkring y-aksen, grader
    double shakePeak = 0.0;     // største |lineær| i ryk-vinduet, g
    unsigned shakeCount = 0;    // antal ryk over tærsklen i ryk-vinduet
    double bpm = 0.0;           // dominerende puls 0.8-2.5 Hz i slag/min (0 = ingen fundet)
    double bpmConf = 0.0;       // hvor sikker puls-estimatet er, 0..1
    double calm = 1.0;          // rolighed 0..1 (1 = helt stille) ud fra hældningsvarians
};

class AccelAnalytics {
public:
    struct Config {
        double gravityTauSec = 0.35;    // EMA-tidskonstant for tyngdekrafts-estimatet
        double shakeThresholdG = 1.2;   // ryk-tærskel (|lineær| over dette = ryk)
        double shakeRefractorySec = 0.25;
        double shakeWindowSec = 0.6;    // ryk-vindue (shakePeak/shakeCount kigger her)
        double pulseMinHz = 0.8;        // puls-bånd 0.8-2.5 Hz = 48-150 slag/min
        double pulseMaxHz = 2.5;
        double pulseWindowSec = 4.0;    // analysevindue for puls
        int pulseGridHz = 50;           // intern uniform gitter til puls
        double bpmMinConf = 0.35;       // mindste korrelation før bpm rapporteres
        double calmWindowSec = 1.0;     // vindue for rolighed
    };

    AccelAnalytics() = default;
    explicit AccelAnalytics(Config cfg);
    Frame push(const AccelSample& s);
    void reset();
    const Config& config() const { return cfg_; }

private:
    Config cfg_;
    bool init_ = false;
    double lastT_ = 0.0;
    double gx_ = 0.0, gy_ = 0.0, gz_ = 0.0;
    double plx_ = 0.0, ply_ = 0.0, plz_ = 0.0;
    double lastShakeT_ = -1e9;
    struct Pt { double t, v; };
    struct VecPt { double t, x, y, z; };
    struct TiltPt { double t, roll, pitch; };
    // sliding windows som faste ringbuffere — O(1) pr. prøve, ingen element-flytning
    detail::RingBuffer<Pt, 512> shakeWin_;
    detail::RingBuffer<double, 512> shakeTimes_;
    detail::RingBuffer<VecPt, 4096> pulseWin_;
    detail::RingBuffer<TiltPt, 1024> calmWin_;
    double lastPulseCalcT_ = -1e9;
    double bpm_ = 0.0, bpmConf_ = 0.0;
    std::vector<double> pulseGrid_;  // genbrugt gitter-buffer — puls uden nye allokeringer
    void computePulse();
};

// ---------------------------------------------------------------------------
//  Magnetometer (kompas) — samme arkitektur som accelerometeret, men RÅ data:
//  prøver leveres i kilde-enheder (sensord: typisk µT; iio: in_mag_raw *
//  in_mag_scale) uden nogen fortolkning af nord-retning — det overliggende
//  lag (spillet) bestemmer selv, hvordan orientering læses.
// ---------------------------------------------------------------------------
struct MagSample {
    double t = 0.0;
    double x = 0.0, y = 0.0, z = 0.0;  // rå magnetfelt-komponenter (kilde-enhed)
};

class IMagSource {
public:
    virtual ~IMagSource() = default;
    virtual std::string name() const = 0;    // "sensord" | "iio" | "file"
    virtual std::string detail() const = 0;
    virtual bool open() = 0;                 // false = ikke tilgængelig (aldrig crash)
    virtual bool read(MagSample& out, int timeoutMs) = 0;  // false = timeout/EOF
    virtual void close() = 0;
};

std::unique_ptr<IMagSource> makeSensordMagSource();                          // sensord via system-D-Bus (child-proces)
std::unique_ptr<IMagSource> makeIioMagSource(const std::string& root = "");  // /sys/bus/iio/devices in_mag_*
std::unique_ptr<IMagSource> makeFileMagSource(const std::string& path, bool loop = false);
std::unique_ptr<IMagSource> makeAutoMagSource();  // sensord -> iio (første der virker)

// Generisk analytik for kompasset — samme slags afledte mål som accelerometeret:
// feltstyrke, udjævnet feltstyrke, ændringsrate (jerk), magnetiske forstyrrelser
// (f.eks. metal i nærheden), rytmisk puls (bpm), rolighed (calm) og en rå
// heading = atan2(y, x) i grader for en fladt liggende enhed (konventionen
// for hvad der er "nord" bestemmes af spillet).
struct MagFrame {
    double t = 0.0;
    double x = 0.0, y = 0.0, z = 0.0;  // rå prøve (kilde-enhed)
    double mag = 0.0;      // |m| feltstyrke
    double smooth = 0.0;   // EMA-udjævnet feltstyrke
    double jerk = 0.0;     // |d(mag)/dt|
    double distPeak = 0.0;      // største |mag - smooth| i forstyrrelse-vinduet
    unsigned distCount = 0;     // antal forstyrrelser over tærsklen i vinduet
    double bpm = 0.0;           // dominerende puls 0.8-2.5 Hz i slag/min (0 = ingen)
    double bpmConf = 0.0;       // 0..1
    double calm = 1.0;          // rolighed 0..1 ud fra relativ varians af feltstyrken
    double headingDeg = 0.0;    // atan2(x, y) i grader, nål-konvention (rå — spillet tolker)
    double headingTiltDeg = 0.0;  // tilt-kompenseret heading (kræver tyngdekraft fra accel);
                                  // uden tyngdekraft = headingDeg. Stabil uanset hvordan
                                  // enheden holdes/vinkles i rummet (0–90° hældning).
    bool tiltDegenerate = false;  // true når projektionen er tvetydig (skærm vendt mod
                                  // horisonten, >90° vip) — så bør headingTiltDeg ikke bruges
};

class MagAnalytics {
public:
    struct Config {
        double headingOffsetDeg = 0.0;   // aksekonvention-korrektion (0 = rå atan2(y,x));
                                         // på Jolla Phone 2026 er sensord-akserne drejet
                                         // 180° ift. skærmen → brug 180 for "top=nord"
        double smoothTauSec = 0.25;      // EMA-tidskonstant for feltstyrke
        double distThreshold = 10.0;     // forstyrrelse-tærskel |mag-smooth| (kilde-enheder)
        double distRefractorySec = 0.25;
        double distWindowSec = 0.6;      // forstyrrelse-vindue (distPeak/distCount)
        double pulseMinHz = 0.8;         // puls-bånd 0.8-2.5 Hz = 48-150 slag/min
        double pulseMaxHz = 2.5;
        double pulseWindowSec = 4.0;     // analysevindue for puls
        int pulseGridHz = 50;            // internt uniformt gitter til puls
        double bpmMinConf = 0.35;
        double calmWindowSec = 1.0;      // vindue for rolighed
    };

    MagAnalytics() = default;
    explicit MagAnalytics(Config cfg);
    MagFrame push(const MagSample& s);  // flad antagelse: headingTiltDeg = headingDeg
    // Med tyngdekraftsvektor (gx,gy,gz i g, f.eks. fra AccelAnalytics::Frame) beregnes
    // tilt-kompenseret heading — præcis uanset enhedens vinkel i rummet.
    MagFrame push(const MagSample& s, double gx, double gy, double gz);
    void reset();
    const Config& config() const { return cfg_; }

private:
    Config cfg_;
    bool init_ = false;
    double lastT_ = 0.0;
    double smooth_ = 0.0;
    double prevMag_ = 0.0;
    double lastDistT_ = -1e9;
    struct Pt { double t, v; };
    struct VecPt { double t, x, y, z; };
    // sliding windows som faste ringbuffere — O(1) pr. prøve, ingen element-flytning
    detail::RingBuffer<Pt, 512> distWin_;
    detail::RingBuffer<double, 512> distTimes_;
    detail::RingBuffer<VecPt, 4096> pulseWin_;
    detail::RingBuffer<Pt, 1024> calmWin_;
    double lastPulseCalcT_ = -1e9;
    double bpm_ = 0.0, bpmConf_ = 0.0;
    std::vector<double> pulseGrid_;  // genbrugt gitter-buffer — puls uden nye allokeringer
    void computePulse();
};

// ---------------------------------------------------------------------------
//  Sensor-fusion: accelerometer + magnetometer i ét resultat.
//  Leverer BÅDE de rå, ubehandlede målinger (accelRaw/magRaw + deres analytik)
//  OG den stabiliserede, tilt-kompenserede retning (headingDeg) — det
//  overliggende lag vælger selv, hvad det vil bruge.
// ---------------------------------------------------------------------------
class SensorFusion {
public:
    struct Config {
        double headingTauSec = 0.2;      // udjævning af stabiliseret heading (0 = fra)
        double headingOffsetDeg = 0.0;   // videreføres til MagAnalytics (aksekonvention)
    };
    struct Fused {
        AccelSample accelRaw{};  // rå accel-prøve (g)
        MagSample magRaw{};      // rå mag-prøve (kilde-enhed)
        Frame accel;             // accel-analytik (hældning, ryk, puls, ro)
        MagFrame mag;            // mag-analytik (rå headingDeg, feltstyrke, forstyrrelser)
        double rollDeg = 0.0, pitchDeg = 0.0;   // tyngdekraftsbaseret hældning
        double headingDeg = 0.0;                // STABILISERET tilt-kompenseret heading, grader
        bool headingValid = false;              // true når både accel og mag er set
        bool headingTiltValid = false;          // false kun hvis tyngdekraften er ~0
                                                // (frit fald) — ellers gyldig ved alle vinkler
    };

    SensorFusion() = default;
    explicit SensorFusion(Config cfg);
    void pushAccel(const AccelSample& s);
    void pushMag(const MagSample& s);
    const Fused& frame() const { return f_; }
    void reset();
    const Config& config() const { return cfg_; }

private:
    Config cfg_;
    AccelAnalytics accelAn_;
    MagAnalytics magAn_;
    Fused f_;
    double hSin_ = 0.0, hCos_ = 1.0;  // udjævnet heading som (sin, cos) — håndterer wrap-around
    double lastMagT_ = 0.0;
    bool haveAccel_ = false;
    bool haveMag_ = false;
};

// Selftest: syntetiske scenarier (hvile, hældning, ryst, puls) gennem
// analytikken + parser-tests af evdev/file/iio-kilder + mag-scenarier +
// fusion-scenarie + graceful degradation af sensord uden systembus.
// Logger "[sensor-selftest] ..." på stderr. Returnerer true ved PASS.
bool runSelfTest();

}  // namespace skyggelund::sensors
