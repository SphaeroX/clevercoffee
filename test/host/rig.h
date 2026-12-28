// Geschlossener Kreis: Machine + Modulator + Strecke + Waage. Prueft in jedem Schritt die
// Sicherheitsregeln, die immer gelten muessen.
#pragma once

#include "check.h"
#include "plant.h"

#include "core/machine.h"
#include "core/modulator.h"

#include <deque>

using namespace silvia;

/// Einstellungen fuer die Streckenvarianten aus plantVariants(), deren Sensor viel schneller ist als der echte.
inline Settings testSettings() {
    Settings s;
    s.pid = {6.2f, 52, 11.5f};
    s.plant = {false, 0.0045f, 8, 0.00025f, 22};
    s.coastS = 10;
    s.hw.confirmed = true;
    s.scale.enabled = false;
    return s;
}

/// Auslieferungszustand der Firmware mit bestaetigter Hardware.
inline Settings factorySettings() {
    Settings s;
    s.hw.confirmed = true;
    s.scale.enabled = false;
    s.standbyEnabled = false;
    return s;
}

/// Bluetooth-Waage mit Verzoegerung, Rauschen, 0,1-g-Stufen und Tasse.
class ScaleSim {
  public:
    bool connected = false;
    bool obeysTare = true;
    double latencyS = 0.4;
    double tareDelayS = 0.8;
    double noiseG = 0.05;
    double onPlateG = 200; // Tasse
    double coffeeG = 0;
    double flowGs = 2;
    double firstDropS = 5; // Pumpzeit bis zum ersten Tropfen

    void tare() { tareInS_ = tareDelayS; }

    void step(double dt, bool pumpRuns) {
        pumpedS_ = pumpRuns ? pumpedS_ + dt : pumpedS_;
        const double wanted = pumpRuns && pumpedS_ > firstDropS ? flowGs : 0;
        flow_ += (wanted - flow_) * dt / (0.7 + dt);
        coffeeG += flow_ * dt;
        if (tareInS_ > 0) {
            tareInS_ -= dt;
            if (tareInS_ <= 0 && obeysTare) {
                zeroG_ = onPlateG + coffeeG;
            }
        }
        const double shown = onPlateG + coffeeG - zeroG_ + noise_(rng_) * noiseG;
        history_.push_back(std::round(shown * 10) / 10);
        while (history_.size() > static_cast<size_t>(latencyS / dt) + 1) {
            history_.pop_front();
        }
    }
    void newCup() {
        coffeeG = 0;
        pumpedS_ = 0;
        flow_ = 0;
    }
    float read() const { return static_cast<float>(history_.empty() ? 0 : history_.front()); }

  private:
    double flow_ = 0;
    double pumpedS_ = 0;
    double tareInS_ = 0;
    double zeroG_ = 0;
    std::deque<double> history_;
    std::mt19937 rng_{7};
    std::normal_distribution<double> noise_{0, 1};
};

class Rig {
  public:
    explicit Rig(const Settings& settings, const PlantParams& params = {}, uint32_t startMs = 0, unsigned seed = 1)
        : machine(settings), plant(params, seed), now(startMs) {}

    void boot(bool allowAutoStart = true) {
        machine.begin(now, allowAutoStart);
        run(2);
    }

    void step() {
        now += kStepMs;
        Inputs in;
        in.tempValid = sensorOk;
        in.tempC = sensorOk ? (sensorFrozen ? frozenC : plant.read() + sensorShift) : 0;
        in.brewSwitch = brewSwitch;
        in.steamSwitch = steamSwitch;
        in.powerSwitch = powerSwitch;
        in.scaleConnected = scale.connected;
        in.weightValid = scale.connected && weightOk;
        in.weightG = scale.read();
        out = machine.step(in, now);
        const Status& st = machine.status();
        checkInvariants(st);

        if (out.scale == ScaleAction::BrewStart || out.scale == ScaleAction::Tare) {
            scale.tare();
        }
        starts += out.scale == ScaleAction::BrewStart;
        stops += out.scale == ScaleAction::BrewStop;

        modulator.set(out.heaterPct, out.pattern, machine.settings().lamp);
        int onTicks = 0;
        for (uint32_t t = 0; t < kStepMs; t += kTickMs) {
            onTicks += modulator.tick();
        }
        double heat = onTicks * double(kTickMs) / kStepMs;
        if (heaterDead) heat = 0;
        if (heaterStuck) heat = 1;

        // Die Pumpe laeuft nur, wenn auch der Schalterpol geschlossen ist (Kippschalter).
        const bool pumpRuns = out.pump;
        const bool blind = st.state == State::Backflush;
        double water = hotWaterGs;
        bool group = false;
        if (pumpRuns && !blind) {
            water += st.state == State::Flushing ? 7 : brewWaterGs;
            group = hotWaterGs == 0;
        }
        const double dt = kStepMs / 1000.0;
        plant.step(dt, heat, water, group, steamGs);
        scale.step(dt, pumpRuns && !blind);

        Shot s;
        if (machine.takeShot(s)) {
            shot = s;
            ++shots;
        }
        settingsChanges += machine.takeSettingsChanged();
        energyPct += heat * 100 * dt;
        commandedPct += double(out.heaterPct) * dt;
    }

    void run(double seconds) {
        for (int i = 0; i < std::lround(seconds * 1000 / kStepMs); ++i) {
            step();
        }
    }
    template <typename F> bool runUntil(F&& done, double maxSeconds) {
        for (int i = 0; i < std::lround(maxSeconds * 1000 / kStepMs); ++i) {
            if (done()) {
                return true;
            }
            step();
        }
        return done();
    }

    const Status& st() const { return machine.status(); }
    bool is(State s) const { return st().state == s; }
    bool cmd(Command c) { return machine.command(c, now); }
    bool heatToReady(double maxSeconds = 3600) {
        cmd(Command::PowerOn);
        return runUntil([&] { return is(State::Ready); }, maxSeconds);
    }

    Machine machine;
    Modulator modulator;
    Plant plant;
    ScaleSim scale;
    uint32_t now;
    Outputs out;

    bool brewSwitch = false, steamSwitch = false, powerSwitch = false;
    bool sensorOk = true, sensorFrozen = false;
    float frozenC = 22, sensorShift = 0;
    bool heaterDead = false, heaterStuck = false;
    bool weightOk = true;
    double hotWaterGs = 0, steamGs = 0, brewWaterGs = 2;

    Shot shot;
    int shots = 0, starts = 0, stops = 0, settingsChanges = 0;
    double energyPct = 0, commandedPct = 0;

  private:
    void checkInvariants(const Status& st) {
        const bool off = st.state == State::Standby || st.state == State::Fault || st.state == State::Unconfigured;
        const bool mayPump =
            st.state == State::Brewing || st.state == State::Flushing || st.state == State::Backflush;
        bool ok = !out.pump || out.valve;
        ok &= mayPump || (!out.pump && !out.valve);
        ok &= !off || out.heaterPct == 0;
        ok &= sensorOk || out.heaterPct == 0;
        ok &= out.heaterPct >= 0 && out.heaterPct <= 100;
        ok &= (st.state == State::Fault) == (st.fault != Fault::None);
        if (!ok && !violated_) {
            violated_ = true;
            std::printf("    Invariante verletzt bei t=%.1f s, Zustand %d\n", now / 1000.0, int(st.state));
            ++testFailures;
        }
    }
    bool violated_ = false;
};

/// Maschine, die schon laenger auf Bruehtemperatur steht.
class WarmRig : public Rig {
  public:
    explicit WarmRig(const Settings& settings = testSettings(), const PlantParams& params = {}) : Rig(settings, params) {
        plant.boilerC = 93;
        plant.groupC = 84;
        for (int i = 0; i < 300; ++i) {
            plant.step(0.2, 0.1, 0, false, 0);
        }
    }
};
