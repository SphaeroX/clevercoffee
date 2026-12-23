// Jeder Fehler muss erkannt werden, und keiner darf im normalen Betrieb ausloesen.
#include "rig.h"

#include "core/guard.h"

namespace {

Settings alwaysOn() {
    Settings s = testSettings();
    s.standbyEnabled = false;
    return s;
}

bool faultWithin(Rig& r, Fault f, double seconds) {
    r.runUntil([&] { return r.is(State::Fault); }, seconds);
    return r.st().fault == f && r.out.heaterPct == 0 && !r.out.pump;
}

} // namespace

TEST(sensorDropout) {
    WarmRig r(alwaysOn());
    r.boot();
    r.cmd(Command::PowerOn);
    r.run(60);
    r.sensorOk = false;
    r.step();
    CHECK(r.out.heaterPct == 0 && r.st().fault == Fault::None);
    r.run(4);
    CHECK(r.st().fault == Fault::None);
    r.sensorOk = true;
    r.run(30);
    CHECK(r.st().fault == Fault::None && r.st().on);
    r.sensorOk = false;
    CHECK(faultWithin(r, Fault::Sensor, 5.3));
    CHECK(!r.cmd(Command::ClearFault) && !r.cmd(Command::PowerOn));
    r.sensorOk = true;
    r.run(10);
    CHECK(r.is(State::Fault)); // kein Selbstquittieren
    CHECK(r.cmd(Command::ClearFault));
    r.run(5);
    CHECK(r.is(State::Standby));
}

TEST(noSensorAtBootNeverHeats) {
    Settings s = alwaysOn();
    s.powerOn = PowerOn::Heat;
    Rig r(s);
    r.sensorOk = false;
    r.boot();
    CHECK(faultWithin(r, Fault::Sensor, 5));
    CHECK(r.energyPct == 0);
}

TEST(lateSensorAtBootStillStarts) {
    Settings s = alwaysOn();
    s.powerOn = PowerOn::Heat;
    Rig r(s);
    r.sensorOk = false;
    r.boot();
    r.sensorOk = true;
    r.run(1);
    CHECK(r.is(State::Heating));
}

TEST(overTempUsesRawValueAndLatches) {
    Settings s = alwaysOn();
    s.sensorOffsetC = 20;
    WarmRig r(s);
    r.boot();
    for (bool on : {false, true}) {
        r.sensorShift = 0;
        r.run(10);
        r.cmd(on ? Command::PowerOn : Command::PowerOff);
        r.run(1);
        r.sensorShift = float(146.5 - r.plant.boilerC);
        CHECK(faultWithin(r, Fault::OverTemp, 0.6));
        CHECK(!r.cmd(Command::ClearFault));
        r.sensorShift = 0;
        r.run(1);
        CHECK(r.is(State::Fault) && r.cmd(Command::ClearFault));
    }
}

TEST(deadHeaterIsFoundEverywhere) {
    double worst[3] = {};
    for (const PlantParams& p : plantVariants()) {
        for (int where = 0; where < 3; ++where) {
            Rig cold(alwaysOn(), p);
            WarmRig hot(alwaysOn(), p);
            Rig& r = where == 0 ? cold : hot;
            r.boot();
            r.cmd(Command::PowerOn);
            r.run(where == 0 ? 0 : 300);
            if (where == 2) {
                r.cmd(Command::SteamOn);
                r.run(200);
            }
            r.heaterDead = true;
            const uint32_t t0 = r.now;
            CHECK(faultWithin(r, Fault::NoHeat, 900));
            worst[where] = std::max(worst[where], (r.now - t0) / 1000.0);
        }
    }
    std::printf("  tote Heizung erkannt nach hoechstens: kalt %.0f s, beim Halten %.0f s, im Dampf %.0f s\n", worst[0],
                worst[1], worst[2]);
    CHECK_LE(worst[0], 120);
}

TEST(sensorOffTheBoilerIsFound) {
    Rig r(alwaysOn());
    r.boot();
    r.cmd(Command::PowerOn);
    r.sensorFrozen = true;
    CHECK(faultWithin(r, Fault::NoHeat, 120));
}

TEST(sensorSlippingOffAHotBoilerIsFound) {
    // Der Messwert faellt steil wie bei einer Wasserentnahme, waehrend der Regler voll heizt.
    WarmRig r(alwaysOn());
    r.boot();
    r.cmd(Command::PowerOn);
    r.run(120);
    r.sensorFrozen = true;
    r.frozenC = r.st().rawC;
    int steps = 0;
    while (r.st().fault == Fault::None && steps < 2000) {
        r.frozenC += (30 - r.frozenC) * 0.2f / 60;
        r.step();
        ++steps;
    }
    CHECK(r.st().fault == Fault::NoHeat);
    CHECK_LE(steps * 0.2, 280);
}

TEST(weldedSsrIsFoundEverywhere) {
    double hottest = 0;
    for (const PlantParams& p : plantVariants()) {
        for (int where = 0; where < 3; ++where) {
            Rig cold(alwaysOn(), p);
            WarmRig hot(alwaysOn(), p);
            Rig& r = where == 0 ? cold : hot;
            r.boot();
            if (where == 2) {
                r.cmd(Command::PowerOn);
                r.run(300);
            }
            r.heaterStuck = true;
            CHECK(faultWithin(r, Fault::HeaterStuck, 200));
            hottest = std::max(hottest, r.plant.boilerC);
        }
    }
    std::printf("  klebendes SSR: hoechste Boilertemperatur bei Meldung %.0f degC\n", hottest);
}

TEST(stuckHeaterCannotBeClearedWhileItHeats) {
    Rig r(alwaysOn());
    r.plant.boilerC = 40;
    r.boot();
    r.run(60);
    r.heaterStuck = true;
    CHECK(faultWithin(r, Fault::HeaterStuck, 60));
    CHECK(r.st().rawC < 80); // weit unter der Grenze fuer Uebertemperatur
    for (double gapS : {2.2, 4.0}) { // nach einer Luecke ist die Steigung zuerst unbekannt
        r.sensorOk = false;
        r.run(gapS);
        r.sensorOk = true;
        for (int i = 0; i < 100; ++i) {
            r.step();
            CHECK(!r.cmd(Command::ClearFault));
        }
    }
    while (r.plant.boilerC < 125) {
        r.step();
        CHECK(!r.cmd(Command::ClearFault));
    }
    r.run(40);
    r.heaterStuck = false; // Heizung getrennt, der Boiler ist noch zu heiss
    r.run(60);
    CHECK(r.st().rawC > kOverTempClearC && !r.cmd(Command::ClearFault));
    CHECK(r.runUntil([&] { return r.st().rawC < kOverTempClearC - 1; }, 3000));
    CHECK(r.cmd(Command::ClearFault));
    r.run(300);
    CHECK(r.is(State::Standby));
}

TEST(residualHeatIsNoStuckHeater) {
    // Traeger Sensor: der Messwert steigt nach dem Abschalten noch deutlich mehr als 5 K weiter.
    PlantParams p;
    p.boilerJK *= 0.75;
    p.lagS = 16;
    p.deadS = 6.4;
    Rig r(alwaysOn(), p);
    r.boot();
    r.cmd(Command::PowerOn);
    r.run(70);
    r.cmd(Command::PowerOff);
    r.run(1);
    const float atOff = r.st().rawC;
    float peak = 0;
    r.runUntil([&] { peak = std::max(peak, r.st().rawC); return false; }, 300);
    CHECK(peak > atOff + 8);
    CHECK(r.is(State::Standby));

    // Dasselbe ohne Strecke, naeher an der Grenze: 18 K Nachlauf mit 20 s Zeitkonstante.
    Guard g;
    for (float t = 0; t < 300; t += 0.2f) {
        const float rest = 18 * std::exp(-t / 20);
        CHECK(g.update({true, 80 - rest, rest / 20, 0, false, false, 0.2f}) == Fault::None);
    }
}

TEST(longSteamingIsNoFault) {
    // Der Dampf nimmt so viel mit, wie die Heizung liefert; danach gilt wieder die kurze Grenze.
    for (double perK : {0.02, 0.04, 0.08}) {
        for (int seconds : {180, 240, 300}) {
            WarmRig r(alwaysOn());
            r.boot();
            r.cmd(Command::PowerOn);
            r.run(60);
            r.cmd(Command::SteamOn);
            r.run(120);
            r.runUntil([&] { r.steamGs = std::max(0.0, perK * (r.plant.boilerC - 99)); return false; }, seconds);
            r.steamGs = 0;
            CHECK(r.is(State::Steam));
            r.cmd(Command::SteamOff);
            r.run(600);
            CHECK(r.st().fault == Fault::None);
        }
    }
}

TEST(longHotWaterDrawIsNoFault) {
    for (double flow : {4.0, 5.0, 6.0, 8.0}) {
        WarmRig r(alwaysOn());
        r.boot();
        r.cmd(Command::PowerOn);
        r.run(120);
        r.hotWaterGs = flow;
        r.run(120);
        r.hotWaterGs = 0;
        r.run(900);
        CHECK(r.st().fault == Fault::None);
        CHECK_NEAR(r.st().tempC, 93, 0.5);
    }
}

TEST(deadHeaterIsFoundAfterADraw) {
    double worst[3] = {};
    for (const PlantParams& p : plantVariants()) {
        for (int what = 0; what < 3; ++what) {
            WarmRig r(alwaysOn(), p);
            r.boot();
            r.cmd(Command::PowerOn);
            r.run(120);
            if (what == 2) {
                r.cmd(Command::SteamOn);
                r.run(150);
            }
            r.heaterDead = true;
            (what == 0 ? r.hotWaterGs : what == 1 ? r.brewWaterGs : r.steamGs) = what == 2 ? 0.8 : 4;
            r.brewSwitch = what == 1;
            r.run(30);
            r.hotWaterGs = r.steamGs = 0;
            r.brewSwitch = false;
            if (what == 2) {
                r.cmd(Command::SteamOff);
            }
            const uint32_t t0 = r.now;
            CHECK(faultWithin(r, Fault::NoHeat, 1200));
            worst[what] = std::max(worst[what], (r.now - t0) / 1000.0);
        }
    }
    std::printf("  tote Heizung nach Entnahme erkannt nach hoechstens: Hahn %.0f s, Bezug %.0f s, Dampf %.0f s\n",
                worst[0], worst[1], worst[2]);
    CHECK_LE(worst[0], 300);
    CHECK_LE(worst[1], 300);
    // Nach dem Dampf wird erst wieder geheizt, wenn der Boiler auf Bruehtemperatur gefallen ist.
}

TEST(hotWaterDrawIsNoFault) {
    for (const PlantParams& p : plantVariants()) {
        for (double flow : {2.0, 3.0, 4.0, 6.0, 9.0}) {
            WarmRig r(alwaysOn(), p);
            r.boot();
            r.cmd(Command::PowerOn);
            r.run(120);
            for (int i = 0; i < 3; ++i) {
                r.hotWaterGs = flow;
                r.run(45);
                r.hotWaterGs = 0;
                r.run(30);
            }
            r.run(600);
            CHECK(r.st().fault == Fault::None);
            CHECK_NEAR(r.st().tempC, 93, 0.5);
        }
    }
}

TEST(brewingFlushingAndSteamingIsNoFault) {
    for (const PlantParams& p : plantVariants()) {
        WarmRig r(alwaysOn(), p);
        r.boot();
        r.cmd(Command::PowerOn);
        r.run(60);
        for (int i = 0; i < 6; ++i) {
            r.brewSwitch = true;
            r.run(30);
            r.brewSwitch = false;
            r.run(15);
        }
        for (double steam : {0.3, 0.5, 1.2}) {
            r.cmd(Command::SteamOn);
            r.run(120);
            r.steamGs = steam;
            r.run(90);
            r.steamGs = 0;
            r.run(60);
        }
        r.cmd(Command::SteamOff);
        r.run(900);
        CHECK(r.st().fault == Fault::None);
    }
}

TEST(switchingOffIsNoFault) {
    for (const PlantParams& p : plantVariants()) {
        for (int heatS : {20, 60, 140}) {
            Rig r(alwaysOn(), p);
            r.boot();
            r.cmd(Command::PowerOn);
            r.run(heatS); // mitten im Aufheizen aus: Nachlauf ist kein klebendes SSR
            r.cmd(Command::PowerOff);
            r.run(900);
            CHECK(r.is(State::Standby));
        }
    }
}

TEST(heatTimeout) {
    Guard g;
    Fault f = Fault::None;
    double t = 0;
    for (; f == Fault::None && t < 2000; t += 0.2) {
        f = g.update({true, 60, 0.15f, int(t) % 30 == 0 ? 80.0f : 100.0f, false, false, 0.2f});
    }
    CHECK(f == Fault::HeatTimeout);
    CHECK(t > 899 && t < 1000); // einzelne Schritte unter Volllast setzen nicht zurueck
}

TEST_MAIN()
