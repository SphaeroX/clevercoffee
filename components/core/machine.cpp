#include "core/machine.h"

#include "core/autotune.h"
#include "core/brew.h"
#include "core/guard.h"
#include "core/shot_weight.h"
#include "core/switch_input.h"
#include "core/thermal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace silvia {

namespace {
constexpr uint32_t kLongPressMs = 600;
constexpr uint32_t kSteamLimitMs = 20 * 60000;
constexpr float kMinShotS = 5;
constexpr float kFlushMaxS = 20;       // laenger ohne Gewicht: eher ein verstopfter Bezug
constexpr float kFlushMaxUnweighedS = 15; // ohne Waage entscheidet allein die Dauer
constexpr float kFlushMaxG = 1;
constexpr uint32_t kTapFlushMs = 10000; // Taster bei ueberheiztem Boiler: niemand wartet auf das Ende
constexpr float kSettleMinS = 3;
constexpr float kSettleMaxS = 15;       // die letzten Tropfen brauchen lange
constexpr float kLearnLagMinG = 10;
constexpr float kLearnLagMinFlow = 0.5f;
constexpr float kLearnLagEndFlow = 0.3f; // laeuft am Ende der Wartezeit noch mehr, ist das kein Nachtropfen
constexpr float kChokedG = 0.1f;        // gewogen, aber leer; 0 hiesse ohne Waage
constexpr float kTuneMaxErrorK = 3;
constexpr float kTuneMaxGroupMissingK = 5;
constexpr float kStuckClearValidS = 10;

bool changedEnough(float a, float b, float eps) {
    return std::fabs(a - b) >= eps;
}
} // namespace

struct Machine::Impl {
    Settings s;
    const HardwareConfig hw; // Verdrahtung gilt bis zum Neustart unveraendert
    Status st;
    State state = State::Standby;
    Fault fault = Fault::None;

    Thermal thermal;
    Guard guard;
    Autotune tune;
    BrewSequencer brew;
    BackflushSequencer backflush;
    ShotWeight weight;
    SwitchInput brewSwitch, steamSwitch;
    SwitchInput powerSwitch{hw.power.toggle};

    uint32_t lastStepMs = 0;
    bool stepped = false;
    float dtS = 0;
    float validS = 0;            // so lange kommen lueckenlos gueltige Messwerte
    Inputs in;
    float noTempS = std::numeric_limits<float>::infinity(); // seit dem letzten gueltigen Messwert

    uint32_t activityMs = 0;
    uint32_t steamSinceMs = 0;
    uint32_t pressMs = 0;
    bool pressPending = false;   // Taster gedrueckt, noch nicht als kurz oder lang erkannt
    bool flushByHold = false;
    uint32_t flushLimitMs = kMaxBrewMs;
    bool startPending = false;   // eingeschaltet, wartet auf den ersten gueltigen Messwert
    bool autoStart = false;      // startPending kommt vom Einschalten der Netzspannung
    bool steamWanted = false;
    bool cooling = false;
    bool pump = false;
    bool valve = false;
    float heaterPct = 0;
    ScaleAction action = ScaleAction::None;

    Bean bean;                   // Kopie: Aenderungen wirken erst beim naechsten Bezug
    Shot shot;
    bool settling = false;       // Bezug beendet, Nachlauf wird noch gewogen
    float settleS = 0;
    bool heldAfterShot = false;  // Schalter steht nach dem Bezug noch auf "ein"
    bool weighed = false;
    bool stoppedByTime = false;
    float gramsAtStop = 0;
    float flowAtStop = 0;
    bool shotReady = false;
    Shot finished;
    uint32_t shotSeq = 0;
    bool settingsDirty = false;

    explicit Impl(const Settings& settings) : s(clean(settings)), hw(s.hw), thermal(s) {}

    static Settings clean(Settings settings) {
        sanitize(settings);
        return settings;
    }

    // --- Zustaende ---

    bool regulating() const {
        return state == State::Heating || state == State::Soaking || state == State::Ready;
    }
    bool isOn() const {
        return state != State::Unconfigured && state != State::Standby && state != State::Fault;
    }
    bool drawing() const { return state == State::Brewing || state == State::Flushing; }

    void setLastOn(bool on) {
        if (s.lastOn != on) {
            s.lastOn = on;
            settingsDirty |= s.powerOn == PowerOn::Restore;
        }
    }

    void powerOn(uint32_t now) {
        activityMs = now;
        steamWanted = false;
        setLastOn(true);
        autoStart = false;
        startPending = !thermal.valid();
        if (startPending) {
            return; // erst mit einem gueltigen Messwert
        }
        thermal.enterBrew(true);
        cooling = thermal.filteredRawC() > thermal.boilerSetRawC() + Thermal::kTooHotK;
        state = cooling ? State::Cooldown : State::Heating;
    }

    /// Beendet alles, was laeuft; der Aufrufer legt danach den neuen Zustand fest.
    void stopActivity(uint32_t now) {
        if (state == State::Brewing) {
            endShot(now);
        }
        if (state == State::Autotune) {
            tune.abort();
        }
        startPending = false;
        autoStart = false;
        pressPending = false;
        steamWanted = false;
        cooling = false;
        thermal.clearReady();
        thermal.leaveBrew();
    }

    void powerOff(uint32_t now) {
        stopActivity(now);
        setLastOn(false);
        state = State::Standby;
    }

    void enterFault(Fault f, uint32_t now) {
        stopActivity(now);
        setLastOn(false);
        fault = f;
        state = State::Fault;
    }

    /// Nach Bezug, Spuelen, Dampf, Rueckspuelen oder Autotune zurueck in den Normalbetrieb.
    void resume(uint32_t now) {
        activityMs = now;
        if (steamWanted) {
            startSteam(now);
        } else if (cooling && !thermal.cooledDown()) {
            state = State::Cooldown;
            thermal.clearReady();
        } else {
            cooling = false;
            state = State::Heating; // resolveRegulating() verfeinert im selben Schritt
        }
    }

    void startSteam(uint32_t now) {
        activityMs = now;
        steamSinceMs = now;
        steamWanted = true;
        cooling = false;
        thermal.enterSteam();
        state = State::Steam;
    }

    void endSteam(uint32_t now) {
        steamWanted = false;
        if (state != State::Steam) {
            return;
        }
        cooling = true;
        thermal.enterBrew(false);
        resume(now);
    }

    // --- Bezug ---

    void startShot(uint32_t now) {
        finalizeShot();
        activityMs = now;
        bean = s.beans[s.activeBean];
        brew.start(bean, now);
        weight.begin(s.scale.autoTare);
        shot = {};
        shot.startC = shot.minC = thermal.brewC();
        shot.setC = thermal.brewSetC();
        std::memcpy(shot.bean, bean.name, sizeof(shot.bean));
        shot.doseG = bean.doseG;
        shot.targetG = bean.targetG;
        shot.goalS = goalTime(bean);
        shot.grind = bean.grind;
        st.shotG = 0;
        st.flowGs = 0;
        if (s.scale.enabled) {
            action = ScaleAction::BrewStart;
        }
        state = State::Brewing;
    }

    void endShot(uint32_t now) {
        shot.seconds = static_cast<float>(brew.elapsedMs(now)) / 1000;
        shot.extractS = static_cast<float>(brew.extractionMs(now)) / 1000;
        st.shotS = shot.seconds;
        weighed = s.scale.enabled && weight.live();
        stoppedByTime = brew.timeReached(now);
        gramsAtStop = weight.grams();
        flowAtStop = weight.stopFlow();
        weight.pumpStopped();
        settling = true;
        heldAfterShot = hw.brew.toggle;
        settleS = 0;
        if (s.scale.enabled) {
            action = ScaleAction::BrewStop;
        }
    }

    void finishShot(uint32_t now) {
        endShot(now);
        resume(now);
    }

    bool shotDone(uint32_t now) const {
        if (brew.elapsedMs(now) >= kMaxBrewMs) {
            return true;
        }
        if (s.scale.enabled && bean.targetG > 0) {
            const bool heavyEnough = weight.gramsAfterStop(s.scale.lagS) >= bean.targetG;
            if (weight.live()) {
                return heavyEnough;
            }
            if (in.scaleConnected && weight.findingBase()) {
                return false;
            }
            if (bean.targetS <= 0) {
                return weight.extrapolating() && heavyEnough;
            }
        }
        return brew.timeReached(now);
    }

    void trackShot(uint32_t now) {
        if (state != State::Brewing && !settling) {
            return;
        }
        weight.update(s.scale.enabled && in.scaleConnected && in.weightValid, in.weightG, dtS);
        if (thermal.valid()) {
            shot.minC = std::min(shot.minC, thermal.brewC());
        }
        st.shotG = std::max(weight.grams(), 0.0f);
        st.flowGs = weight.flow();
        if (state == State::Brewing) {
            st.shotS = static_cast<float>(brew.elapsedMs(now)) / 1000;
            return;
        }
        settleS += dtS;
        const bool quiet = !weighed || weight.settled() || !weight.live();
        if ((settleS >= kSettleMinS && quiet) || settleS >= kSettleMaxS) {
            finalizeShot();
        }
    }

    void finalizeShot() {
        if (!settling) {
            return;
        }
        settling = false;
        st.flowGs = 0;
        if (weighed) {
            shot.grams = std::max(weight.grams(), kChokedG);
            learnLag();
        }
        // Kurz und kein Kaffee gesehen: Leerbezug, gehoert nicht in die Liste. Ohne Waage zaehlt ein Bezug,
        // der sein Zeitziel erreicht hat, auch wenn es kurz ist.
        const bool brief = weighed ? shot.seconds < kFlushMaxS : shot.seconds < kFlushMaxUnweighedS && !stoppedByTime;
        const bool flushed = brief && gramsAtStop < kFlushMaxG;
        if (shot.seconds >= kMinShotS && !flushed) {
            shot.seq = ++shotSeq;
            finished = shot;
            shotReady = true;
        }
    }

    void learnLag() {
        const bool complete = weight.settled() || (settleS >= kSettleMaxS && weight.live() && weight.flow() < kLearnLagEndFlow);
        if (!s.scale.learnLag || !complete || weight.disturbed() || gramsAtStop < kLearnLagMinG || flowAtStop < kLearnLagMinFlow) {
            return;
        }
        const float lag = std::clamp((weight.grams() - gramsAtStop) / flowAtStop, 0.0f, 4.0f);
        const float step = std::clamp(0.35f * (lag - s.scale.lagS), -0.3f, 0.3f);
        if (changedEnough(step, 0, 0.02f)) {
            s.scale.lagS = std::clamp(s.scale.lagS + step, 0.0f, 4.0f);
            settingsDirty = true;
        }
    }

    void startFlush(uint32_t now, bool byHold) {
        finalizeShot(); // das Spuelwasser gehoert nicht mehr zum Bezug
        activityMs = now;
        flushByHold = byHold;
        flushLimitMs = !hw.brew.toggle && !byHold && state != State::Cooldown ? kTapFlushMs : kMaxBrewMs;
        brew.start(Bean{}, now);
        state = State::Flushing;
    }

    void startBackflushProgram(uint32_t now) {
        finalizeShot();
        activityMs = now;
        backflush.start(now);
    }

    // --- Schalter ---

    void brewPressed(uint32_t now) {
        switch (state) {
            case State::Standby:
                powerOn(now); // nur aufwecken; die Pumpe braucht eine neue Flanke
                return;
            case State::Brewing:
                finishShot(now); // nur beim Taster moeglich
                return;
            case State::Flushing:
                resume(now);
                return;
            case State::Backflush:
                if (backflush.waiting()) {
                    startBackflushProgram(now);
                } else {
                    resume(now);
                }
                return;
            case State::Autotune:
                stopTune(now);
                break;
            case State::Heating:
            case State::Soaking:
            case State::Ready:
            case State::Cooldown:
                break;
            default:
                return; // Dampf, Fehler, unbestaetigte Hardware: Flanke verfaellt
        }
        if (!hw.brew.toggle) {
            pressPending = true;
            pressMs = now;
        } else {
            brewOrFlush(now);
        }
    }

    void brewOrFlush(uint32_t now) {
        if (state == State::Cooldown || thermal.tooHotToBrew()) {
            startFlush(now, false); // Kuehlspuelen, kein Bezug
        } else {
            startShot(now);
        }
    }

    void brewReleased(uint32_t now) {
        if (hw.brew.toggle) {
            if (state == State::Brewing) {
                finishShot(now);
            } else if (state == State::Flushing || (state == State::Backflush && !backflush.waiting())) {
                resume(now);
            }
            return;
        }
        if (state == State::Flushing && flushByHold) {
            resume(now);
        } else if (pressPending && (regulating() || state == State::Cooldown)) {
            brewOrFlush(now);
        }
        pressPending = false;
    }

    void steamEdge(Edge edge, uint32_t now) {
        const bool pressed = edge == Edge::Pressed;
        if (!hw.steam.toggle && !pressed) {
            return;
        }
        const bool on = hw.steam.toggle ? pressed : !steamWanted;
        if (!on) {
            endSteam(now);
            return;
        }
        if (state == State::Standby) {
            powerOn(now);
        }
        if (state == State::Autotune) {
            stopTune(now);
        }
        if (regulating() || state == State::Cooldown) {
            startSteam(now);
        } else if (isOn()) {
            steamWanted = true; // sobald Bezug oder Rueckspuelen fertig ist
        }
    }

    void resolveStart(uint32_t now) {
        if (autoStart && hw.power.enabled && hw.power.toggle) {
            if (!powerSwitch.known()) {
                return;
            }
            if (!powerSwitch.on()) {
                powerOff(now); // der Netzschalter steht auf "aus"
            }
        }
        if (startPending && thermal.valid() && state == State::Standby) {
            powerOn(now);
        }
    }

    void handleSwitches(uint32_t now) {
        const Edge power = hw.power.enabled ? powerSwitch.update(in.powerSwitch) : Edge::None;
        const Edge steam = hw.steam.enabled ? steamSwitch.update(in.steamSwitch) : Edge::None;
        const Edge brewing = hw.brew.enabled ? brewSwitch.update(in.brewSwitch) : Edge::None;
        if (power != Edge::None || steam != Edge::None || brewing != Edge::None) {
            activityMs = now;
        }

        if (power == Edge::Pressed || (power == Edge::Released && hw.power.toggle)) {
            const bool active = isOn() || startPending;
            const bool on = hw.power.toggle ? power == Edge::Pressed : !active;
            if (on && state == State::Standby) {
                powerOn(now);
            } else if (!on && active) {
                powerOff(now);
            }
        }
        if (steam != Edge::None) {
            steamEdge(steam, now);
        }
        if (brewing == Edge::Pressed) {
            brewPressed(now);
        } else if (brewing == Edge::Released) {
            brewReleased(now);
        }
        if (pressPending && now - pressMs >= kLongPressMs) {
            pressPending = false;
            if (regulating() || state == State::Cooldown) {
                startFlush(now, true);
            }
        }
    }

    // --- Autotune ---

    /// Die Silvia E schaltet nach 30 min ab. Darum darf Autotune nach einem Neustart mit warmer Maschine
    /// sofort beginnen, statt auf die vorsichtig geschaetzte Gruppe zu warten.
    bool canTune() const {
        return (state == State::Soaking || state == State::Ready) && thermal.valid() &&
               (thermal.startedWarm() || thermal.groupMissingK() <= kTuneMaxGroupMissingK) &&
               std::fabs(thermal.filteredRawC() - thermal.brewSetC() - s.sensorOffsetC) <= kTuneMaxErrorK;
    }

    void startTune(uint32_t now) {
        activityMs = now;
        thermal.clearReady();
        tune.start(thermal.brewSetC() + s.sensorOffsetC, thermal.filteredRawC(), s.plant);
        st.tuneError = 0;
        state = State::Autotune;
    }

    void stopTune(uint32_t now) {
        tune.abort();
        thermal.enterBrew(false);
        resume(now);
    }

    float stepTune(uint32_t now) {
        activityMs = now;
        if (!thermal.valid()) {
            return 0;
        }
        const float out = tune.step(thermal.filteredRawC(), thermal.slope(), dtS);
        if (tune.running()) {
            return out;
        }
        if (tune.error() == TuneError::None) {
            const Settings before = s;
            s.pid = tune.gains();
            s.plant = tune.plant();
            sanitize(s);
            thermal.settingsChanged(before);
            settingsDirty = true;
        }
        thermal.enterBrew(false);
        resume(now);
        return 0;
    }

    // --- Ein Schritt ---

    void advance(uint32_t now) {
        switch (state) {
            case State::Brewing:
                if (shotDone(now)) {
                    finishShot(now);
                }
                break;
            case State::Flushing:
                if (brew.elapsedMs(now) >= flushLimitMs) {
                    resume(now);
                }
                break;
            case State::Backflush:
                if (!backflush.step(now)) {
                    resume(now);
                }
                break;
            case State::Steam:
                if (now - steamSinceMs >= kSteamLimitMs) {
                    endSteam(now);
                }
                break;
            case State::Cooldown:
                if (thermal.valid() && thermal.cooledDown()) {
                    cooling = false;
                    thermal.enterBrew(false);
                    state = State::Heating;
                }
                break;
            default:
                break;
        }
    }

    bool mayTimeOut() const {
        return regulating() || state == State::Cooldown || state == State::Steam ||
               (state == State::Backflush && backflush.waiting());
    }

    uint32_t standbyMs() const { return static_cast<uint32_t>(s.standbyMin * 60000); }

    /// Pumpe und Ventil folgen in jedem Schritt allein aus dem Zustand; Grundstellung ist aus.
    void drivePump(uint32_t now) {
        pump = valve = false;
        if (state == State::Brewing) {
            valve = true;
            pump = brew.phase(now) != BrewPhase::Pause;
        } else if (state == State::Flushing || (state == State::Backflush && backflush.filling())) {
            pump = valve = true;
        }
    }

    float heaterDemand(uint32_t now) {
        switch (state) {
            case State::Heating:
            case State::Soaking:
            case State::Ready:
                return thermal.brew(false, false, true, dtS);
            case State::Backflush:
                return thermal.brew(false, false, false, dtS);
            case State::Brewing:
            case State::Flushing:
                return thermal.brew(true, pump, false, dtS);
            case State::Steam:
                return thermal.steam(dtS);
            case State::Autotune:
                return stepTune(now);
            default:
                return 0;
        }
    }

    void resolveRegulating() {
        if (state == State::Steam) {
            thermal.updateSteamReady();
        } else if (regulating()) {
            thermal.updateBrewReady(dtS);
            state = thermal.heatingUp() ? State::Heating : thermal.ready() ? State::Ready : State::Soaking;
        } else {
            thermal.clearReady();
        }
    }

    Outputs step(const Inputs& inputs, uint32_t now) {
        dtS = stepped ? std::min(static_cast<float>(now - lastStepMs) / 1000, 1.0f) : kStepMs / 1000.0f;
        stepped = true;
        lastStepMs = now;
        in = inputs;
        in.tempValid = in.tempValid && std::isfinite(in.tempC);
        in.weightValid = in.weightValid && std::isfinite(in.weightG);

        noTempS = in.tempValid ? 0 : noTempS + dtS;
        validS = in.tempValid ? std::min(validS + dtS, 3600.0f) : 0;
        thermal.measure(in.tempValid, in.tempC, drawing() && pump, dtS);
        supervise(now);
        if (state != State::Unconfigured) {
            resolveStart(now);
            handleSwitches(now);
            advance(now);
            if (s.standbyEnabled && mayTimeOut() && now - activityMs >= standbyMs()) {
                powerOff(now);
            }
        }
        heldAfterShot = heldAfterShot && brewSwitch.on();
        trackShot(now);
        drivePump(now);

        heaterPct = 0;
        if (thermal.valid()) {
            const float demand = heaterDemand(now);
            heaterPct = demand > 0 ? std::min(demand, 100.0f) : 0; // NaN => 0
            resolveRegulating();
            learnCoast();
        }
        return publish(now);
    }

    void supervise(uint32_t now) {
        if (state == State::Unconfigured || state == State::Fault) {
            return;
        }
        const bool steaming = state == State::Steam && thermal.filteredRawC() > 100;
        const Fault f = guard.update(
            {in.tempValid, in.tempC, thermal.slope(), heaterPct, drawing() && pump, steaming, dtS});
        if (f != Fault::None) {
            enterFault(f, now);
        }
    }

    void learnCoast() {
        float coast = 0;
        if (thermal.takeLearnedCoast(coast) && changedEnough(coast, s.coastS, 0.2f)) {
            s.coastS = coast;
            settingsDirty = true;
        }
    }

    BrewPhase phaseNow(uint32_t now) const {
        if (state == State::Brewing) {
            return brew.phase(now);
        }
        const bool waiting = heldAfterShot && (regulating() || state == State::Cooldown);
        return waiting ? BrewPhase::Done : BrewPhase::Idle;
    }

    Outputs publish(uint32_t now) {
        st.state = state;
        st.fault = fault;
        st.phase = phaseNow(now);
        // Im Dampfbetrieb zaehlt der Rohwert, sonst der korrigierte.
        const bool steam = state == State::Steam;
        if (noTempS > kSensorTimeoutS) {
            st.tempC = st.rawC = std::numeric_limits<float>::quiet_NaN();
        } else {
            st.tempC = steam ? thermal.filteredRawC() : thermal.brewC();
            st.rawC = in.tempValid ? in.tempC : st.rawC;
        }
        st.brewSetC = thermal.brewSetC();
        st.setC = !isOn() ? 0 : steam ? s.steamTempC : thermal.boilerSetC();
        st.groupC = thermal.groupC();
        st.warmth = thermal.warmth();
        st.heaterPct = heaterPct;
        const bool controlled = isOn() && state != State::Autotune && state != State::Cooldown;
        const PidTerms terms = controlled ? thermal.terms() : PidTerms{};
        st.p = terms.p;
        st.i = terms.i;
        st.d = terms.d;
        st.ff = terms.ff;
        st.on = isOn();
        st.ready = isOn() && thermal.ready();
        st.etaS = regulating() && thermal.valid() ? thermal.etaS() : -1;
        st.scaleConnected = s.scale.enabled && in.scaleConnected;
        if (st.scaleConnected && in.weightValid) {
            st.weightG = in.weightG;
        } else if (!st.scaleConnected) {
            st.weightG = 0;
        }
        st.standbyS = -1;
        if (s.standbyEnabled && isOn()) {
            const uint32_t used = now - activityMs;
            st.standbyS = used < standbyMs() ? static_cast<int>((standbyMs() - used) / 1000) : 0;
        }
        const bool tuning = state == State::Autotune;
        st.tuneCycle = tuning ? tune.cycle() : 0;
        st.tuneCycles = tuning ? Autotune::kCycles : 0;
        st.tuneError = static_cast<uint8_t>(tune.error());
        st.backflushCycle = state == State::Backflush ? backflush.cycle() : 0;

        Outputs out;
        out.heaterPct = heaterPct;
        out.pump = pump && valve;
        out.valve = valve;
        out.pattern = st.ready ? LampPattern::Ready : LampPattern::Plain;
        out.scale = action;
        action = ScaleAction::None;
        return out;
    }

    // --- Befehle ---

    bool clearFault() {
        const bool heat = fault == Fault::OverTemp || fault == Fault::HeaterStuck;
        // Nach einer Sensorluecke beginnt die Steigung bei 0 und sagt erst nach einigen Sekunden etwas aus.
        const bool rising = fault == Fault::HeaterStuck && (thermal.slope() > kStuckClearSlope || validS < kStuckClearValidS);
        const bool blocked = !in.tempValid || (heat && in.tempC >= kOverTempClearC) || rising;
        if (state != State::Fault || blocked) {
            return false;
        }
        fault = Fault::None;
        guard.reset();
        state = State::Standby;
        return true;
    }

    bool command(Command cmd, uint32_t now) {
        if (state == State::Unconfigured) {
            return false;
        }
        switch (cmd) {
            case Command::PowerOn:
                if (state == State::Standby) {
                    powerOn(now);
                }
                return isOn() || startPending;
            case Command::PowerOff:
                if (isOn() || startPending) {
                    powerOff(now);
                }
                return true;
            case Command::SteamOn:
                if (regulating() || state == State::Cooldown) {
                    startSteam(now);
                }
                return state == State::Steam;
            case Command::SteamOff:
                endSteam(now);
                return true;
            case Command::BackflushStart:
                if (!regulating() || !hw.brew.enabled || thermal.tooHotToBrew()) {
                    return state == State::Backflush;
                }
                activityMs = now;
                pressPending = false;
                backflush.arm(s.backflushCycles, s.backflushFillS, s.backflushFlushS, now);
                state = State::Backflush;
                return true;
            case Command::BackflushStop:
                if (state == State::Backflush) {
                    resume(now);
                }
                return true;
            case Command::AutotuneStart:
                if (state == State::Autotune) {
                    return true;
                }
                if (!canTune()) {
                    return false;
                }
                startTune(now);
                return true;
            case Command::AutotuneStop:
                if (state == State::Autotune) {
                    stopTune(now);
                }
                return true;
            case Command::ClearFault:
                return clearFault();
            case Command::Tare:
                if (!s.scale.enabled || !in.scaleConnected || action != ScaleAction::None) {
                    return false;
                }
                action = ScaleAction::Tare;
                return true;
        }
        return false;
    }

    void update(const Settings& settings) {
        const Settings before = s;
        s = clean(settings);
        // Das Gelernte galt fuer die andere Richtung, ausser es kommt passend mit (Sicherung wiederherstellen).
        if (s.grinder.finerIsLower != before.grinder.finerIsLower && s.grinder.slope == before.grinder.slope &&
            s.grinder.trust == before.grinder.trust) {
            s.grinder.slope = s.grinder.trust = 0;
        }
        if (s.lastOn != before.lastOn) {
            s.lastOn = before.lastOn;
            settingsDirty |= s.powerOn == PowerOn::Restore;
        }
        if (s.standbyEnabled != before.standbyEnabled || s.standbyMin != before.standbyMin) {
            activityMs = lastStepMs;
        }
        thermal.settingsChanged(before);
    }
};

Machine::Machine(const Settings& settings) : impl_(std::make_unique<Impl>(settings)) {}
Machine::~Machine() = default;

void Machine::begin(uint32_t nowMs, bool allowAutoStart) {
    Impl& m = *impl_;
    m.lastStepMs = nowMs;
    m.activityMs = nowMs;
    if (!m.hw.confirmed) {
        m.state = m.st.state = State::Unconfigured;
        return;
    }
    const bool wanted = m.s.powerOn == PowerOn::Heat || (m.s.powerOn == PowerOn::Restore && m.s.lastOn);
    m.state = State::Standby;
    if (allowAutoStart && wanted) {
        m.startPending = m.autoStart = true;
    } else {
        m.setLastOn(false);
    }
    m.st.state = m.state;
}

Outputs Machine::step(const Inputs& in, uint32_t nowMs) {
    return impl_->step(in, nowMs);
}

bool Machine::command(Command cmd, uint32_t nowMs) {
    Impl& m = *impl_;
    const bool accepted = m.command(cmd, nowMs);
    // Der neue Zustand soll sofort sichtbar sein, nicht erst nach dem naechsten Schritt.
    m.st.state = m.state;
    m.st.fault = m.fault;
    m.st.on = m.isOn();
    return accepted;
}

void Machine::recall(const Warmth& last) {
    impl_->thermal.recall(last);
}

void Machine::updateSettings(const Settings& settings) {
    impl_->update(settings);
}

const Settings& Machine::settings() const {
    return impl_->s;
}

bool Machine::takeSettingsChanged() {
    const bool changed = impl_->settingsDirty;
    impl_->settingsDirty = false;
    return changed;
}

bool Machine::takeShot(Shot& out) {
    if (!impl_->shotReady) {
        return false;
    }
    impl_->shotReady = false;
    out = impl_->finished;
    return true;
}

const Status& Machine::status() const {
    return impl_->st;
}

} // namespace silvia
