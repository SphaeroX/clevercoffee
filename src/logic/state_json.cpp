#include "state_json.h"

#include "json_writer.h"

#include "core/grind.h"

namespace silvia {

const char* stateName(State state) {
    switch (state) {
    case State::Unconfigured: return "unconfigured";
    case State::Standby: return "standby";
    case State::Heating: return "heating";
    case State::Soaking: return "soaking";
    case State::Ready: return "ready";
    case State::Brewing: return "brewing";
    case State::Flushing: return "flushing";
    case State::Steam: return "steam";
    case State::Cooldown: return "cooldown";
    case State::Backflush: return "backflush";
    case State::Autotune: return "autotune";
    case State::Fault: break;
    }
    return "fault";
}

const char* faultName(Fault fault) {
    switch (fault) {
    case Fault::None: return "none";
    case Fault::Sensor: return "sensor";
    case Fault::OverTemp: return "overtemp";
    case Fault::NoHeat: return "noheat";
    case Fault::HeaterStuck: return "heaterstuck";
    case Fault::HeatTimeout: break;
    }
    return "heattimeout";
}

const char* phaseName(BrewPhase phase) {
    switch (phase) {
    case BrewPhase::Idle: return "idle";
    case BrewPhase::Preinfusion: return "preinfusion";
    case BrewPhase::Pause: return "pause";
    case BrewPhase::Extraction: return "extraction";
    case BrewPhase::Done: break;
    }
    return "done";
}

std::string stateJson(const LiveState& live) {
    const Status& s = live.status;
    JsonWriter w;
    w.beginObject()
        .string("state", stateName(s.state))
        .string("fault", faultName(s.fault))
        .string("phase", phaseName(s.phase))
        .fixed("temp", s.tempC, 2)
        .fixed("raw", s.rawC, 2)
        .fixed("set", s.setC, 1)
        .fixed("brewSet", s.brewSetC, 1)
        .fixed("group", s.groupC, 1)
        .fixed("power", s.heaterPct, 1)
        .fixed("p", s.p, 2)
        .fixed("i", s.i, 2)
        .fixed("d", s.d, 2)
        .fixed("ff", s.ff, 2)
        .boolean("on", s.on)
        .boolean("ready", s.ready)
        .integer("eta", s.etaS)
        .fixed("shot", s.shotS, 1)
        .string("scale", live.scaleLink)
        .fixed("weight", s.weightG, 1)
        .fixed("shotWeight", s.shotG, 1)
        .fixed("flow", s.flowGs, 2)
        .integer("standby", s.standbyS)
        .integer("tuneCycle", s.tuneCycle)
        .integer("tuneCycles", s.tuneCycles)
        .integer("tuneError", s.tuneError)
        .integer("backflushCycle", s.backflushCycle)
        .string("bean", live.bean)
        .integer("shotSeq", live.shotSeq)
        .integer("rev", live.revision)
        .boolean("storageOk", live.storageOk)
        .endObject();
    return w.take();
}

void writeAdvice(JsonWriter& w, const Settings& settings, const Shot* shots, size_t count) {
    static constexpr const char* kHints[] = {"none", "check", "fits", "finer", "coarser"};
    w.beginArray("advice");
    for (int i = 0; i < settings.beanCount; ++i) {
        const GrindAdvice a = adviseGrind(settings.beans[i], settings.grinder, shots, count);
        w.beginObject()
            .string("hint", kHints[static_cast<size_t>(a.hint)])
            .fixed("seconds", a.seconds, 1)
            .number("grind", a.grind)
            .integer("shots", a.shots)
            .endObject();
    }
    w.endArray();
}

} // namespace silvia
