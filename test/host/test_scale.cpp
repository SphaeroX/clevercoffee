// Bezug nach Gewicht mit simulierter Bluetooth-Waage und ihren ueblichen Stoerungen.
#include "rig.h"

namespace {

Settings scaleSettings(float targetG = 36, float targetS = 0) {
    Settings s = testSettings();
    s.scale.enabled = true;
    s.beans[0].targetG = targetG;
    s.beans[0].targetS = targetS;
    return s;
}

struct ScaleRig : WarmRig {
    explicit ScaleRig(const Settings& s = scaleSettings()) : WarmRig(s) {
        scale.connected = true;
        boot();
        cmd(Command::PowerOn);
        run(60);
    }
    void startShot() {
        scale.newCup();
        brewSwitch = true;
        run(1);
        CHECK(is(State::Brewing) && out.pump);
    }
    /// Wartet auf das Ende durch die Maschine; liefert die Bezugszeit.
    double finish(double maxS = 130) {
        CHECK(runUntil([&] { return !is(State::Brewing); }, maxS));
        CHECK(!out.pump && !out.valve);
        const double seconds = st().shotS;
        run(12);
        brewSwitch = false;
        run(5);
        return seconds;
    }
};

} // namespace

TEST(stopsAtTargetAndLearnsDrip) {
    ScaleRig r;
    for (int i = 0; i < 8; ++i) {
        r.startShot();
        r.finish();
        CHECK_NEAR(r.shot.grams, r.scale.coffeeG, 0.5);
        CHECK(r.shots == i + 1 && r.starts == i + 1 && r.stops == i + 1);
    }
    CHECK_NEAR(r.scale.coffeeG, 36, 0.8);
    CHECK_LE(r.machine.settings().scale.dripG, 3.5);
}

TEST(learnsDripForFastAndSlowShots) {
    for (double flow : {1.0, 3.5}) {
        ScaleRig r;
        r.scale.flowGs = flow;
        for (int i = 0; i < 12; ++i) {
            const float before = r.machine.settings().scale.dripG;
            r.startShot();
            r.finish();
            CHECK_LE(std::fabs(r.machine.settings().scale.dripG - before), 0.501);
        }
        CHECK_NEAR(r.scale.coffeeG, 36, 1);
    }
}

TEST(tareMayBeIgnoredLateOrDisabled) {
    for (double delay : {0.3, 1.5, 4.0}) {
        ScaleRig r;
        r.scale.tareDelayS = delay;
        r.startShot();
        r.finish();
        CHECK_NEAR(r.scale.coffeeG, 36, 2);
    }
    ScaleRig ignored;
    ignored.scale.obeysTare = false;
    ignored.startShot();
    ignored.finish();
    CHECK_NEAR(ignored.scale.coffeeG, 36, 2);
    Settings s = scaleSettings();
    s.scale.autoTare = false;
    ScaleRig off(s);
    off.scale.obeysTare = false;
    off.startShot();
    off.finish();
    CHECK_NEAR(off.scale.coffeeG, 36, 2);
}

TEST(flushIsNotListedAsShot) {
    const auto draw = [](bool scaleOn, double flow, double seconds) {
        ScaleRig r;
        r.scale.connected = scaleOn;
        r.scale.flowGs = flow;
        r.startShot();
        r.run(seconds - 1);
        r.brewSwitch = false;
        r.run(20);
        return r.shots;
    };
    CHECK(draw(true, 0, 10) == 0);  // Wasser laeuft an der Waage vorbei
    CHECK(draw(true, 2, 10) == 1);  // abgebrochener Bezug
    CHECK(draw(true, 0, 28) == 1);  // verstopft
    CHECK(draw(false, 0, 10) == 1); // ohne Waage nicht unterscheidbar
}

TEST(cupMovedDuringShot) {
    for (double at : {0.4, 8.0, 14.0}) {
        for (double change : {-200.0, 150.0, -40.0}) {
            ScaleRig r;
            r.startShot();
            r.run(at);
            r.scale.onPlateG += change;
            const double seconds = r.finish();
            CHECK_NEAR(r.scale.coffeeG, 36, 3.5);
            CHECK_LE(seconds, 30);
            CHECK(at < 2 || r.settingsChanges == 0); // daraus wird nichts gelernt
        }
    }
}

TEST(cupRemovedWhileDripping) {
    ScaleRig r;
    r.startShot();
    CHECK(r.runUntil([&] { return !r.is(State::Brewing); }, 60));
    r.run(1);
    r.scale.onPlateG = 0;
    r.run(15);
    CHECK(r.shots == 1 && r.shot.grams > 30 && r.shot.grams < 40);
    CHECK(r.settingsChanges == 0);
}

TEST(weightWinsOverTimeWhileScaleWorks) {
    ScaleRig r(scaleSettings(36, 10));
    r.startShot();
    CHECK(r.finish() > 18);
    CHECK_NEAR(r.scale.coffeeG, 36, 2);
}

TEST(missingScaleFallsBackToTime) {
    ScaleRig r(scaleSettings(36, 15));
    r.scale.connected = false;
    r.run(2);
    r.startShot();
    CHECK_NEAR(r.finish(), 15, 0.3);
    CHECK(r.shot.grams == 0);
}

TEST(missingScaleWithoutTimeUsesSwitchOrLimit) {
    ScaleRig r;
    r.scale.connected = false;
    r.run(2);
    r.startShot();
    CHECK_NEAR(r.finish(), 120, 0.3);
}

TEST(scaleConnectingMidShotIsNotTrusted) {
    ScaleRig r(scaleSettings(36, 25));
    r.scale.connected = false;
    r.run(2);
    r.startShot();
    r.run(10);
    r.scale.connected = true;
    CHECK_NEAR(r.finish(), 25, 0.3);
}

TEST(connectionLostMidShot) {
    // Mit Zeitziel gilt die Zeit.
    ScaleRig timed(scaleSettings(36, 28));
    timed.startShot();
    timed.run(12);
    timed.scale.connected = false;
    CHECK_NEAR(timed.finish(), 28, 0.3);
    // Ohne Zeitziel wird mit dem letzten Fluss hochgerechnet.
    ScaleRig flow;
    flow.startShot();
    flow.run(14);
    flow.scale.connected = false;
    flow.finish();
    CHECK_NEAR(flow.scale.coffeeG, 36, 3);
    // Vor dem ersten Tropfen ist kein Fluss bekannt: nur Schalter oder 120 s.
    ScaleRig blind;
    blind.startShot();
    blind.run(4);
    blind.scale.connected = false;
    CHECK_NEAR(blind.finish(), 120, 0.3);
}

TEST(shortRadioGapsDoNotMatter) {
    ScaleRig r(scaleSettings(36, 10));
    r.startShot();
    for (int i = 0; i < 4; ++i) {
        r.run(3);
        r.weightOk = false;
        r.run(1.4);
        r.weightOk = true;
    }
    r.finish();
    CHECK_NEAR(r.scale.coffeeG, 36, 2);
}

TEST(reconnectMidShotContinuesByWeight) {
    ScaleRig r;
    r.startShot();
    r.run(12);
    r.scale.connected = false;
    r.run(4);
    r.scale.connected = true;
    r.finish();
    CHECK_NEAR(r.scale.coffeeG, 36, 3);
}

TEST(disabledScaleIsIgnored) {
    Settings s = scaleSettings(36, 12);
    s.scale.enabled = false;
    ScaleRig r(s);
    r.startShot();
    CHECK_NEAR(r.finish(), 12, 0.3);
    CHECK(r.starts == 0 && r.stops == 0 && !r.st().scaleConnected);
    CHECK(!r.cmd(Command::Tare));
}

TEST(tareCommand) {
    ScaleRig r;
    r.run(1);
    CHECK_NEAR(r.st().weightG, 200, 1);
    CHECK(r.cmd(Command::Tare));
    r.step();
    CHECK(r.out.scale == ScaleAction::Tare);
    r.step();
    CHECK(r.out.scale == ScaleAction::None);
    r.run(3);
    CHECK_NEAR(r.st().weightG, 0, 0.5);
    r.scale.connected = false;
    r.step();
    CHECK(!r.cmd(Command::Tare));
}

TEST(flowIsPlausible) {
    ScaleRig r;
    r.startShot();
    r.run(15);
    CHECK_NEAR(r.st().flowGs, 2, 0.4);
    CHECK_NEAR(r.st().shotG, r.scale.coffeeG - 0.8, 0.8);
}

TEST_MAIN()
