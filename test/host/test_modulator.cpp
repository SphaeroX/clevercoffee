// Pulsausgabe: Mittelwert, Quanten, Lampenmuster, Totmann.
#include "check.h"

#include "core/modulator.h"

#include <algorithm>
#include <limits>

using namespace silvia;

namespace {

struct Pulse {
    uint32_t start, length;
};

/// Laesst den Modulator laufen; der Regler meldet sich alle 200 ms.
std::vector<Pulse> run(Modulator& m, float pct, LampPattern pattern, LampMode mode, uint32_t ms, double* onMs = nullptr) {
    std::vector<Pulse> pulses;
    bool last = false;
    double sum = 0;
    for (uint32_t t = 0; t < ms; t += kTickMs) {
        if (t % 200 == 0) {
            m.set(pct, pattern, mode);
        }
        const bool on = m.tick();
        if (on && !last) {
            pulses.push_back({t, 0});
        }
        if (on) {
            pulses.back().length += kTickMs;
            sum += kTickMs;
        }
        last = on;
    }
    if (onMs) {
        *onMs = sum;
    }
    return pulses;
}

} // namespace

TEST(averagePowerMatches) {
    for (LampMode mode : {LampMode::Off, LampMode::Once, LampMode::Continuous}) {
        for (LampPattern pattern : {LampPattern::Plain, LampPattern::Ready}) {
            double worst = 0;
            for (int pct = 1; pct <= 100; ++pct) {
                Modulator m;
                run(m, float(pct), pattern, mode, 20000);
                double on = 0;
                run(m, float(pct), pattern, mode, 60000, &on);
                worst = std::max(worst, std::fabs(on / 600 - pct));
            }
            CHECK_LE(worst, 1.0);
        }
    }
}

TEST(signalIsPaidBackWithinAMinute) {
    for (int pct = 2; pct <= 60; ++pct) {
        Modulator m;
        run(m, float(pct), LampPattern::Plain, LampMode::Continuous, 20000);
        double on = 0;
        run(m, float(pct), LampPattern::Ready, LampMode::Continuous, 60000, &on);
        CHECK_LE(std::fabs(on / 600 - pct), 1.0);
    }
}

TEST(zeroIsNeverOnAndHundredIsAlwaysOn) {
    for (LampPattern pattern : {LampPattern::Plain, LampPattern::Ready}) {
        Modulator m;
        run(m, 40, pattern, LampMode::Continuous, 5000);
        CHECK(run(m, 0, pattern, LampMode::Continuous, 20000).empty());
        const auto solid = run(m, 100, pattern, LampMode::Continuous, 20000);
        CHECK(solid.size() == 1 && solid[0].length == 20000);
    }
}

TEST(garbageMeansOff) {
    Modulator m;
    for (float bad : {std::numeric_limits<float>::quiet_NaN(), -std::numeric_limits<float>::infinity(), -5.0f}) {
        CHECK(run(m, bad, LampPattern::Ready, LampMode::Continuous, 5000).empty());
    }
}

TEST(pulsesAreFullMainsCycles) {
    for (LampPattern pattern : {LampPattern::Plain, LampPattern::Ready}) {
        for (int pct = 1; pct < 99; ++pct) {
            Modulator m;
            auto pulses = run(m, float(pct), pattern, LampMode::Continuous, 60000);
            pulses.pop_back(); // letzter Puls kann am Messende abgeschnitten sein
            for (const Pulse& p : pulses) {
                CHECK(p.length >= 60 && p.length % 20 == 0);
            }
        }
    }
}

TEST(plainPatternHasOnePulsePerTwoSeconds) {
    Modulator m;
    run(m, 10, LampPattern::Plain, LampMode::Continuous, 10000);
    const auto pulses = run(m, 10, LampPattern::Plain, LampMode::Continuous, 20000);
    CHECK(pulses.size() == 10);
    Modulator off;
    run(off, 10, LampPattern::Plain, LampMode::Off, 10000);
    CHECK(run(off, 10, LampPattern::Ready, LampMode::Off, 20000).size() == 10);
}

TEST(readySignalThenDoubleFlash) {
    Modulator m;
    run(m, 10, LampPattern::Plain, LampMode::Continuous, 10000);
    const auto pulses = run(m, 10, LampPattern::Ready, LampMode::Continuous, 40000);
    CHECK(pulses.size() > 9);
    for (int i = 0; i < 5; ++i) {
        CHECK(pulses[i].length == 100);
        CHECK(i == 0 || pulses[i].start - pulses[i - 1].start == 260);
    }
    // Danach Paare: kurzer Abstand im Paar, rund vier Sekunden zwischen den Paaren.
    const size_t n = pulses.size();
    for (size_t i = n - 6; i + 1 < n; i += 2) {
        const uint32_t gap = pulses[i + 1].start - pulses[i].start - pulses[i].length;
        CHECK(gap == 240);
        CHECK(i + 2 >= n || pulses[i + 2].start - pulses[i].start == 4000);
    }
}

TEST(onceFlashesOnlyOnce) {
    Modulator m;
    run(m, 10, LampPattern::Plain, LampMode::Once, 10000);
    CHECK(run(m, 10, LampPattern::Ready, LampMode::Once, 1300).size() == 5);
    run(m, 10, LampPattern::Ready, LampMode::Once, 10000);
    CHECK(run(m, 10, LampPattern::Ready, LampMode::Once, 20000).size() == 10);
}

TEST(signalWaitsUntilHeatIsWanted) {
    Modulator m;
    run(m, 10, LampPattern::Plain, LampMode::Continuous, 10000);
    CHECK(run(m, 0, LampPattern::Ready, LampMode::Continuous, 5000).empty());
    CHECK(run(m, 5, LampPattern::Ready, LampMode::Continuous, 1300).size() == 5);
}

TEST(deadmanSwitchesOffAndStaysOff) {
    Modulator m;
    CHECK(m.deadman() && !m.tick());
    m.set(100, LampPattern::Plain, LampMode::Continuous);
    uint32_t on = 0;
    for (int i = 0; i < 1000; ++i) {
        on += m.tick() ? kTickMs : 0;
    }
    CHECK(on <= kDeadmanMs);
    CHECK(m.deadman() && !m.tick());
    m.set(100, LampPattern::Plain, LampMode::Continuous);
    CHECK(!m.deadman() && m.tick());
    m.off();
    CHECK(!m.tick());
}

TEST_MAIN()
