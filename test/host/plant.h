// Streckenmodell der Silvia: Boiler, Bruehgruppe als zweite Masse, Sensor mit Totzeit und Verzug.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

struct PlantParams {
    double heaterW = 1100;
    double boilerJK = 2300;
    double boilerLossWK = 0.25;
    double groupJK = 1750;
    double groupCouplingWK = 2.4;
    double groupLossWK = 0.5;
    double lagS = 6;
    double deadS = 2.4;
    double noiseK = 0.05;
    double ambientC = 22;
    std::string name = "nominal";

    /// Wahre Steigung in K/s je Prozent.
    double gain() const { return heaterW / boilerJK / 100; }
};

inline std::vector<PlantParams> plantVariants() {
    std::vector<PlantParams> list{PlantParams{}};
    const auto add = [&](const char* name, double c, double loss, double lag) {
        PlantParams p;
        p.boilerJK *= c;
        p.groupJK *= c;
        p.boilerLossWK *= loss;
        p.groupLossWK *= loss;
        p.groupCouplingWK *= loss;
        p.lagS *= lag;
        p.deadS *= lag;
        p.name = name;
        list.push_back(p);
    };
    add("leicht +25%", 0.75, 1, 1);
    add("traege -25%", 1.25, 1, 1);
    add("Verluste +25%", 1, 1.25, 1);
    add("Verluste -25%", 1, 0.75, 1);
    add("Sensor +25%", 1, 1, 1.25);
    add("Sensor -25%", 1, 1, 0.75);
    add("schnell+traeger Sensor", 0.75, 1.25, 1.25);
    add("traege+schneller Sensor", 1.25, 0.75, 0.75);
    return list;
}

/// Die echte Maschine. Trifft zugleich das Autotune vom 23.12.2026 und den Kaltstart vom 24.12.2026 (in 3:42 min
/// von 20 auf 94 Grad). Der Sensor am Boiler ist viel traeger. Bruehgruppe: siehe docs/ARCHITEKTUR.md.
inline PlantParams realSilvia() {
    PlantParams p;
    p.boilerJK = 2325;
    p.lagS = 24;
    p.deadS = 10;
    p.name = "echte Silvia E";
    return p;
}

class Plant {
  public:
    explicit Plant(const PlantParams& params, unsigned seed = 1)
        : p(params), boilerC(params.ambientC), groupC(params.ambientC), sensorC_(params.ambientC), rng_(seed) {
        std::fill(std::begin(delay_), std::end(delay_), params.ambientC);
    }

    /// heaterOn: Anteil der Zeit, in der das SSR leitet. waterGs: Entnahme ueber die Gruppe oder den Hahn.
    void step(double dt, double heaterOn, double waterGs, bool throughGroup, double steamGs) {
        const double toGroup = p.groupCouplingWK * (boilerC - groupC);
        double boilerW = heaterOn * p.heaterW - p.boilerLossWK * (boilerC - p.ambientC) - toGroup;
        boilerW -= waterGs * 4.19 * (boilerC - p.ambientC);
        boilerW -= steamGs * 2300;
        double groupW = toGroup - p.groupLossWK * (groupC - p.ambientC);
        if (throughGroup) {
            groupW += waterGs * 4.19 * 0.5 * (boilerC - groupC);
        }
        boilerC += boilerW * dt / p.boilerJK;
        groupC += groupW * dt / p.groupJK;

        const int slots = static_cast<int>(std::lround(p.deadS / dt));
        pos_ = (pos_ + 1) % kSlots;
        delay_[pos_] = boilerC;
        const double delayed = delay_[(pos_ + kSlots - slots) % kSlots];
        sensorC_ += (delayed - sensorC_) * dt / (p.lagS + dt);
    }

    /// Sensorwert mit Rauschen, auf 0,1 K gestuft.
    float read() {
        const double noisy = sensorC_ + noise_(rng_) * p.noiseK;
        return static_cast<float>(std::round(noisy * 10) / 10);
    }

    PlantParams p;
    double boilerC;
    double groupC;

  private:
    static constexpr int kSlots = 64;
    double sensorC_;
    double delay_[kSlots];
    int pos_ = 0;
    std::mt19937 rng_;
    std::normal_distribution<double> noise_{0, 1};
};
