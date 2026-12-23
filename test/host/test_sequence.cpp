// Schalter, Bezug, Spuelen, Rueckspuelen, Dampf, Standby, Einstellungen.
#include "rig.h"

namespace {

void start(Rig& r) {
    r.boot();
    CHECK(r.cmd(Command::PowerOn));
    r.run(60);
    CHECK(r.is(State::Soaking) || r.is(State::Ready));
}

bool idle(const Rig& r) {
    return !r.out.pump && !r.out.valve;
}

} // namespace

TEST(unconfirmedHardwareNeverDoesAnything) {
    Settings s = testSettings();
    s.hw.confirmed = false;
    s.powerOn = PowerOn::Heat;
    Rig r(s);
    r.boot();
    for (Command c : {Command::PowerOn, Command::SteamOn, Command::BackflushStart, Command::AutotuneStart,
                      Command::ClearFault, Command::Tare}) {
        CHECK(!r.cmd(c));
    }
    r.brewSwitch = r.steamSwitch = true;
    r.run(20);
    CHECK(r.is(State::Unconfigured) && r.out.heaterPct == 0);
    // Bestaetigen wirkt erst nach dem Neustart.
    s.hw.confirmed = true;
    r.machine.updateSettings(s);
    r.run(5);
    CHECK(r.is(State::Unconfigured) && r.machine.settings().hw.confirmed);
}

TEST(powerOnBehaviour) {
    for (int mode = 0; mode < 3; ++mode) {
        for (bool lastOn : {false, true}) {
            for (bool allowed : {false, true}) {
                Settings s = testSettings();
                s.powerOn = static_cast<PowerOn>(mode);
                s.lastOn = lastOn;
                Rig r(s);
                r.boot(allowed);
                const bool expected = allowed && (mode == 1 || (mode == 2 && lastOn));
                CHECK(r.st().on == expected);
            }
        }
    }
}

TEST(powerSwitchPositionDecidesAtBoot) {
    for (int mode = 0; mode < 3; ++mode) {
        for (bool on : {false, true}) {
            Settings s = testSettings();
            s.hw.power = {true, true, false};
            s.powerOn = static_cast<PowerOn>(mode);
            s.lastOn = true;
            WarmRig r(s);
            r.powerSwitch = true; // die Plattform meldet "ein", bis der Schalter entprellt ist
            r.machine.begin(r.now, true);
            r.step();
            r.powerSwitch = on;
            r.run(5);
            CHECK(r.st().on == (on && mode != 0));
            CHECK(on || r.energyPct == 0);
            CHECK(r.machine.settings().lastOn == r.st().on);
            r.powerSwitch = false;
            r.run(1);
            CHECK(!r.st().on);
            CHECK(r.cmd(Command::PowerOn)); // aus dem Web auch bei Schalter "aus"
            r.run(5);
            CHECK(r.st().on);
        }
    }
}

TEST(webPowerOnIgnoresSwitchPositionAtBoot) {
    Settings s = testSettings();
    s.hw.power = {true, true, false};
    s.powerOn = PowerOn::Heat;
    WarmRig r(s);
    r.sensorOk = false;
    r.machine.begin(r.now, true);
    r.step();
    CHECK(r.cmd(Command::PowerOn));
    r.run(3);
    r.sensorOk = true;
    r.run(1);
    CHECK(r.st().on);
}

TEST(powerSwitchCancelsPendingStart) {
    for (bool toggle : {true, false}) {
        Settings s = testSettings();
        s.hw.power = {true, toggle, false};
        WarmRig r(s);
        r.boot();
        r.sensorOk = false;
        // Kippschalter ein und aus, Taster zweimal druecken
        for (int i = 0; i < (toggle ? 2 : 4); ++i) {
            r.powerSwitch = i % 2 == 0;
            r.run(0.6);
        }
        r.sensorOk = true;
        r.run(10);
        CHECK(r.is(State::Standby) && r.energyPct == 0);
        r.powerSwitch = true;
        r.run(1);
        CHECK(r.st().on);
    }
}

TEST(missingTemperatureIsNotANumber) {
    Settings s = testSettings();
    s.hw.confirmed = false; // beim ersten Einrichten gibt es noch keinen Sensorfehler
    WarmRig r(s);
    r.sensorOk = false;
    CHECK(std::isnan(r.st().tempC) && std::isnan(r.st().rawC));
    r.boot();
    CHECK(std::isnan(r.st().tempC) && std::isnan(r.st().rawC));
    r.sensorOk = true;
    r.step();
    CHECK_NEAR(r.st().tempC, 93, 2);
    CHECK_NEAR(r.st().rawC, 93, 2);
    r.sensorOk = false;
    r.run(4.8); // kurze Luecken zeigen den letzten Wert
    CHECK_NEAR(r.st().tempC, 93, 2);
    CHECK_NEAR(r.st().rawC, 93, 2);
    r.run(0.6);
    CHECK(std::isnan(r.st().tempC) && std::isnan(r.st().rawC));
    r.sensorOk = true;
    r.step();
    CHECK_NEAR(r.st().tempC, 93, 2);
}

TEST(targetIsZeroWhileOff) {
    WarmRig r;
    r.boot();
    CHECK(r.st().setC == 0 && r.st().brewSetC == 93);
    r.cmd(Command::PowerOn);
    r.run(1);
    CHECK(r.st().setC == 93);
    r.cmd(Command::SteamOn);
    r.run(1);
    CHECK(r.st().setC == 120);
    r.sensorShift = 80;
    r.run(1);
    CHECK(r.is(State::Fault) && r.st().setC == 0);
}

TEST(doneOnlyWhileTheSwitchIsStillOn) {
    Settings s = testSettings();
    s.beans[0].targetS = 10;
    for (bool toggle : {true, false}) {
        s.hw.brew.toggle = toggle;
        for (bool byHand : {true, false}) {
            WarmRig r(s);
            start(r);
            const auto press = [&] {
                r.brewSwitch = true;
                r.run(0.4);
                r.brewSwitch = toggle;
                r.run(0.4);
            };
            press();
            CHECK(r.is(State::Brewing));
            if (byHand) {
                r.run(6);
                r.brewSwitch = !toggle;
                r.run(0.4);
                r.brewSwitch = false;
            }
            CHECK(r.runUntil([&] { return !r.is(State::Brewing); }, 15));
            const BrewPhase expected = toggle && !byHand ? BrewPhase::Done : BrewPhase::Idle;
            for (int i = 0; i < 100; ++i) {
                CHECK(r.st().phase == expected); // auch waehrend der Nachlauf gewogen wird
                r.step();
            }
            r.cmd(Command::SteamOn);
            r.run(1);
            CHECK(r.is(State::Steam) && r.st().phase == BrewPhase::Idle);
            r.cmd(Command::PowerOff);
            r.run(1);
            CHECK(r.st().phase == BrewPhase::Idle);
        }
    }
}

TEST(lastOnIsOnlyReportedForRestore) {
    Settings s = testSettings();
    Rig plain(s);
    plain.boot();
    plain.cmd(Command::PowerOn);
    plain.run(1);
    CHECK(plain.settingsChanges == 0);
    s.powerOn = PowerOn::Restore;
    Rig r(s);
    r.boot();
    r.cmd(Command::PowerOn);
    r.run(1);
    CHECK(r.settingsChanges == 1 && r.machine.settings().lastOn);
    r.cmd(Command::PowerOff);
    r.run(1);
    CHECK(r.settingsChanges == 2 && !r.machine.settings().lastOn);
}

TEST(switchesOnAtBootDoNothing) {
    WarmRig r;
    r.brewSwitch = r.steamSwitch = r.powerSwitch = true;
    r.boot();
    r.run(30);
    CHECK(r.is(State::Standby) && idle(r) && r.out.heaterPct == 0);
    r.cmd(Command::PowerOn);
    r.run(30);
    CHECK(!r.is(State::Brewing) && !r.is(State::Steam) && idle(r));
    r.brewSwitch = false;
    r.run(2);
    r.brewSwitch = true;
    r.run(1);
    CHECK(r.is(State::Brewing) && r.out.pump);
}

TEST(brewSwitchWakesWithoutPumping) {
    WarmRig r;
    r.boot();
    r.brewSwitch = true;
    r.run(20);
    CHECK(r.st().on && idle(r) && r.starts == 0);
    r.brewSwitch = false;
    r.run(1);
    r.brewSwitch = true;
    r.step();
    CHECK(r.is(State::Brewing) && r.out.pump && r.out.valve);
}

TEST(toggleShotWithPreinfusionAndTimeTarget) {
    Settings s = testSettings();
    s.beans[0].preinfuseS = 3;
    s.beans[0].pauseS = 4;
    s.beans[0].targetS = 20;
    WarmRig r(s);
    start(r);
    r.brewSwitch = true;
    r.run(2);
    CHECK(r.st().phase == BrewPhase::Preinfusion && r.out.pump);
    r.run(3);
    CHECK(r.st().phase == BrewPhase::Pause && !r.out.pump && r.out.valve);
    r.run(3);
    CHECK(r.st().phase == BrewPhase::Extraction && r.out.pump);
    CHECK(r.runUntil([&] { return !r.is(State::Brewing); }, 40));
    CHECK(idle(r));
    CHECK_NEAR(r.st().shotS, 27, 0.21);
    r.run(20);
    CHECK(r.shots == 1 && r.shot.seconds > 26 && r.st().phase == BrewPhase::Done);
    CHECK(r.shot.minC < r.shot.startC && r.shot.setC == 93 && r.shot.grams == 0);
    CHECK(idle(r) && !r.is(State::Brewing)); // Schalter steht noch auf ein
    r.brewSwitch = false;
    r.run(1);
    CHECK(r.st().phase == BrewPhase::Idle);
}

TEST(shortShotIsNotReported) {
    WarmRig r;
    start(r);
    r.brewSwitch = true;
    r.run(4);
    r.brewSwitch = false;
    r.step();
    CHECK(idle(r));
    r.run(20);
    CHECK(r.shots == 0);
}

TEST(brewingIsAllowedWhileCold) {
    Rig r(testSettings());
    r.boot();
    r.cmd(Command::PowerOn);
    r.run(5);
    r.brewSwitch = true;
    r.run(10);
    CHECK(r.is(State::Brewing) && r.out.pump && r.out.heaterPct > 50);
    r.brewSwitch = false;
    r.run(1);
    CHECK(r.is(State::Heating));
}

TEST(hardLimitStopsForgottenSwitch) {
    WarmRig r;
    start(r);
    r.brewSwitch = true;
    r.run(119);
    CHECK(r.is(State::Brewing));
    r.run(2);
    CHECK(!r.is(State::Brewing) && idle(r));
    r.run(60 * 40);
    CHECK(r.is(State::Standby)); // vergessener Schalter haelt die Maschine nicht wach
}

TEST(momentaryButton) {
    Settings s = testSettings();
    s.hw.brew.toggle = false;
    s.beans[0].targetS = 60;
    WarmRig r(s);
    start(r);
    const auto press = [&](double seconds) {
        r.brewSwitch = true;
        r.run(seconds);
        r.brewSwitch = false;
        r.run(0.4);
    };
    press(0.2);
    CHECK(r.is(State::Brewing));
    r.run(10);
    press(0.2);
    CHECK(!r.is(State::Brewing) && idle(r));
    r.run(5);
    r.brewSwitch = true;
    r.run(2);
    CHECK(r.is(State::Flushing) && r.out.pump);
    r.brewSwitch = false;
    r.run(0.4);
    CHECK(!r.is(State::Flushing) && idle(r));
    r.run(20);
    CHECK(r.shots == 1);
}

TEST(powerOffAndFaultStopEveryPhaseAtOnce) {
    for (int phaseS : {2, 5, 10}) {
        for (int how = 0; how < 3; ++how) {
            Settings s = testSettings();
            s.beans[0].preinfuseS = 3;
            s.beans[0].pauseS = 4;
            WarmRig r(s);
            start(r);
            r.brewSwitch = true;
            r.run(phaseS);
            CHECK(r.is(State::Brewing));
            if (how == 0) {
                r.cmd(Command::PowerOff);
                r.step();
            } else if (how == 1) {
                r.sensorShift = 80;
                r.step();
            } else {
                r.sensorOk = false;
                r.run(5.2);
            }
            CHECK(idle(r) && r.out.heaterPct == 0 && !r.st().on);
            // Danach darf nichts von selbst weiterlaufen.
            r.sensorShift = 0;
            r.sensorOk = true;
            r.run(2);
            r.cmd(Command::ClearFault);
            r.cmd(Command::PowerOn);
            r.run(20);
            CHECK(r.st().on && idle(r));
        }
    }
}

TEST(backflushProgram) {
    Settings s = testSettings();
    s.backflushCycles = 3;
    WarmRig r(s);
    r.boot();
    CHECK(!r.cmd(Command::BackflushStart)); // nicht im Standby
    r.cmd(Command::PowerOn);
    r.run(30);
    CHECK(r.cmd(Command::BackflushStart));
    r.run(10);
    CHECK(r.is(State::Backflush) && idle(r) && r.st().backflushCycle == 0);
    r.brewSwitch = true;
    int pulses = 0;
    double pumpS = 0;
    bool last = false;
    while (r.is(State::Backflush) && pumpS < 100) {
        r.step();
        pulses += r.out.pump && !last;
        last = r.out.pump;
        pumpS += r.out.pump ? 0.2 : 0;
    }
    CHECK(pulses == 3);
    CHECK_NEAR(pumpS, 15, 0.7);
    r.run(30);
    CHECK(idle(r) && r.starts == 0 && r.shots == 0);
    CHECK(r.st().on && !r.is(State::Backflush));
}

TEST(backflushAborts) {
    for (double at : {2.0, 8.0}) {
        for (int how = 0; how < 3; ++how) {
            WarmRig r;
            start(r);
            r.cmd(Command::BackflushStart);
            r.run(1);
            r.brewSwitch = true;
            r.run(at);
            CHECK(r.is(State::Backflush));
            if (how == 0) {
                r.brewSwitch = false;
            } else {
                r.cmd(how == 1 ? Command::BackflushStop : Command::PowerOff);
            }
            r.step();
            CHECK(idle(r) && !r.is(State::Backflush));
            r.run(30);
            CHECK(idle(r));
        }
    }
    WarmRig r;
    start(r);
    r.cmd(Command::BackflushStart);
    r.run(301);
    CHECK(!r.is(State::Backflush) && r.st().on);
}

TEST(steamByLastEvent) {
    WarmRig r;
    start(r);
    r.steamSwitch = true;
    r.run(1);
    CHECK(r.is(State::Steam));
    r.cmd(Command::SteamOff); // Schalter steht noch auf ein
    r.run(20);
    CHECK(!r.is(State::Steam));
    CHECK(r.cmd(Command::SteamOn));
    r.run(1);
    CHECK(r.is(State::Steam));
    r.steamSwitch = false; // beendet auch Dampf aus dem Web
    r.run(1);
    CHECK(!r.is(State::Steam));
    r.steamSwitch = true;
    r.run(1);
    CHECK(r.is(State::Steam));
}

TEST(steamThenCooldownThenFlush) {
    WarmRig r;
    start(r);
    r.steamSwitch = true;
    CHECK(r.runUntil([&] { return r.st().ready; }, 200));
    r.run(60);
    CHECK_NEAR(r.st().tempC, 120, 2);
    r.brewSwitch = true; // im Dampf ohne Wirkung, auch nicht spaeter
    r.run(3);
    CHECK(r.is(State::Steam) && idle(r));
    r.steamSwitch = false;
    r.run(3);
    CHECK(r.is(State::Cooldown) && idle(r) && r.out.heaterPct == 0);
    r.brewSwitch = false;
    r.run(1);
    r.brewSwitch = true; // Kuehlspuelen, kein Bezug
    CHECK(r.runUntil([&] { return r.st().tempC < 97; }, 60));
    CHECK(r.is(State::Flushing) && r.out.pump);
    r.brewSwitch = false;
    r.step();
    CHECK(idle(r));
    CHECK(r.runUntil([&] { return r.is(State::Ready); }, 900));
    CHECK(r.shots == 0);
    float peak = 0;
    r.runUntil([&] { peak = std::max(peak, r.st().tempC); return false; }, 300);
    CHECK_LE(peak, 94);
}

TEST(steamSwitchDuringShotWaitsForTheEnd) {
    WarmRig r;
    start(r);
    r.brewSwitch = true;
    r.run(10);
    r.steamSwitch = true;
    r.run(5);
    CHECK(r.is(State::Brewing) && r.out.pump);
    r.brewSwitch = false;
    r.run(0.4);
    CHECK(r.is(State::Steam) && idle(r));
}

TEST(steamHasItsOwnTimeLimit) {
    Settings s = testSettings();
    s.standbyEnabled = false;
    WarmRig r(s);
    start(r);
    r.cmd(Command::SteamOn);
    r.run(19 * 60);
    CHECK(r.is(State::Steam));
    r.run(90);
    CHECK(!r.is(State::Steam) && r.st().on);
}

TEST(steamSwitchWakesFromStandby) {
    WarmRig r;
    r.boot();
    CHECK(!r.cmd(Command::SteamOn));
    r.steamSwitch = true;
    r.run(1);
    CHECK(r.is(State::Steam));
}

TEST(powerSwitch) {
    for (bool toggle : {true, false}) {
        Settings s = testSettings();
        s.hw.power = {true, toggle, false};
        WarmRig r(s);
        r.boot();
        r.powerSwitch = true;
        r.run(1);
        CHECK(r.st().on);
        r.powerSwitch = false;
        r.run(1);
        CHECK(r.st().on == !toggle);
        r.powerSwitch = true;
        r.run(1);
        CHECK(r.st().on == toggle);
    }
}

TEST(standbyTimer) {
    Settings s = testSettings();
    s.standbyMin = 10;
    WarmRig r(s);
    r.boot();
    CHECK(r.st().standbyS == -1);
    r.cmd(Command::PowerOn);
    r.run(9 * 60);
    CHECK_NEAR(r.st().standbyS, 60, 2);
    r.brewSwitch = true;
    r.run(8);
    r.brewSwitch = false;
    r.run(9 * 60);
    CHECK(r.st().on);
    r.run(70);
    CHECK(r.is(State::Standby));
    // Nachtraegliches Einschalten der Automatik schaltet nicht sofort ab.
    s.standbyEnabled = false;
    r.machine.updateSettings(s);
    r.cmd(Command::PowerOn);
    r.run(30 * 60);
    CHECK(r.st().on);
    s.standbyEnabled = true;
    r.machine.updateSettings(s);
    r.run(9 * 60);
    CHECK(r.st().on);
}

TEST(settingsNeverSwitchOn) {
    WarmRig r;
    r.boot();
    Settings s = r.machine.settings();
    s.lastOn = true;
    s.powerOn = PowerOn::Restore;
    s.beans[0].tempC = 96;
    s.pid.kp = 20;
    r.machine.updateSettings(s);
    r.run(10);
    CHECK(r.is(State::Standby) && !r.machine.settings().lastOn);
}

TEST(clockWrapDuringOperation) {
    Settings s = testSettings();
    s.beans[0].targetS = 10;
    s.standbyMin = 5;
    Rig r(s, PlantParams{}, 0xFFFFFFFFu - 5000);
    r.boot();
    r.cmd(Command::PowerOn);
    r.run(6);
    r.brewSwitch = true;
    r.run(9.8);
    CHECK(r.is(State::Brewing));
    r.run(1);
    CHECK(!r.is(State::Brewing) && idle(r));
    CHECK_NEAR(r.st().shotS, 10, 0.3);
    r.run(290);
    CHECK(r.st().on);
    r.run(20);
    CHECK(r.is(State::Standby));

    WarmRig brewing(s);
    brewing.now = 0xFFFFFFFFu - 70000;
    start(brewing);
    brewing.brewSwitch = true;
    brewing.run(9.8);
    CHECK(brewing.is(State::Brewing) && brewing.now < 5000);
    brewing.run(1);
    CHECK(!brewing.is(State::Brewing));
}

TEST_MAIN()
