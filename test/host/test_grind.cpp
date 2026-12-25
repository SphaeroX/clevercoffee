// Mahlgrad-Empfehlung mit simulierter Muehle: findet sie die Zielzeit, und lernt sie die Muehle?
#include "check.h"

#include "core/grind.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <random>

using namespace silvia;

namespace {

/// Muehle, Bohne und Bezugsliste. effect: wahre Aenderung von ln(Zeit) je Schritt.
struct Bench {
    Bean bean;
    Grinder grinder;
    std::vector<Shot> log;
    double effect = 0.06;
    double fitsAt = 20;      // bei diesem Mahlgrad stimmt die Zielzeit
    double scatter = 0;
    std::mt19937 rng{3};

    Bench() {
        bean.targetG = 36;
        bean.grind = 20;
    }
    double trueSeconds() const {
        const double finer = (grinder.finerIsLower ? fitsAt - bean.grind : bean.grind - fitsAt) / grinder.step;
        return goalTime(bean) * std::exp(effect * finer);
    }
    void pull(double share = 1) {
        std::normal_distribution<double> noise(0, 1);
        Shot s;
        std::memcpy(s.bean, bean.name, sizeof s.bean);
        s.extractS = static_cast<float>(trueSeconds() * std::exp(scatter * noise(rng)) * share);
        s.seconds = s.extractS;
        s.grams = static_cast<float>(bean.targetG * share);
        s.doseG = bean.doseG;
        s.targetG = bean.targetG;
        s.goalS = goalTime(bean);
        s.grind = bean.grind;
        log.insert(log.begin(), s);
        learnGrinder(grinder, log.data(), log.size());
    }
    GrindAdvice advice() const { return adviseGrind(bean, grinder, log.data(), log.size()); }
};

} // namespace

TEST(goalTimeFollowsRoastAndRatio) {
    Bean b;
    CHECK(goalTime(b) == 28);
    b.targetG = 36;
    CHECK(goalTime(b) == 28);
    b.targetG = 45;
    CHECK(goalTime(b) == 35);
    b.targetG = 200;
    CHECK(goalTime(b) == 40);
    b.targetG = 36;
    b.roast = Roast::Dark;
    const float dark = goalTime(b);
    b.roast = Roast::Light;
    CHECK(dark < 28 && goalTime(b) > 28);
    b.goalS = 33;
    CHECK(goalTime(b) == 33);
}

TEST(saysNothingWithoutUsefulShots) {
    Bench b;
    CHECK(b.advice().hint == GrindHint::None);
    b.pull();
    std::strcpy(b.log[0].bean, "andere");
    CHECK(b.advice().hint == GrindHint::None);
    b.log.clear();
    b.pull(0.5);   // nach der halben Menge abgebrochen
    CHECK(b.advice().hint == GrindHint::None);
    b.log[0].grams = 0;   // ohne Waage
    CHECK(b.advice().hint == GrindHint::None);
    b.log.clear();
    b.pull();
    b.bean.doseG = 16;   // andere Menge im Sieb: nicht vergleichbar
    CHECK(b.advice().hint == GrindHint::None);
}

TEST(recommendsDirectionAndStep) {
    Bench b;
    b.pull();
    CHECK(b.advice().hint == GrindHint::Fits && b.advice().grind == 20);
    for (const bool lower : {true, false}) {
        for (const double offset : {-4.0, 4.0}) {
            Bench c;
            c.grinder.finerIsLower = lower;
            c.fitsAt = 20 + offset;
            c.pull();
            const GrindAdvice a = c.advice();
            const bool finer = lower == (offset < 0);
            CHECK(a.hint == (finer ? GrindHint::Finer : GrindHint::Coarser));
            CHECK(offset < 0 ? a.grind < 20 : a.grind > 20);
            CHECK_LE(std::fabs(a.grind - 20), 4);
            CHECK_NEAR(a.seconds, c.trueSeconds(), 0.1);
        }
    }
}

TEST(waitsForAShotAfterAdjusting) {
    Bench b;
    b.fitsAt = 16;
    b.pull();
    b.bean.grind = b.advice().grind;
    const GrindAdvice a = b.advice();
    CHECK(a.hint == GrindHint::Check && a.shots == 0);
    CHECK_NEAR(a.seconds, b.trueSeconds(), 0.5);
    b.pull();
    CHECK(b.advice().hint != GrindHint::Check && b.advice().shots == 1);
}

TEST(worksWithoutGrindSetting) {
    Bench b;
    b.fitsAt = 14;
    b.pull();
    b.log[0].grind = 0;
    b.bean.grind = 0;
    CHECK(b.advice().hint == GrindHint::Finer && b.advice().grind == 0);
    b.bean.grind = 20;   // jetzt eingetragen: der alte Bezug laesst sich nicht zuordnen
    CHECK(b.advice().hint == GrindHint::None);
}

TEST(chokedShotMeansCoarser) {
    Bench b;
    b.pull();
    b.log[0].extractS = 60;
    b.log[0].grams = 8;
    CHECK(b.advice().hint == GrindHint::Coarser);
}

TEST(withoutTargetWeightOnlyTheFlowCounts) {
    for (const float grams : {28.0f, 36.0f, 54.0f}) {
        Bench b;
        b.pull();
        b.bean.targetG = b.log[0].targetG = 0;
        b.log[0].grams = grams;
        b.log[0].extractS = goalTime(b.bean) * grams / 36;
        CHECK(b.advice().hint == GrindHint::Fits);
        CHECK_NEAR(b.advice().seconds, goalTime(b.bean), 0.1);
        b.log[0].grams = 12;   // abgebrochen
        b.log[0].extractS = 9;
        CHECK(b.advice().hint == GrindHint::None);
    }
}

TEST(rinsingIsNoShot) {
    Bench b;
    b.pull();
    b.pull();
    Shot rinse = b.log[0];
    rinse.extractS = 7;
    rinse.grams = 38;
    rinse.grind = 17;
    b.log.insert(b.log.begin(), rinse);
    CHECK(!learnGrinder(b.grinder, b.log.data(), b.log.size()) && b.grinder.trust == 0);
    CHECK(b.advice().hint == GrindHint::Fits);
}

TEST(newGrinderIgnoresOldShots) {
    Bench b;
    b.pull();
    b.pull();
    b.log[1].seq = 1;
    b.log[0].seq = 2;
    b.grinder.since = 2;
    CHECK(b.advice().hint == GrindHint::None);
    b.bean.grind = 30;
    b.fitsAt = 27;
    Shot next = b.log[0];
    next.seq = 3;
    next.grind = 30;
    next.extractS = 22;
    b.log.insert(b.log.begin(), next);
    CHECK(!learnGrinder(b.grinder, b.log.data(), b.log.size()) && b.grinder.trust == 0);
    CHECK(b.advice().hint == GrindHint::Finer && b.advice().grind >= 27);
    b.grinder.since = 100;   // Nummerierung hat neu begonnen
    CHECK(b.advice().hint != GrindHint::None);
}

TEST(emptyScaleGivesNoNumbers) {
    Bench b;
    b.pull();
    Shot empty = b.log[0];
    empty.extractS = 40;
    empty.grams = 0.1f;
    b.log.insert(b.log.begin(), empty);
    CHECK(b.advice().hint == GrindHint::Coarser && b.advice().grind == 0 && b.advice().seconds == 0);
    b.log[0].grams = 0;   // ohne Waage: sagt nichts
    CHECK(b.advice().hint == GrindHint::Fits);
    b.log[0].grams = 0.1f;
    b.bean.grind = 21;
    b.pull();
    CHECK(b.advice().hint != GrindHint::None && b.advice().seconds < 35);
    CHECK_NEAR(grindSlope(b.grinder), 0.06, 0.03);   // die leere Waage lehrt nichts ueber die Muehle
}

TEST(neverLeavesTheScale) {
    Bench b;
    b.bean.grind = 1;
    b.fitsAt = -9;
    b.pull();
    CHECK(b.advice().hint == GrindHint::Finer && b.advice().grind == 0);
}

TEST(findsTheTargetWithEveryGrinder) {
    // Von kaum spuerbaren bis zu sehr groben Schritten, mit der ueblichen Streuung der Bezuege.
    for (const double effect : {0.02, 0.06, 0.12, 0.20}) {
        for (const float step : {0.1f, 1.0f, 5.0f}) {
            int good = 0, total = 0;
            for (unsigned seed = 1; seed <= 60; ++seed) {
                Bench b;
                b.rng.seed(seed);
                b.effect = effect;
                b.scatter = 0.07;
                b.grinder.step = step;
                b.bean.grind = 40 * step;
                b.fitsAt = (40 + (seed % 2 ? 1 : -1) * std::round(0.35 / effect)) * step;
                for (int i = 0; i < 12; ++i) {
                    b.pull();
                    const GrindAdvice a = b.advice();
                    if (a.hint == GrindHint::Finer || a.hint == GrindHint::Coarser) b.bean.grind = a.grind;
                }
                ++total;
                good += std::fabs(std::log(b.trueSeconds() / goalTime(b.bean))) < 0.16;
            }
            std::printf("  Schritt %.1f, %2.0f %% je Schritt: %d von %d im Ziel\n", step, effect * 100, good, total);
            CHECK(good >= 0.85 * total);
        }
    }
}

TEST(learnedGrinderHelpsTheNextBean) {
    for (const double effect : {0.03, 0.15}) {
        Bench b;
        b.effect = effect;
        b.fitsAt = 20 - std::round(0.5 / effect);
        for (int i = 0; i < 10; ++i) {
            b.pull();
            const GrindAdvice a = b.advice();
            if (a.hint == GrindHint::Finer || a.hint == GrindHint::Coarser) b.bean.grind = a.grind;
        }
        CHECK_NEAR(grindSlope(b.grinder), effect, 0.35 * effect);
        // Neue Bohne, gleiche Muehle: Nach einem Bezug stimmt die Empfehlung fast.
        std::strcpy(b.bean.name, "neu");
        b.bean.grind = 20;
        b.fitsAt = 20 + std::round(0.3 / effect);
        b.pull();
        b.bean.grind = b.advice().grind;
        CHECK_LE(std::fabs(std::log(b.trueSeconds() / goalTime(b.bean))), 0.16);
    }
}

TEST(badMeasurementsDoNotBreakTheModel) {
    Bench b;
    for (int i = 0; i < 40; ++i) {
        b.bean.grind = 20 + (i % 2);
        b.pull();
        b.log[0].extractS = i % 2 ? 90 : 6;   // widerspricht der eingestellten Richtung
        learnGrinder(b.grinder, b.log.data(), b.log.size());
        CHECK(grindSlope(b.grinder) > 0 && std::isfinite(b.grinder.slope) && std::isfinite(b.grinder.trust));
        const GrindAdvice a = b.advice();
        CHECK(std::isfinite(a.grind) && std::isfinite(a.seconds));
    }
}

TEST_MAIN()
