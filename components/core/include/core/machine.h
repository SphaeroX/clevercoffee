// Zustandsautomat der Maschine: Regelung, Bezug, Dampf, Sicherheit.
// Aufruf von step() alle kStepMs aus genau einer Task; keine Sperren, kein Heap.
#pragma once

#include "core/types.h"

#include <memory>

namespace silvia {

constexpr uint32_t kStepMs = 200;

enum class Command : uint8_t {
    PowerOn, PowerOff, SteamOn, SteamOff, BackflushStart, BackflushStop,
    AutotuneStart, AutotuneStop, ClearFault, Tare
};

class Machine {
  public:
    explicit Machine(const Settings& settings);
    ~Machine();
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;

    /// allowAutoStart=false nach Absturz/Watchdog-Reset: bleibt im Standby.
    void begin(uint32_t nowMs, bool allowAutoStart);
    /// Waermestand vor dem Ausschalten, vor dem ersten step().
    void recall(const Warmth& last);
    Outputs step(const Inputs& in, uint32_t nowMs);
    /// false = im aktuellen Zustand nicht erlaubt.
    bool command(Command cmd, uint32_t nowMs);

    /// Uebernimmt neue Einstellungen stossfrei (Hardwareaenderungen brauchen einen Neustart).
    void updateSettings(const Settings& settings);
    /// Enthaelt auch selbst gelernte Werte (coastS, pid/plant nach Autotune, lastOn).
    const Settings& settings() const;
    /// true genau einmal, nachdem die Maschine ihre Einstellungen selbst geaendert hat.
    bool takeSettingsChanged();
    /// true genau einmal nach jedem abgeschlossenen Bezug (>= 5 s).
    bool takeShot(Shot& out);

    const Status& status() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace silvia
