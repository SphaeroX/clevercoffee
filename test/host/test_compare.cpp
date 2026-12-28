// Alter und neuer Regler an denselben Strecken: Kaltstart, Halten, Bezug, Erholung.
#include "old_controller.h"
#include "rig.h"

#include "core/estimator.h"

#include <functional>

namespace {

constexpr double kSet = 93;
constexpr double kShotS = 30;

struct Result {
    double settleS = 0;    // danach bleibt der Sensor in +-0,5 K
    double overshootK = 0; // ueber dem hoechsten Sollwert, die neue Regelung ueberheizt zum Durchwaermen mit Absicht
    double rippleK = 0;    // groesste Abweichung im Beharrungszustand
    double dipK = 0;       // tiefste Boilertemperatur im Bezug (wahrer Wert)
    double recoverS = 0;   // ab Bezugsende, danach bleibt der Sensor in +-0,5 K
    double reboundK = 0;   // hoechster Sensorwert nach dem Bezug
};

/// step(brewing, brewS) rechnet 200 ms und liefert {Sensorwert, wahrer Boiler}.
struct Sample {
    double sensorC, boilerC, setC;
};
Result measure(const std::function<Sample(bool, double)>& step) {
    constexpr double dt = 0.2;
    Result r;
    double t = 0;
    double highest = kSet;
    for (; t < 1800; t += dt) {
        const Sample now = step(false, 0);
        const double e = now.sensorC - kSet;
        highest = std::max(highest, now.setC);
        r.overshootK = std::max(r.overshootK, now.sensorC - highest);
        if (std::fabs(e) > 0.5) {
            r.settleS = t;
        }
    }
    for (; t < 3000; t += dt) {
        r.rippleK = std::max(r.rippleK, std::fabs(step(false, 0).sensorC - kSet));
    }
    const double before = step(false, 0).boilerC;
    for (double s = 0; s < kShotS; s += dt) {
        r.dipK = std::max(r.dipK, before - step(true, s).boilerC);
    }
    for (double s = 0; s < 600; s += dt) {
        const double e = step(false, 0).sensorC - kSet;
        r.reboundK = std::max(r.reboundK, e);
        if (std::fabs(e) > 0.5) {
            r.recoverS = s;
        }
    }
    return r;
}

/// Beide Regler werden am selben gefilterten Messwert beurteilt.
struct Judge {
    TempEstimator filter;
    double add(double raw) {
        filter.update(static_cast<float>(raw), 0.2f);
        return filter.temp();
    }
};

Result runOld(const PlantParams& params) {
    Plant plant(params, 3);
    OldController ctl;
    Judge judge;
    return measure([&](bool brewing, double brewS) {
        const double raw = plant.read();
        ctl.step(raw, brewing, brewS);
        int on = 0;
        for (int i = 0; i < 20; ++i) {
            on += ctl.tick();
        }
        plant.step(0.2, on / 20.0, brewing ? 2 : 0, brewing, 0);
        return Sample{judge.add(raw), plant.boilerC, kSet};
    });
}

Result runNew(const PlantParams& params, const Settings& settings) {
    Rig rig(settings, params, 0, 3);
    rig.boot();
    rig.cmd(Command::PowerOn);
    const Result r = measure([&](bool brewing, double) {
        rig.brewSwitch = brewing;
        rig.step();
        return Sample{rig.st().tempC, rig.plant.boilerC, rig.st().setC};
    });
    CHECK(rig.st().fault == Fault::None);
    CHECK(rig.shots == 1);
    return r;
}

Settings baseSettings() {
    Settings s = testSettings();
    s.standbyEnabled = false;
    return s;
}

Settings learnedSettings(const PlantParams& params) {
    Settings s = baseSettings();
    for (unsigned i = 0; i < 5; ++i) {
        Rig rig(s, params, 0, 20 + i);
        rig.boot();
        rig.cmd(Command::PowerOn);
        rig.run(500);
        s = rig.machine.settings();
    }
    Rig rig(s, params, 0, 30);
    rig.boot();
    CHECK(rig.heatToReady());
    CHECK(rig.cmd(Command::AutotuneStart));
    CHECK(rig.runUntil([&] { return !rig.is(State::Autotune); }, 2500));
    CHECK(rig.st().tuneError == 0);
    s = rig.machine.settings();
    return s;
}

void print(const char* plant, const char* who, const Result& r) {
    std::printf("  %-24s %-14s %7.0f %7.2f %7.2f %7.2f %7.0f %7.2f\n", plant, who, r.settleS, r.overshootK, r.rippleK,
                r.dipK, r.recoverS, r.reboundK);
}

} // namespace

TEST(compareWithOldController) {
    std::printf("  %-24s %-14s %7s %7s %7s %7s %7s %7s\n", "Strecke", "Regler", "Ein[s]", "Ueber", "Halten", "Einbr.",
                "Erhol.", "Nach");
    for (const PlantParams& p : plantVariants()) {
        print(p.name.c_str(), "alt", runOld(p));
        const Result fresh = runNew(p, baseSettings());
        print("", "neu, Import", fresh);
        const Result tuned = runNew(p, learnedSettings(p));
        print("", "neu, gelernt", tuned);
        CHECK_LE(tuned.overshootK, 1.5);
        CHECK_LE(tuned.rippleK, 0.3);
        CHECK_LE(fresh.rippleK, 0.3);
        CHECK_LE(tuned.reboundK, 1.5);
    }
}

TEST_MAIN()
