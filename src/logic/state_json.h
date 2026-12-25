// Live-Zustand als JSON und die zugehoerigen Namen der HTTP-API.
#pragma once

#include "core/types.h"

#include <string>

namespace silvia {

class JsonWriter;

struct LiveState {
    Status status;
    const char* scaleLink = "off";
    const char* bean = "";
    uint32_t shotSeq = 0;
    uint32_t revision = 0;   // aendert sich mit jeder Einstellung
    bool storageOk = true;
};

const char* stateName(State state);
const char* faultName(Fault fault);
const char* phaseName(BrewPhase phase);
std::string stateJson(const LiveState& live);
/// Feld "advice": eine Mahlgrad-Empfehlung je Bohne. `shots`: neuester zuerst.
void writeAdvice(JsonWriter& w, const Settings& settings, const Shot* shots, size_t count);

} // namespace silvia
