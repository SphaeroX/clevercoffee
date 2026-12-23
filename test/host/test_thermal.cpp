// Geschlossener Regelkreis an neun Streckenvarianten.
#include "rig.h"

#include "core/heatup.h"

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
            last = watch(r, 900).hi - 93;
            first = i == 0 ? last : first;
            CHECK_LE(std::fabs(r.machine.settings().coastS - s.coastS), 2.01);
            s = r.machine.settings();
            if (i == 5) {
                CHECK(r.runUntil([&] { return r.is(State::Ready); }, 900));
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
    const float peak = watch(cold, 900).hi - 93;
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
        warm.plant.groupC = 82;
        warm.plant.step(0.2, 0, 0, false, 0);
    }
    warm.boot();
    warm.cmd(Command::PowerOn);
    CHECK_LE(watch(warm, 900).hi - 93, 1.5);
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
        CHECK(r.st().groupC >= 87.9 && r.st().etaS == 0);
        int lost = 0;
        r.runUntil([&] { lost += !r.st().ready; return false; }, 3600);
        CHECK(lost == 0);
    }
}

TEST(warmupBoostShortensSoaking) {
    double readyAt[2];
    for (int i = 0; i < 2; ++i) {
        Settings s = alwaysOn();
        s.warmupBoostC = i ? 5 : 0;
        Rig r(s);
        r.boot();
        CHECK(r.heatToReady());
        readyAt[i] = r.now / 1000.0;
        const Peak p = watch(r, 900);
        CHECK_LE(p.hi - 93, 1.0);
        CHECK_LE(93 - p.lo, 1.0);
    }
    std::printf("  bereit nach %.0f s, mit 5 K Zuschlag nach %.0f s\n", readyAt[0], readyAt[1]);
    CHECK_LE(readyAt[1], readyAt[0] - 60);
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
