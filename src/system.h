#pragma once

namespace silvia::system {

/// Klartext zum letzten Neustart.
const char* resetReason();
/// true nur nach echtem Einschalten. Nach Absturz, Watchdog, Unterspannung,
/// Update oder Neustart per Web bleibt die Maschine im Standby.
bool freshPowerOn();
/// Schaltet die Ausgaenge ab, sichert Einstellungen und startet neu; die HTTP-Antwort geht vorher noch raus.
/// Vorher muss control::suspend() erfolgreich gewesen sein.
void restartSoon();

} // namespace silvia::system
