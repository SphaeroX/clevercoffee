#include "core/grind.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace silvia {

namespace {
constexpr float kScatter = 0.10f;       // uebliche Streuung der Zeit von Bezug zu Bezug, als ln
constexpr float kStepEffect = 0.06f;    // Startannahme: ein Schritt feiner macht den Bezug 6 % langsamer
constexpr float kStepDoubt = 0.7f;      // relative Unsicherheit dieser Annahme
constexpr float kTolerance = 0.10f;
constexpr float kToleranceSingle = 0.13f;  // ein einzelner Bezug sagt weniger
constexpr float kMaxCorrection = 0.5f;  // mehr wird auf einmal nie verstellt
constexpr float kSingleDamping = 0.8f;
constexpr float kFirstSteps = 3;        // solange die Muehle noch unbekannt ist
constexpr float kFade = 0.6f;           // Gewicht des jeweils aelteren Bezugs
constexpr size_t kLookBack = 5;
constexpr size_t kReference = 3;
constexpr float kMinShotS = 5;
constexpr float kMinShare = 0.7f;       // vom Zielgewicht; darunter abgebrochen oder verstopft
constexpr float kMaxSlow = 3;
constexpr float kEmptyG = 1;            // darunter: verstopft, oder die Tasse stand neben der Waage
constexpr float kMaxFlow = 4;           // g/s im Schnitt; schneller laeuft nur Wasser ohne Kaffee
constexpr float kForget = 0.98f;
constexpr float kMaxTrustSteps = 60;    // begrenzt das Gelernte, damit es einer neuen Mahlscheibe noch folgt

/// Ohne Zielgewicht gilt das Doppelte der Pulvermenge, so wie bei goalTime().
float targetOf(float targetG, float doseG) {
    return targetG > 0 ? targetG : 2 * doseG;
}

/// Bezuege vor einem Wechsel der Muehle zaehlen nicht. Beginnt die Nummerierung neu, ist die Grenze hinfaellig.
size_t ownShots(const Grinder& g, const Shot* shots, size_t count) {
    if (count == 0 || g.since == 0 || shots[0].seq < g.since) {
        return count;
    }
    size_t own = 0;
    while (own < count && shots[own].seq > g.since) {
        ++own;
    }
    return own;
}

/// ln der Extraktionszeit bis zum Zielgewicht; NaN, wenn der Bezug nichts ueber den Mahlgrad sagt.
float logTime(const Shot& s, float target, float goalS) {
    const float none = std::nanf("");
    if (s.extractS < kMinShotS || s.grams < kEmptyG || target <= 0 || s.grams > kMaxFlow * s.extractS) {
        return none;
    }
    if (s.grams < kMinShare * target) {
        // Vor der Zielzeit von Hand beendet: sagt nichts. Danach: viel zu fein.
        if (goalS <= 0 || s.extractS < goalS) {
            return none;
        }
        return std::log(std::min(s.extractS * target / s.grams, kMaxSlow * goalS));
    }
    return std::log(s.extractS * target / s.grams);
}

bool sameGrind(float a, float b, const Grinder& g) {
    return std::fabs(a - b) < 0.3f * g.step;
}

bool sameDose(float a, float b) {
    return std::fabs(a - b) < 0.3f;
}

/// Einheiten, um die `to` feiner ist als `from`.
float finerBy(float from, float to, const Grinder& g) {
    return g.finerIsLower ? from - to : to - from;
}

float priorSlope(const Grinder& g) {
    return kStepEffect / g.step;
}

float priorTrust(const Grinder& g) {
    const float doubt = kStepDoubt * priorSlope(g);
    return 1 / (doubt * doubt);
}
} // namespace

float grindSlope(const Grinder& g) {
    const float prior = priorSlope(g);
    const float weight = priorTrust(g);
    const float slope = (prior * weight + g.slope * g.trust) / (weight + g.trust);
    return std::max(slope, 0.25f * prior);
}

GrindAdvice adviseGrind(const Bean& bean, const Grinder& grinder, const Shot* shots, size_t count) {
    GrindAdvice advice;
    count = ownShots(grinder, shots, count);
    const float target = targetOf(bean.targetG, bean.doseG);
    const float goalS = goalTime(bean);
    const float slope = grindSlope(grinder);
    const float slopeDoubt = 1 / std::sqrt(priorTrust(grinder) + grinder.trust);
    float sum = 0, weights = 0, fade = 1;
    size_t seen = 0;
    bool newest = true;
    for (size_t i = 0; i < count && seen < kLookBack; ++i) {
        const Shot& s = shots[i];
        // Ohne Mahlgrad laesst sich ein Bezug nur mit anderen ohne Mahlgrad vergleichen.
        if (std::strcmp(s.bean, bean.name) != 0 || !sameDose(s.doseG, bean.doseG) || (s.grind > 0) != (bean.grind > 0)) {
            continue;
        }
        const bool same = sameGrind(s.grind, bean.grind, grinder);
        if (newest && same && s.grams > 0 && s.grams < kEmptyG && s.extractS >= goalS) {
            advice.hint = GrindHint::Coarser;   // ohne Zahlen: die Ursache ist nicht sicher
            return advice;
        }
        newest = false;
        const float x = logTime(s, target, goalS);
        if (!std::isfinite(x)) {
            continue;
        }
        const float finer = finerBy(s.grind, bean.grind, grinder);
        const float doubt = finer * slopeDoubt;
        const float weight = fade / (kScatter * kScatter + doubt * doubt);
        sum += weight * (x + finer * slope);
        weights += weight;
        fade *= kFade;
        advice.shots += same;
        if (seen++ == 0 && !same) {
            advice.hint = GrindHint::Check;
        }
    }
    if (seen == 0) {
        return advice;
    }
    const float expected = sum / weights;
    advice.seconds = std::exp(expected);
    if (advice.hint == GrindHint::Check) {
        return advice;
    }

    const bool single = advice.shots < 2;
    const float missing = std::log(goalS) - expected;   // > 0: laeuft zu schnell
    advice.hint = GrindHint::Fits;
    advice.grind = bean.grind;
    if (std::fabs(missing) <= (single ? kToleranceSingle : kTolerance)) {
        return advice;
    }
    const GrindHint wanted = missing > 0 ? GrindHint::Finer : GrindHint::Coarser;
    if (bean.grind <= 0) {
        advice.hint = wanted;
        return advice;
    }
    const float correction = std::clamp(missing, -kMaxCorrection, kMaxCorrection) * (single ? kSingleDamping : 1.0f);
    const float most = grinder.trust < priorTrust(grinder) ? kFirstSteps : kMaxGrind / grinder.step;
    const float steps = std::clamp(std::round(correction / slope / grinder.step), -most, most);
    if (steps == 0) {
        return advice;   // der kleinste Schritt der Muehle waere schon zu viel
    }
    advice.hint = wanted;
    const float to = bean.grind + (grinder.finerIsLower ? -steps : steps) * grinder.step;
    advice.grind = to > 0 && to <= kMaxGrind ? to : 0;
    return advice;
}

bool learnGrinder(Grinder& grinder, const Shot* shots, size_t count) {
    count = ownShots(grinder, shots, count);
    if (count == 0 || shots[0].grind <= 0) {
        return false;
    }
    const Shot& now = shots[0];
    const float target = targetOf(now.targetG, now.doseG);
    const float x = logTime(now, target, now.goalS);
    if (!std::isfinite(x)) {
        return false;
    }
    // Vergleich mit den letzten Bezuegen derselben Bohne vor dem Verstellen.
    float sum = 0, before = 0;
    size_t references = 0, sinceChange = 0;
    for (size_t i = 1; i < count && references < kReference; ++i) {
        const Shot& s = shots[i];
        if (std::strcmp(s.bean, now.bean) != 0) {
            continue;
        }
        if (s.grind <= 0 || !sameDose(s.doseG, now.doseG)) {
            break;
        }
        if (references == 0 && sameGrind(s.grind, now.grind, grinder)) {
            ++sinceChange;
            continue;
        }
        if (references > 0 && !sameGrind(s.grind, before, grinder)) {
            break;
        }
        const float y = logTime(s, target, now.goalS);
        if (std::isfinite(y)) {
            before = s.grind;
            sum += y;
            ++references;
        }
    }
    if (references == 0 || sinceChange >= kReference) {
        return false;
    }
    const float finer = finerBy(before, now.grind, grinder);
    const float prior = priorSlope(grinder);
    const float slope = std::clamp((x - sum / static_cast<float>(references)) / finer, -2 * prior, 8 * prior);
    const float noise = kScatter * kScatter * (1 + 1 / static_cast<float>(references));
    // Der zweite und dritte Bezug nach dem Verstellen vergleichen sich mit denselben alten, zaehlen also weniger.
    const float weight = finer * finer / noise / static_cast<float>(1 + sinceChange);
    const float old = grinder.trust * kForget;
    grinder.slope = (grinder.slope * old + slope * weight) / (old + weight);
    const float unit = grinder.step * grinder.step;
    grinder.trust = std::min(old + weight, kMaxTrustSteps / (kScatter * kScatter) * unit);
    return true;
}

} // namespace silvia
