// Regeltask: einziger Benutzer von silvia::Machine. Andere Tasks reden nur ueber diese Funktionen mit ihr.
#pragma once

#include "core/machine.h"
#include "logic/app_config.h"

#include <cstdint>

namespace silvia::control {

enum class Result : uint8_t {
    Ok,
    Rejected,   // im aktuellen Zustand nicht erlaubt
    Conflict,   // Einstellungen wurden inzwischen geaendert
    Busy        // Regeltask hat nicht rechtzeitig geantwortet
};

/// Startet die Regelung. allowAutoStart=false laesst die Maschine im Standby.
/// `last`: Waermestand vor dem Ausschalten, NaN = unbekannt.
void begin(const AppConfig& config, bool allowAutoStart, const Warmth& last = {});

Status status();

/// Kopie der Einstellungen; `revision` fuer applyConfig().
AppConfig config(uint32_t* revision = nullptr);
/// Uebernimmt Einstellungen, falls `revision` noch aktuell ist.
Result applyConfig(const AppConfig& config, uint32_t revision);

Result command(Command cmd);
Result forgetScale();
/// Traegt nach, auf welchem Mahlgrad die Muehle bei einem Bezug stand (0 = unbekannt), und wertet ihn neu aus.
/// Rejected: Den Bezug gibt es nicht mehr.
Result correctGrind(uint32_t seq, float grind);
/// Loescht einen Bezug. War es der neueste, wird auch das daraus Gelernte zurueckgenommen (nicht nach einem Neustart).
/// Rejected: Den Bezug gibt es nicht mehr.
Result deleteShot(uint32_t seq);

/// Uebernimmt Einstellungen und haelt im selben Schritt die Maschine an (wie suspend(false)), fuer eine geaenderte
/// Verdrahtung. Danach entweder neu starten oder mit resume() den alten Stand wiederherstellen.
/// Rejected: Es laeuft ein Vorgang, nichts wurde geaendert.
Result applyAndHold(const AppConfig& config, uint32_t revision);

/// Haelt die Ablaufsteuerung an und schaltet alle Ausgaenge aus.
/// standbyOnly: nur aus dem Standby (Update), sonst aus jedem Zustand ohne laufenden Vorgang (Neustart).
Result suspend(bool standbyOnly);
/// Nach einem Fehlschlag: Neustart der Ablaufsteuerung im Standby, mit den Einstellungen von vor applyAndHold().
void resume();

struct Health {
    uint32_t steps = 0;
    uint32_t missedDeadlines = 0;
    uint32_t maxStepUs = 0;
};
Health health();

} // namespace silvia::control
