// Geschlossener Regelkreis an neun Streckenvarianten.
#include "rig.h"

#include <cmath>
#include <utility>

#include "core/group.h"

#include "core/heatup.h"
#include "core/warmup.h"

namespace {

Settings alwaysOn() {
    Settings s = testSettings();
    s.standbyEnabled = false;
    return s;
}

struct Peak {
    float lo = 1000, hi = -1000;
    void add(float t) {
        lo = std::min(lo, t);
        hi = std::max(hi, t);
    }
};
Peak watch(Rig& r, double seconds) {
    Peak p;
    r.runUntil([&] { p.add(r.st().tempC); return false; }, seconds);
    return p;
}

} // namespace

TEST(coldStartLearnsAndHoldsOnAllPlants) {
    for (const PlantParams& p : plantVariants()) {
        Settings s = alwaysOn();
        float first = 0, last = 0;
        for (unsigned i = 0; i < 6; ++i) {
            Rig r(s, p, 0, i + 1);
            r.boot();
            r.cmd(Command::PowerOn);
            last = watch(r, 900).hi - kWarmupMaxC;
            first = i == 0 ? last : first;
            CHECK_LE(std::fabs(r.machine.settings().coastS - s.coastS), 2.01);
            s = r.machine.settings();
            if (i == 5) {
                CHECK(r.runUntil([&] { return r.is(State::Ready); }, 900));
                r.run(120);   // "Bereit" gilt schon knapp ueber dem Sollwert
                const Peak hold = watch(r, 1800);
                CHECK_LE(hold.hi - 93, 0.3);
                CHECK_LE(93 - hold.lo, 0.3);
                CHECK(r.st().fault == Fault::None);
            }
        }
        std::printf("  %-24s Ueberschwingen erster Start %.2f K, nach 5 Starts %.2f K, coastS %.1f\n", p.name.c_str(),
                    first, last, s.coastS);
        CHECK_LE(last, 1.5);
    }
}

TEST(factoryDefaultsFitTheRealMachine) {
    // Auslieferungswerte ohne Autotune und ohne gelernte Starts.
    Rig cold(factorySettings(), realSilvia());
    cold.boot();
    cold.cmd(Command::PowerOn);
    const float peak = watch(cold, 900).hi - kWarmupMaxC;
    CHECK(cold.runUntil([&] { return cold.is(State::Ready); }, 900));
    const Peak hold = watch(cold, 1200);
    std::printf("  Auslieferung: Kaltstart %+.2f K, Halten %.2f K\n", peak, hold.hi - hold.lo);
    CHECK_LE(peak, 3);
    CHECK_LE(hold.hi - 93, 0.5);
    CHECK_LE(93 - hold.lo, 0.5);

    // Heiss wieder eingeschaltet: kein nennenswertes Ueberschwingen.
    Rig warm(factorySettings(), realSilvia());
    for (int i = 0; i < 1500; ++i) {
        warm.plant.boilerC = 91;
        warm.plant.groupC = 80;
        warm.plant.step(0.2, 0, 0, false, 0);
    }
    warm.machine.recall({91, 80});
    warm.boot();
    warm.cmd(Command::PowerOn);
    CHECK_LE(watch(warm, 900).hi - 93, 1.5);
}

TEST(rememberedWarmthShortensRestart) {
    // Eine halbe Stunde an, dann unterschiedlich lange aus. Die gemerkte Gruppe verkuerzt das Warten,
    // darf aber nie waermer geschaetzt werden, als sie nach der Pause sein kann.
    Rig before(factorySettings(), realSilvia());
    before.boot();
    before.cmd(Command::PowerOn);
    before.run(1750);
    const Warmth last = before.st().warmth;
    float previous = 0;
    for (const double pauseMin : {0.5, 7.0, 30.0, 600.0}) {
        Plant cooled = before.plant;
        for (int i = 0; i < pauseMin * 300; ++i) {
            cooled.step(0.2, 0, 0, false, 0);
        }
        float readyS[2] = {}, group = 0;
        for (const bool remembered : {false, true}) {
            Rig r(factorySettings(), realSilvia());
            r.plant = cooled;
            if (remembered) {
                r.machine.recall(last);
            }
            r.boot();
            group = r.st().groupC;
            const uint32_t t0 = r.now;
            r.cmd(Command::PowerOn);
            const float peak = watch(r, 60).hi;
            CHECK(r.runUntil([&] { return r.is(State::Ready); }, 1500));
            readyS[remembered] = (r.now - t0) / 1000.0f;
            CHECK_LE(std::max(peak, watch(r, 200).hi), kWarmupMaxC + 3);
        }
        std::printf("  %.1f min aus: bereit nach %.0f s statt %.0f s\n", pauseMin, readyS[1], readyS[0]);
        CHECK_LE(group, last.groupC + 0.1);
        CHECK_LE(readyS[1], readyS[0] + 5);
        CHECK_LE(previous, readyS[1] + 1);
        previous = readyS[1];
        if (pauseMin < 1) CHECK_LE(readyS[1], 90);
        if (pauseMin == 7) CHECK_LE(readyS[1], 0.7 * readyS[0]);
    }
}

TEST(uselessWarmthIsIgnored) {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (const Warmth& last : {Warmth{}, Warmth{nan, 80}, Warmth{93, 0}, Warmth{500, 90}, Warmth{-3, 20}}) {
        CHECK(std::isnan(groupAfterPause(last, 60, PlantModel{})));
    }
    CHECK_NEAR(groupAfterPause({93, 88}, 95, PlantModel{}), 88, 0.01);   // Boiler inzwischen waermer
    CHECK_NEAR(groupAfterPause({93, 88}, 15, PlantModel{}), 22, 1);      // kaelter als die Umgebung: endet
}

// Leerbezug, Bezug, Leerbezug wie am 25.12.2026: Der I-Anteil darf den Kaelteeinbruch nicht als Dauerbedarf lernen.
TEST(drawsDoNotWindUpTheIntegral) {
    for (const double shotFlow : {1.6, 4.0}) {
        Rig r(factorySettings(), realSilvia());
        for (int i = 0; i < 1500; ++i) {
            r.plant.boilerC = 93;
            r.plant.groupC = 88;
            r.plant.step(0.2, 0, 0, false, 0);
        }
        r.machine.recall({93, 88});
        r.boot();
        r.cmd(Command::PowerOn);
        r.run(900);
        const auto draw = [&](double flow, double seconds, double pause) {
            r.brewWaterGs = flow;
            r.brewSwitch = true;
            r.run(seconds);
            r.brewSwitch = false;
            r.run(pause);
        };
        draw(7, 8, 125);
        draw(shotFlow, 26, 18);
        draw(7, 8, 0);
        CHECK_LE(watch(r, 400).hi - 93, 0.6);
        CHECK_LE(std::fabs(r.st().tempC - 93), 0.4);
    }
}

// Wasser ablassen, Milchkaennchen holen, schaeumen: Die Heizung darf dabei nicht auf Restwaerme warten.
TEST(steamDrawIsReheatedAtOnce) {
    Rig r(factorySettings(), realSilvia());
    for (int i = 0; i < 1500; ++i) {
        r.plant.boilerC = 93;
        r.plant.groupC = 85;
        r.plant.step(0.2, 0, 0, false, 0);
    }
    r.machine.recall({93, 90});
    r.boot();
    r.cmd(Command::PowerOn);
    r.run(200);
    r.cmd(Command::SteamOn);
    CHECK(r.runUntil([&] { return r.st().tempC >= 115; }, 300));
    double power = 0;
    double boilerLow = 999;
    int steps = 0;
    for (const auto& [grams, seconds] : {std::pair{0.6, 8}, {0.0, 14}, {0.6, 28}}) {
        r.steamGs = grams;
        for (int i = 0; i < seconds * 5; ++i, ++steps) {
            r.step();
            power += r.out.heaterPct;
            boilerLow = std::min(boilerLow, r.plant.boilerC);
        }
    }
    r.steamGs = 0;
    CHECK(power / steps >= 35);
    CHECK(boilerLow >= 107);
    CHECK_LE(watch(r, 300).hi, 125);
    CHECK(r.st().fault == Fault::None);
}

TEST(shortReheatHardlyOvershoots) {
    for (const float gap : {8.5f, 10.0f, 13.0f}) {
        Rig r(factorySettings(), realSilvia());
        for (int i = 0; i < 1500; ++i) {
            r.plant.boilerC = 93 - gap;
            r.plant.groupC = 80;
            r.plant.step(0.2, 0, 0, false, 0);
        }
        r.machine.recall({93 - gap, 80});
        r.boot();
        r.cmd(Command::PowerOn);
        CHECK_LE(watch(r, 600).hi - 93, 1.5);
    }
}

TEST(readyToleranceIsAdjustable) {
    for (const float band : {0.2f, 0.5f, 2.0f}) {
        Settings s = factorySettings();
        s.readyBandK = band;
        Rig r(s, realSilvia());
        r.boot();
        r.cmd(Command::PowerOn);
        CHECK(r.runUntil([&] { return r.is(State::Ready); }, 1500));
        CHECK_LE(std::fabs(r.st().tempC - 93), band + 0.01);
        r.run(300);
        Settings moved = s;
        moved.beans[0].tempC = 93 + band + 0.3f;   // innerhalb der Haltegrenze: bleibt bereit
        r.machine.updateSettings(moved);
        r.run(5);
        CHECK(r.is(State::Ready));
        moved.beans[0].tempC = 93 + band + 2.2f;
        r.machine.updateSettings(moved);
        r.run(1);
        CHECK(!r.is(State::Ready));
    }
}

TEST(badCoastValuesConverge) {
    for (float coast : {2.0f, 25.0f}) {
        Settings s = alwaysOn();
        s.coastS = coast;
        for (unsigned i = 0; i < 12; ++i) {
            Rig r(s, {}, 0, i + 1);
            r.boot();
            r.cmd(Command::PowerOn);
            r.run(600);
            s = r.machine.settings();
        }
        CHECK_NEAR(s.coastS, 8.5, 2.5);
    }
}

TEST(learnsOnlyFromGenuineColdStarts) {
    WarmRig hot(alwaysOn());
    hot.plant.boilerC = 75;
    hot.run(60);
    hot.boot();
    hot.cmd(Command::PowerOn);
    CHECK_LE(watch(hot, 400).hi, 94.5);
    CHECK(hot.settingsChanges == 0);

    Rig drawn(alwaysOn());
    drawn.boot();
    drawn.cmd(Command::PowerOn);
    drawn.run(100);
    drawn.brewSwitch = true;
    drawn.run(10);
    drawn.brewSwitch = false;
    drawn.run(400);
    CHECK(drawn.settingsChanges == 0);
}

TEST(readyMeansWarmGroupAndDoesNotFlap) {
    for (const PlantParams& p : plantVariants()) {
        Rig r(alwaysOn(), p);
        r.boot();
        r.cmd(Command::PowerOn);
        r.run(5);
        const int eta = r.st().etaS;
        const uint32_t t0 = r.now;
        CHECK(r.runUntil([&] { return r.is(State::Ready); }, 3000));
        const double real = (r.now - t0) / 1000.0;
        CHECK_LE(std::fabs(eta - real), 0.2 * real);
        CHECK(r.st().groupC >= 78.8 && r.st().etaS == 0);
        int lost = 0;
        r.runUntil([&] { lost += !r.st().ready; return false; }, 3600);
        CHECK(lost == 0);
    }
}

namespace {

/// Kuerzestmoegliche Zeit bis Boiler 93 Grad und Gruppe fast in Ruhe, mit perfektem Wissen ueber die Strecke:
/// voll heizen, am Deckel halten, loslassen. Sucht den besten Zeitpunkt zum Loslassen.
double bestTimeS(const PlantParams& p, double capC, double groupGoalC) {
    double best = 1e9;
    for (int releaseS = 0; releaseS < 3600; releaseS += 5) {
        Plant plant(p);
        double t = 0;
        for (; t < releaseS || (plant.boilerC > 93 && t < 3600); t += 1) {
            plant.step(1, t < releaseS && plant.boilerC < capC, 0, false, 0);
        }
        if (plant.boilerC >= 92 && plant.groupC >= groupGoalC) {
            best = std::min(best, t);
        }
    }
    return best;
}

double restC(const PlantParams& p, double boilerC) {
    return (p.groupCouplingWK * boilerC + p.groupLossWK * p.ambientC) / (p.groupCouplingWK + p.groupLossWK);
}

struct Start {
    double readyS = 0, peakC = 0, groupC = 0;
};
/// Startet mit bekanntem Waermestand und wartet auf "Bereit".
Start startFrom(double boilerC, double groupC, const PlantParams& p = realSilvia(), bool remembered = true,
                const Settings& s = factorySettings()) {
    Rig r(s, p);
    for (int i = 0; i < 1500; ++i) {
        r.plant.boilerC = boilerC;
        r.plant.groupC = groupC;
        r.plant.step(0.2, 0, 0, false, 0);
    }
    if (remembered) {
        r.machine.recall({float(boilerC), float(groupC)});
    }
    r.boot();
    r.cmd(Command::PowerOn);
    const uint32_t t0 = r.now;
    Start result;
    CHECK(r.runUntil([&] { result.peakC = std::max(result.peakC, r.plant.boilerC); return r.is(State::Ready); }, 3000));
    result.readyS = (r.now - t0) / 1000.0;
    result.groupC = r.plant.groupC;
    CHECK(r.st().fault == Fault::None);
    r.run(60);
    CHECK_LE(watch(r, 900).hi - 93, 0.7);
    CHECK(r.is(State::Ready));
    return result;
}

} // namespace

TEST(coldStartIsCloseToThePhysicalOptimum) {
    const PlantParams p = realSilvia();
    const Start s = startFrom(22, 22);
    const double optimum = bestTimeS(p, kWarmupMaxC, restC(p, 93) - kGroupReadyK);
    // Zum Vergleich: Boiler durchgehend auf 93 Grad.
    Plant plain(p);
    double plainS = 0;
    for (; plain.groupC < s.groupC; plainS += 1) {
        plain.step(1, plain.boilerC < 93, 0, false, 0);
    }
    std::printf("  Kaltstart: bereit nach %.1f min, Optimum %.1f min, ohne Ueberheizen %.1f min\n", s.readyS / 60, optimum / 60,
                plainS / 60);
    CHECK_LE(s.readyS, 1.1 * optimum);
    CHECK_LE(s.readyS, 0.7 * plainS);
    CHECK_LE(std::fabs(s.groupC - restC(p, 93)), 2.5);
}

TEST(overheatingAdaptsToTheRemainingWarmth) {
    double peak = 200, ready = 1e9;
    for (const double group : {40.0, 60.0, 70.0, 75.0, 78.0}) {
        const Start s = startFrom(90, group);
        std::printf("  Gruppe %.0f Grad: Boiler bis %.1f Grad, bereit nach %.0f s\n", group, s.peakC, s.readyS);
        CHECK_LE(s.peakC, peak + 0.5);
        CHECK_LE(s.readyS, ready);
        CHECK_LE(std::fabs(s.groupC - restC(realSilvia(), 93)), 2.5);
        peak = s.peakC;
        ready = s.readyS;
    }
    CHECK_LE(startFrom(91, 80).peakC, 95);          // durchgewaermt: gar nicht
    CHECK_LE(startFrom(91, 80, realSilvia(), false).peakC, 95);   // Gruppe unbekannt: nicht auf Verdacht
}

TEST(warmupToleratesOtherGroups) {
    for (const double heavier : {0.6, 0.8, 1.25}) {
        PlantParams p = realSilvia();
        p.groupJK *= heavier;
        const Start s = startFrom(22, 22, p);
        std::printf("  Gruppe x%.2f: bereit nach %.0f s, Gruppe %+.1f K neben der Ruhelage\n", heavier, s.readyS,
                    s.groupC - restC(p, 93));
        CHECK_LE(std::fabs(s.groupC - restC(p, 93)), 7);
    }
}

TEST(warmupStaysInsideTheSensorRange) {
    Settings s = factorySettings();
    s.sensorOffsetC = 20;
    Rig r(s, realSilvia());
    r.boot();
    r.cmd(Command::PowerOn);
    float raw = 0;
    CHECK(r.runUntil([&] { raw = std::max(raw, r.st().rawC); return r.is(State::Ready); }, 3000));
    CHECK_LE(raw, 124);
}

// Mit ueberheiztem Boiler kaeme Dampf statt Kaffee.
TEST(noShotWithOverheatedBoiler) {
    Rig r(factorySettings(), realSilvia());
    r.boot();
    r.cmd(Command::PowerOn);
    CHECK(r.runUntil([&] { return r.st().tempC > 108; }, 600));
    CHECK(!r.cmd(Command::BackflushStart));
    r.brewSwitch = true;
    r.run(1);
    CHECK(r.is(State::Flushing) && r.out.pump);
    r.run(5);
    r.brewSwitch = false;
    r.run(1);
    CHECK(r.shots == 0);
    CHECK(r.runUntil([&] { return r.is(State::Ready); }, 2400));
    r.brewSwitch = true;
    r.run(10);
    CHECK(r.is(State::Brewing));
}

TEST(tapFlushEndsByItself) {
    Settings s = factorySettings();
    s.hw.brew.toggle = false;
    Rig r(s, realSilvia());
    r.boot();
    r.cmd(Command::PowerOn);
    r.run(500);
    r.brewSwitch = true;
    r.run(0.4);
    r.brewSwitch = false;
    r.run(1);
    CHECK(r.is(State::Flushing));
    r.run(11);
    CHECK(!r.is(State::Flushing) && !r.out.pump);
}

TEST(groupEstimateSurvivesShortHeating) {
    for (const double onS : {30.0, 60.0, 150.0}) {
        Rig r(factorySettings(), realSilvia());
        r.boot();
        r.cmd(Command::PowerOn);
        r.run(onS);
        r.cmd(Command::PowerOff);
        r.run(3 * 3600);
        CHECK_NEAR(r.st().groupC, r.plant.groupC, 2);
    }
}

TEST(unknownGroupBecomesKnown) {
    Rig r(factorySettings(), realSilvia());
    for (int i = 0; i < 1500; ++i) {
        r.plant.boilerC = r.plant.groupC = 80;
        r.plant.step(0.2, 0, 0, false, 0);
    }
    r.boot();
    r.run(5 * 3600);
    r.cmd(Command::PowerOn);
    r.run(10);
    CHECK(r.st().setC > 100);
}

TEST(rinsingDuringWarmupIsMadeUpFor) {
    for (const int at : {500, 620, 680, 740, 800, 1000}) {
        Rig r(factorySettings(), realSilvia());
        r.boot();
        r.cmd(Command::PowerOn);
        r.run(at);
        r.brewSwitch = true;
        r.run(5);
        r.brewSwitch = false;
        int turns = 0;
        bool charging = r.st().setC > 100;
        CHECK(r.runUntil([&] {
            turns += (r.st().setC > 100) != charging;
            charging = r.st().setC > 100;
            return r.is(State::Ready);
        }, 2400));
        std::printf("  5 s gespuelt nach %d s: bereit nach %.0f s, Gruppe %.1f Grad, Wechsel %d\n", at, r.now / 1000.0, r.plant.groupC, turns);
        CHECK_LE(r.now / 1000.0, 1500);
        CHECK_LE(turns, 5);
    }
}

namespace {

/// Einstellungen und Waermestand wie beim Test an der echten Maschine am 28.12.2026.
struct WarmStart : Rig {
    explicit WarmStart(const Settings& s) : Rig(s, realSilvia()) {
        for (int i = 0; i < 1500; ++i) {
            plant.boilerC = 85;
            plant.groupC = 61;
            plant.step(0.2, 0, 0, false, 0);
        }
        machine.recall({85, 61});
        boot();
        cmd(Command::PowerOn);
    }
};

} // namespace

// An der echten Maschine stand nach dem Spuelen eine Minute lang "115 Grad" bei nur 11,5 % Leistung.
TEST(rechargeAfterRinsingHeatsFully) {
    Settings s = factorySettings();
    s.beans[0].tempC = 91;
    for (const int seconds : {3, 6, 10, 20, 30}) {
        for (const int at : {150, 200, 226, 260, 300, 400, 500}) {
            WarmStart r(s);
            r.run(at);
            r.brewSwitch = true;
            r.run(seconds);
            r.brewSwitch = false;
            double weak = 0, eta = 0;
            int turns = 0;
            bool charging = r.st().setC > 100;
            const uint32_t t0 = r.now;
            CHECK(r.runUntil([&] {
                const bool now = r.st().setC > 100;
                turns += now != charging;
                charging = now;
                weak += now && r.st().tempC < 105 && r.out.heaterPct < 50 ? 0.2 : 0;
                if (r.now - t0 == 60000) eta = r.st().etaS;
                return r.is(State::Ready);
            }, 2400));
            const double ready = (r.now - t0) / 1000.0;
            std::printf("  %2d s gespuelt nach %d s: bereit nach %.0f s (Anzeige nach 1 min: %.0f), Gruppe %.1f Grad, schwach %.0f s, Wechsel %d\n",
                        seconds, at, ready, eta + 60, r.plant.groupC, weak, turns);
            CHECK_LE(weak, 3);
            CHECK_LE(turns, 4);
            CHECK(r.st().fault == Fault::None);
        }
    }
}

// Nach langem Spuelen ist der Boiler nicht mehr zu heiss: Der Bruehschalter muss wieder einen Bezug starten.
TEST(brewSwitchWorksAgainAfterLongRinsing) {
    int refused = 0;
    for (const int at : {750, 800, 850}) {
        for (const int seconds : {20, 30, 40, 50}) {
            for (const int wait : {30, 45, 60, 75, 90}) {
                Rig r(factorySettings(), realSilvia());
                r.boot();
                r.cmd(Command::PowerOn);
                r.run(at);
                r.brewSwitch = true;
                r.run(seconds);
                r.brewSwitch = false;
                r.run(wait);
                const bool cool = r.plant.boilerC < 95;
                r.brewSwitch = true;
                r.run(1);
                refused += cool && r.is(State::Flushing);
            }
        }
    }
    std::printf("  Faelschlich gespuelt: %d\n", refused);
    CHECK_LE(refused, 1); // kurz nach dem Nachladen ist der Boiler nur geschaetzt
}

TEST(overheatingCanBeSwitchedOff) {
    Settings s = factorySettings();
    s.overheat = false;
    Rig cold(s, realSilvia());
    cold.boot();
    cold.cmd(Command::PowerOn);
    float set = 0, hi = 0;
    CHECK(cold.runUntil([&] {
        set = std::max(set, cold.st().setC);
        hi = std::max(hi, cold.st().tempC);
        return cold.is(State::Ready);
    }, 3600));
    std::printf("  Ohne Ueberheizen: bereit nach %.1f min, Spitze %.1f Grad\n", cold.now / 60000.0, hi);
    CHECK_LE(set, 93);
    CHECK_LE(hi, 95);

    // Unterwegs ausgeschaltet: Der Vorhalt lernt nichts Falsches daraus.
    for (const int at : {170, 180, 200, 220}) {
        Rig half(factorySettings(), realSilvia());
        half.boot();
        half.cmd(Command::PowerOn);
        half.run(at);
        Settings off = half.machine.settings();
        off.overheat = false;
        half.machine.updateSettings(off);
        half.run(300);
        CHECK(half.machine.settings().coastS == off.coastS);
    }

    // Mitten im Ueberheizen ausgeschaltet: sofort zurueck auf Bruehtemperatur, und wieder ein.
    Rig r(factorySettings(), realSilvia());
    r.boot();
    r.cmd(Command::PowerOn);
    CHECK(r.runUntil([&] { return r.st().tempC > 100; }, 600));
    r.machine.updateSettings(s);
    r.run(1);
    CHECK(r.st().setC == 93);
    CHECK(r.out.heaterPct < 30);
    CHECK_LE(watch(r, 600).lo, 95);
    s.overheat = true;
    r.machine.updateSettings(s);
    r.run(1);
    CHECK(r.st().setC > 100);
    CHECK(r.runUntil([&] { return r.is(State::Ready); }, 2400));
}

TEST(coastIsLearnedAtLowBrewTemperature) {
    Settings s = factorySettings();
    s.beans[0].tempC = 80;
    s.coastS = 20;
    for (unsigned i = 0; i < 6; ++i) {
        Rig r(s, realSilvia(), 0, i + 1);
        r.boot();
        r.cmd(Command::PowerOn);
        r.run(900);
        s = r.machine.settings();
    }
    CHECK(s.coastS > 27);
}

TEST(backflushNeverOverheats) {
    Rig r(factorySettings(), realSilvia());
    r.boot();
    r.cmd(Command::PowerOn);
    r.run(60);
    CHECK(r.cmd(Command::BackflushStart));
    // Endet von selbst, danach darf wieder ueberheizt werden.
    float hi = 0;
    r.runUntil([&] { hi = std::max(hi, r.st().tempC); return !r.is(State::Backflush); }, 900);
    CHECK_LE(hi, 95);
}

TEST(shotsDoNotOverheat) {
    for (const PlantParams& p : plantVariants()) {
        for (double flow : {2.0, 0.3, 0.0}) { // normal, fast verstopft, ganz verstopft
            WarmRig r(alwaysOn(), p);
            r.brewWaterGs = flow;
            r.boot();
            r.cmd(Command::PowerOn);
            r.run(300);
            float hi = 0;
            for (int shot = 0; shot < 3; ++shot) {
                r.brewSwitch = true;
                hi = std::max(hi, watch(r, 28).hi);
                r.brewSwitch = false;
                hi = std::max(hi, watch(r, 60).hi);
            }
            hi = std::max(hi, watch(r, 300).hi);
            CHECK_LE(hi - 93, flow > 1 ? 1.0 : 2.0);
            CHECK(r.st().fault == Fault::None);
        }
    }
}

TEST(integralSurvivesShotAndSteam) {
    WarmRig r(alwaysOn(), plantVariants()[3]);
    r.boot();
    r.cmd(Command::PowerOn);
    r.run(900);
    const float i = r.st().i;
    r.brewSwitch = true;
    r.run(25);
    CHECK_NEAR(r.st().i, i, 0.01);
    r.brewSwitch = false;
    r.run(400);
    r.cmd(Command::SteamOn);
    r.run(200);
    r.cmd(Command::SteamOff);
    CHECK(r.runUntil([&] { return r.is(State::Soaking); }, 2000));
    r.step();
    CHECK_NEAR(r.st().i, i, 2.5);
    const Peak p = watch(r, 600);
    CHECK_LE(93 - p.lo, 1.2);
}

TEST(setpointChange) {
    WarmRig r(alwaysOn());
    r.boot();
    r.cmd(Command::PowerOn);
    r.run(400);
    Settings s = r.machine.settings();
    s.beans[0].tempC = 96;
    r.machine.updateSettings(s);
    CHECK_LE(watch(r, 400).hi, 97);
    CHECK_NEAR(r.st().tempC, 96, 0.3);
    s.beans[0].tempC = 90;
    r.machine.updateSettings(s);
    CHECK(watch(r, 900).lo >= 89.2);
}

TEST(gainChangeIsBumplessInOperation) {
    WarmRig r(alwaysOn());
    r.boot();
    r.cmd(Command::PowerOn);
    r.run(600);
    Settings s = r.machine.settings();
    s.pid = {12, 80, 4};
    s.plant.loss = 0.001f;
    float before = 0;
    r.runUntil([&] { before += r.out.heaterPct / 50; return false; }, 10);
    r.machine.updateSettings(s);
    float after = 0;
    r.runUntil([&] { after += r.out.heaterPct / 50; return false; }, 10);
    CHECK_NEAR(before, after, 3);
    const Peak p = watch(r, 300);
    CHECK_LE(p.hi - p.lo, 0.6);
}

TEST(offsetShiftsBoilerAndNotSteam) {
    Settings s = alwaysOn();
    s.sensorOffsetC = 5;
    WarmRig r(s);
    r.boot();
    r.cmd(Command::PowerOn);
    r.run(600);
    CHECK_NEAR(r.st().tempC, 93, 0.3);
    CHECK_NEAR(r.st().rawC, 98, 0.5);
    r.cmd(Command::SteamOn);
    const Peak p = watch(r, 400);
    CHECK_NEAR(r.st().tempC, 120, 1);
    CHECK_LE(p.hi, 123);
}

TEST(steamOnAllPlants) {
    for (const PlantParams& p : plantVariants()) {
        for (float target : {120.0f, 135.0f}) {
            Settings s = alwaysOn();
            s.steamTempC = target;
            WarmRig r(s, p);
            r.boot();
            r.cmd(Command::PowerOn);
            r.run(120);
            r.cmd(Command::SteamOn);
            const uint32_t t0 = r.now;
            CHECK(r.runUntil([&] { return r.st().tempC > target - 3; }, 300));
            CHECK_LE((r.now - t0) / 1000.0, 180);
            const Peak hold = watch(r, 300);
            CHECK_LE(hold.hi - target, 3);
            r.steamGs = 0.8;
            r.run(60);
            r.steamGs = 0;
            CHECK_LE(watch(r, 300).hi - target, 4);
            CHECK(r.st().fault == Fault::None);
        }
    }
}

TEST_MAIN()
