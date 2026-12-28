// Autotune an allen Streckenvarianten, Abbrueche und Fehlerfaelle.
#include "rig.h"

#include "core/autotune.h"
#include "core/estimator.h"

namespace {

struct TuneRig : WarmRig {
    explicit TuneRig(const PlantParams& p = {}) : WarmRig(settings(), p) {
        boot();
        cmd(Command::PowerOn);
        run(400);
    }
    static Settings settings() {
        Settings s = testSettings();
        s.standbyEnabled = false;
        return s;
    }
    void tuneToEnd() {
        CHECK(cmd(Command::AutotuneStart));
        CHECK(runUntil([&] { return !is(State::Autotune); }, 2500));
    }
    bool unchanged() const {
        const Settings& s = machine.settings();
        const Settings def = settings();
        return s.pid.kp == def.pid.kp && s.pid.ti == def.pid.ti && s.pid.td == def.pid.td && !s.plant.valid &&
               s.plant.gain == def.plant.gain && settingsChanges == 0;
    }
    int error() const { return st().tuneError; }
};

std::vector<PlantParams> allPlants() {
    std::vector<PlantParams> list = plantVariants();
    list.push_back(realSilvia());
    return list;
}

} // namespace

TEST(findsTheTrueGainOnAllPlants) {
    std::printf("  %-24s %9s %9s %7s %7s %6s %5s %5s\n", "Strecke", "Gain", "wahr", "Totzeit", "wahr", "Kp", "Ti", "Td");
    for (const PlantParams& p : allPlants()) {
        TuneRig r(p);
        r.tuneToEnd();
        const Settings& s = r.machine.settings();
        std::printf("  %-24s %9.5f %9.5f %7.1f %7.1f %6.1f %5.0f %5.1f\n", p.name.c_str(), s.plant.gain, p.gain(),
                    s.plant.delay, p.lagS + p.deadS, s.pid.kp, s.pid.ti, s.pid.td);
        CHECK(r.error() == 0 && s.plant.valid && r.settingsChanges == 1);
        CHECK_LE(std::fabs(s.plant.gain / p.gain() - 1), 0.2);
        CHECK_LE(std::fabs(s.plant.delay / (p.lagS + p.deadS) - 1), 0.25);
        // Mit den neuen Werten stabil, auch nach einem Bezug.
        CHECK(r.runUntil([&] { return r.is(State::Ready); }, 600));
        r.brewSwitch = true;
        r.run(28);
        r.brewSwitch = false;
        r.run(30 * (p.lagS + p.deadS)); // ein traeger Sensor braucht laenger
        float lo = 1000, hi = 0;
        r.runUntil([&] { lo = std::min(lo, r.st().tempC); hi = std::max(hi, r.st().tempC); return false; }, 900);
        CHECK_LE(hi - 93, 0.3);
        CHECK_LE(93 - lo, 0.3);
    }
}

TEST(tunedLoopToleratesPlantDrift) {
    // Werte der Nennstrecke an allen anderen Strecken: darf nicht schwingen.
    TuneRig nominal;
    nominal.tuneToEnd();
    const Settings tuned = nominal.machine.settings();
    for (const PlantParams& p : plantVariants()) {
        WarmRig r(tuned, p);
        r.boot();
        r.cmd(Command::PowerOn);
        r.run(1200);
        float lo = 1000, hi = 0;
        r.runUntil([&] { lo = std::min(lo, r.st().tempC); hi = std::max(hi, r.st().tempC); return false; }, 900);
        CHECK_LE(hi - lo, 0.6);
    }
}

TEST(tuneOnTheRealMachineIsNeitherLazyNorNervous) {
    TuneRig tuned(realSilvia());
    tuned.tuneToEnd();
    Settings s = factorySettings();
    const PidGains standard = s.pid;
    s.pid = tuned.machine.settings().pid;
    s.plant = tuned.machine.settings().plant;
    CHECK_LE(std::fabs(s.pid.kp / standard.kp - 1), 0.25);
    CHECK_LE(std::fabs(s.pid.ti / standard.ti - 1), 0.25);
    // Auch wenn sich die Maschine aendert, schwingt nichts.
    for (int drift = 0; drift < 5; ++drift) {
        PlantParams p = realSilvia();
        p.boilerJK *= drift == 1 ? 0.75 : drift == 2 ? 1.25 : 1;
        p.lagS *= drift == 3 ? 1.25 : 1;
        p.deadS *= drift == 3 ? 1.25 : 1;
        p.groupJK *= drift == 4 ? 0.6 : 1;
        WarmRig r(s, p);
        r.boot();
        r.cmd(Command::PowerOn);
        r.run(1200);
        r.brewSwitch = true;
        r.run(28);
        r.brewSwitch = false;
        r.run(150);
        float lo = 1000, hi = 0;
        r.runUntil([&] { lo = std::min(lo, r.st().tempC); hi = std::max(hi, r.st().tempC); return false; }, 900);
        std::printf("  Abweichung %d: %.2f bis %.2f Grad\n", drift, lo, hi);
        CHECK_LE(hi - 93, 0.6);
        CHECK_LE(93 - lo, 0.6);
    }
}

TEST(refusedWhenColdOrOff) {
    Rig r(TuneRig::settings());
    r.boot();
    CHECK(!r.cmd(Command::AutotuneStart));
    r.cmd(Command::PowerOn);
    r.run(30);
    CHECK(!r.cmd(Command::AutotuneStart));
    r.run(400);
    CHECK(!r.cmd(Command::AutotuneStart)); // Gruppe noch kalt
}

TEST(warmRestartStartsAtOnceAndFitsIntoAutoOff) {
    // Ablauf aus dem Webinterface: durchwaermen, aus- und einschalten, sofort starten.
    for (const PlantParams& p : allPlants()) {
        Rig r(TuneRig::settings(), p);
        r.plant.boilerC = 92;
        r.plant.groupC = 84;
        for (int i = 0; i < 300; ++i) {
            r.plant.step(0.2, 0.1, 0, false, 0);
        }
        r.boot();
        CHECK(!r.cmd(Command::AutotuneStart)); // im Standby nie
        r.cmd(Command::PowerOn);
        CHECK(r.runUntil([&] { return r.cmd(Command::AutotuneStart); }, 60));
        CHECK(r.runUntil([&] { return !r.is(State::Autotune); }, 2500));
        CHECK(r.st().tuneError == 0 && r.machine.settings().plant.valid);
        CHECK_LE(r.now / 1000.0, 28 * 60);
        CHECK_LE(std::fabs(r.machine.settings().plant.gain / p.gain() - 1), 0.2);
    }
}

TEST(warmStartEndsWhenBoilerCoolsDown) {
    WarmRig r(TuneRig::settings());
    r.boot();
    r.run(2400); // im Standby ausgekuehlt
    CHECK_LE(r.st().tempC, 82);
    r.cmd(Command::PowerOn);
    CHECK(r.runUntil([&] { return r.is(State::Soaking); }, 300));
    r.run(5);
    CHECK(!r.cmd(Command::AutotuneStart) || r.st().groupC >= 83);
}

TEST(abortsKeepOldValues) {
    for (int how = 0; how < 5; ++how) {
        TuneRig r;
        CHECK(r.cmd(Command::AutotuneStart));
        r.run(200);
        CHECK(r.is(State::Autotune) && r.st().tuneCycles == Autotune::kCycles);
        if (how == 0) {
            r.brewSwitch = true;
        } else if (how == 1) {
            r.steamSwitch = true;
        } else if (how == 2) {
            r.sensorShift = 80;
        } else {
            CHECK(r.cmd(how == 3 ? Command::AutotuneStop : Command::PowerOff));
        }
        r.run(1);
        CHECK(!r.is(State::Autotune) && r.error() == 5 && r.unchanged());
        CHECK(how != 0 || r.is(State::Brewing));
        CHECK(how != 1 || r.is(State::Steam));
        CHECK(how != 2 || r.is(State::Fault));
    }
}

TEST(hotWaterDrawIsADisturbance) {
    TuneRig r;
    CHECK(r.cmd(Command::AutotuneStart));
    r.run(200);
    r.hotWaterGs = 7;
    r.run(30);
    r.hotWaterGs = 0;
    CHECK(r.error() == 2 && r.unchanged() && r.st().on);
}

TEST(deadHeaterEndsWithoutNewValues) {
    TuneRig r;
    CHECK(r.cmd(Command::AutotuneStart));
    r.run(100);
    r.heaterDead = true;
    CHECK(r.runUntil([&] { return !r.is(State::Autotune); }, 1000));
    CHECK(r.error() != 0 && r.unchanged());
}

TEST(changingPlantIsInconsistent) {
    TuneRig r;
    CHECK(r.cmd(Command::AutotuneStart));
    CHECK(r.runUntil([&] { return r.st().tuneCycle == Autotune::kCycles; }, 2000));
    r.plant.p.heaterW = 1800;
    CHECK(r.runUntil([&] { return !r.is(State::Autotune); }, 2000));
    CHECK(r.error() == 3 && r.unchanged());
}

TEST(implausiblePlantIsRejected) {
    PlantParams p;
    p.heaterW = 5500; // Verstaerkung weit ausserhalb jeder Silvia
    Autotune tune;
    Plant plant(p);
    plant.boilerC = 93;
    plant.groupC = 85;
    for (int i = 0; i < 300; ++i) {
        plant.step(0.2, 0.02, 0, false, 0);
    }
    TempEstimator est;
    est.update(plant.read(), 0.2f);
    tune.start(est.temp(), est.temp(), PlantModel{});
    for (int i = 0; tune.running() && i < 20000; ++i) {
        est.update(plant.read(), 0.2f);
        plant.step(0.2, tune.step(est.temp(), est.slope(), 0.2f) / 100, 0, false, 0);
    }
    CHECK(!tune.running() && tune.error() != TuneError::None);
}

TEST_MAIN()
