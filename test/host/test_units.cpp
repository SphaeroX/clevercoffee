// Einzelteile: Wertegrenzen, Bohnen, PID, Schaetzer, Schalter, Ablaufzeiten.
#include "check.h"

#include "core/autotune.h"
#include "core/brew.h"
#include "core/estimator.h"
#include "core/group.h"
#include "core/pid.h"
#include "core/switch_input.h"

#include <cstring>
#include <limits>

using namespace silvia;

namespace {
constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
constexpr float kInf = std::numeric_limits<float>::infinity();
} // namespace

TEST(defaultsAreValid) {
    Settings s;
    CHECK(!sanitize(s));
}

TEST(sanitizeRepairsEveryNumber) {
    for (float bad : {kNan, kInf, -kInf, -1.0f, 1e9f}) {
        Settings s;
        float* fields[] = {&s.pid.kp,       &s.pid.ti,       &s.pid.td,       &s.plant.gain,     &s.plant.delay,
                           &s.plant.loss,   &s.plant.ambient, &s.sensorOffsetC, &s.steamTempC,     &s.brewBoostPct,
                           &s.coastS,       &s.readyBandK,   &s.standbyMin,     &s.scale.lagS,
                           &s.grinder.step, &s.beans[0].doseG, &s.beans[0].goalS, &s.beans[0].grind,
                           &s.backflushFillS, &s.backflushFlushS, &s.beans[0].tempC, &s.beans[0].preinfuseS,
                           &s.beans[0].pauseS, &s.beans[0].targetS, &s.beans[0].targetG};
        for (float* f : fields) {
            *f = bad;
        }
        CHECK(sanitize(s));
        for (float* f : fields) {
            CHECK(std::isfinite(*f) && *f >= 0 && *f <= 1000);
        }
        CHECK(s.steamTempC >= 110 && s.steamTempC <= 135);
        CHECK(beanTemp(s.beans[0]) >= 80 && beanTemp(s.beans[0]) <= 105);
        CHECK(!sanitize(s));
    }
}

TEST(sanitizeRepairsEnumsIndicesAndText) {
    Settings s;
    s.beanCount = 0;
    s.activeBean = 7;
    s.lamp = static_cast<LampMode>(9);
    s.powerOn = static_cast<PowerOn>(9);
    s.beans[2].roast = static_cast<Roast>(77);
    std::memset(s.beans[1].name, 'x', sizeof(s.beans[1].name));
    s.hw.confirmed = true;
    s.hw.sensor = static_cast<SensorType>(5);
    CHECK(sanitize(s));
    CHECK(s.beanCount == 1 && s.activeBean == 0);
    CHECK(s.lamp == LampMode::Continuous && s.powerOn == PowerOn::Standby);
    CHECK(s.beans[2].roast == Roast::Medium);
    CHECK(std::strlen(s.beans[1].name) == sizeof(s.beans[1].name) - 1);
    CHECK(!s.hw.confirmed);
    Settings pOnly;
    pOnly.pid.ti = 0;
    CHECK(!sanitize(pOnly) && pOnly.pid.ti == 0);
}

TEST(beanTemperatures) {
    CHECK(recommendedTemp(Species::Arabica, Roast::Medium) == 93);
    for (Species sp : {Species::Arabica, Species::Robusta, Species::Blend}) {
        CHECK(recommendedTemp(sp, Roast::Light) > recommendedTemp(sp, Roast::Medium));
        CHECK(recommendedTemp(sp, Roast::Medium) > recommendedTemp(sp, Roast::Dark));
    }
    CHECK(recommendedTemp(Species::Robusta, Roast::Medium) < recommendedTemp(Species::Arabica, Roast::Medium));
    Bean own;
    own.tempC = 96.5f;
    CHECK(beanTemp(own) == 96.5f);
}

TEST(pidGainAndModelChangesAreBumpless) {
    Pid pid({6.2f, 52, 11.5f});
    pid.reset(93, 0);
    float out = 0;
    for (int i = 0; i < 200; ++i) {
        out = pid.step(93, 92.2f, 0.01f, 9, 0.2f, true);
    }
    pid.setGains({14, 60, 3});
    CHECK_NEAR(pid.step(93, 92.2f, 0.01f, 9, 0.2f, true), out, 0.3);
}

TEST(pidAntiWindupReleasesQuickly) {
    Pid pid({6.2f, 52, 11.5f});
    pid.reset(93, 0);
    for (int i = 0; i < 5 * 600; ++i) {
        CHECK(pid.step(93, 60, 0, 9, 0.2f, true) == 100);
    }
    CHECK_LE(pid.step(93, 93, 0, 9, 0.2f, true), 100);
    int steps = 0;
    while (pid.step(93, 94, 0, 9, 0.2f, true) > 9 && steps < 5000) {
        ++steps;
    }
    CHECK_LE(steps * 0.2, 60);
    for (int i = 0; i < 5 * 600; ++i) {
        pid.step(93, 120, 0, 9, 0.2f, true);
    }
    CHECK(pid.terms().i >= -60);
}

TEST(pidFrozenIntegral) {
    Pid pid({6.2f, 52, 11.5f});
    pid.reset(93, 4);
    for (int i = 0; i < 200; ++i) {
        pid.step(93, 88, -0.1f, 9, 0.2f, false);
    }
    CHECK(pid.terms().i == 4);
}

TEST(estimatorFollowsRampWithoutLag) {
    TempEstimator e;
    float t = 20;
    for (int i = 0; i < 500; ++i) {
        t += 0.45f * 0.2f;
        e.update(std::round(t * 10) / 10, 0.2f);
    }
    CHECK_NEAR(e.temp(), t, 0.1);
    CHECK_NEAR(e.slope(), 0.45, 0.02);
}

TEST(holdPowerCoversLossAndColdGroup) {
    const PlantModel plant{false, 0.0045f, 8, 0.0005f, 22};
    CHECK_NEAR(holdPower(plant, 93, 0), 7.9, 0.1);
    CHECK(holdPower(plant, 93, 60) > 15);
    CHECK(holdPower(plant, 10, 0) == 0);
}

TEST(switchNeedsStableOffAfterBoot) {
    SwitchInput on;
    for (int i = 0; i < 50; ++i) {
        CHECK(on.update(true) == Edge::None);
    }
    CHECK(on.update(false) == Edge::None);
    CHECK(on.update(true) == Edge::None); // nur ein Prellen
    for (int i = 0; i < 5; ++i) {
        CHECK(on.update(false) == Edge::None);
    }
    CHECK(on.update(true) == Edge::Pressed);
    CHECK(on.update(true) == Edge::None);
    CHECK(on.update(false) == Edge::Released);
}

TEST(switchThatMayStartOn) {
    SwitchInput power(true);
    for (int i = 0; i < 4; ++i) {
        CHECK(power.update(true) == Edge::None && !power.known());
    }
    CHECK(power.update(false) == Edge::None && !power.known()); // Prellen: von vorn
    for (int i = 0; i < 5; ++i) {
        CHECK(!power.known() && power.update(true) == Edge::None);
    }
    CHECK(power.known() && power.on());
    CHECK(power.update(false) == Edge::Released);
}

TEST(brewPhasesAndTimeTarget) {
    Bean bean;
    bean.preinfuseS = 3;
    bean.pauseS = 4;
    bean.targetS = 25;
    const uint32_t t0 = 0xFFFFFFFFu - 2000; // Ueberlauf mitten in der Praeinfusion
    BrewSequencer b;
    b.start(bean, t0);
    CHECK(b.phase(t0) == BrewPhase::Preinfusion);
    CHECK(b.phase(t0 + 2999) == BrewPhase::Preinfusion);
    CHECK(b.phase(t0 + 3000) == BrewPhase::Pause);
    CHECK(b.phase(t0 + 7000) == BrewPhase::Extraction);
    CHECK(!b.timeReached(t0 + 31999));
    CHECK(b.timeReached(t0 + 32000));
}

TEST(simcMatchesHandCalculation) {
    const PidGains g = simcGains(0.005f, 8);
    CHECK_NEAR(g.kp, 1 / (0.005 * 20.2), 0.01);
    CHECK_NEAR(g.ti, 141.4, 0.01);
    CHECK_NEAR(g.td, 4, 0.01);
    // Die gemessene Strecke der echten Maschine ergibt die eingestellten Standardwerte.
    const Settings def;
    const PidGains real = simcGains(def.plant.gain, def.plant.delay);
    CHECK_NEAR(real.kp, def.pid.kp, 0.2);
    CHECK_NEAR(real.ti, def.pid.ti, 5);
    CHECK_NEAR(real.td, def.pid.td, 1);
}

TEST_MAIN()
