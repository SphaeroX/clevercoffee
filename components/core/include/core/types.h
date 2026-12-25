// Gemeinsame Datentypen. Reines C++, keine ESP-IDF-Abhaengigkeit (auf dem PC testbar).
#pragma once

#include <cstdint>
#include <limits>

namespace silvia {

enum class SensorType : uint8_t { Tsic306 = 0, Ds18b20 = 1 };

struct SwitchConfig {
    bool enabled = false;
    bool toggle = true;          // false = Taster
    bool normallyClosed = false;
};

/// Verdrahtung. `confirmed == false` => alle Ausgaenge bleiben hochohmig, es wird nie geheizt.
struct HardwareConfig {
    bool confirmed = false;
    SensorType sensor = SensorType::Tsic306;
    bool heaterActiveHigh = true;
    bool pumpActiveHigh = true;
    bool valveActiveHigh = true;
    SwitchConfig brew{true, true, false};
    SwitchConfig steam{true, true, false};
    SwitchConfig power{false, true, false};
};

enum class Species : uint8_t { Arabica = 0, Robusta = 1, Blend = 2 };
enum class Roast : uint8_t { Light = 0, Medium = 1, Dark = 2 };

constexpr int kMaxBeans = 8;
constexpr float kMaxGrind = 500;

struct Bean {
    char name[32] = "Meine Bohne";
    Species species = Species::Arabica;
    Roast roast = Roast::Medium;
    float tempC = 0;        // 0 = Empfehlung aus Sorte und Roestung
    float preinfuseS = 0;   // 0 = keine Praeinfusion
    float pauseS = 0;
    float targetS = 0;      // 0 = kein Stopp nach Zeit
    float targetG = 0;      // 0 = kein Stopp nach Gewicht (braucht die Waage)
    float doseG = 18;       // Kaffeepulver im Sieb
    float goalS = 0;        // Zielzeit der Extraktion fuer die Mahlgrad-Empfehlung, 0 = aus Roestung und Verhaeltnis
    float grind = 0;        // eingestellter Mahlgrad auf der Skala der Muehle, 0 = nicht eingetragen
};

// Die Standardwerte von Regler, Strecke und coastS gelten fuer genau diese Silvia E mit TSIC 306 oben am Boiler.
// Grundlage sind Messungen vom 23.12.2026: Strecke aus Autotune, Regler und coastS aus einem daran angepassten Modell.

/// Reglerparameter; Leistung in Prozent (0..100), Zeiten in Sekunden.
struct PidGains {
    float kp = 6.0f;   // %/K
    float ti = 280.0f; // s, 0 = kein I-Anteil
    float td = 20.0f;  // s
};

/// Streckenmodell: dT/dt = gain * u(t - delay) - loss * (T - ambient)
struct PlantModel {
    bool valid = true;      // an der Maschine gemessen
    float gain = 0.00419f;  // K/s je Prozent
    float delay = 38.7f;    // s, effektive Totzeit
    float loss = 0.000237f; // 1/s
    float ambient = 22.0f;  // degC
};

struct ScaleConfig {
    bool enabled = true;
    bool autoTare = true;     // beim Start des Bezugs tarieren
    bool timer = true;        // Timer der Waage mitlaufen lassen
    float lagS = 1.2f;        // Nachlaufzeit: so lange fliesst es nach dem Stopp rechnerisch noch weiter
    bool learnLag = true;     // Nachlaufzeit nach jedem Bezug nachlernen
    char address[18] = "";    // gemerkte Waage, leer = erste passende
    char name[24] = "";
};

/// Skala der Muehle und was ueber sie gelernt wurde, siehe grind.h.
struct Grinder {
    float step = 1;            // kleinste Verstellung auf der Skala
    bool finerIsLower = true;  // kleinere Zahl = feiner
    float slope = 0;           // gemessen: Aenderung von ln(Zeit) je Einheit feiner
    float trust = 0;           // Gewicht dieser Messungen (1/Varianz), 0 = noch nichts gelernt
    uint32_t since = 0;        // Bezuege bis zu dieser Nummer stammen von einer anderen Muehle
};

enum class LampMode : uint8_t { Off = 0, Once = 1, Continuous = 2 };
enum class PowerOn : uint8_t { Standby = 0, Heat = 1, Restore = 2 };

/// Waermestand der Maschine; wird gespeichert, um nach dem Einschalten die Gruppe richtig einzuschaetzen.
struct Warmth {
    float boilerC = std::numeric_limits<float>::quiet_NaN();
    float groupC = std::numeric_limits<float>::quiet_NaN();
};

constexpr float kMaxDelayS = 45;     // groesste zulaessige Verzoegerung der Strecke

struct Settings {
    HardwareConfig hw;
    Bean beans[kMaxBeans];
    uint8_t beanCount = 1;
    uint8_t activeBean = 0;

    PidGains pid;
    PlantModel plant;
    float sensorOffsetC = 0;      // Anzeige = Sensor - Offset (nicht im Dampfmodus)
    float steamTempC = 120;
    float brewBoostPct = 45;      // Vorsteuerung waehrend des Bezugs
    float warmupBoostC = 0;       // Boiler beim Durchwaermen so viel waermer fahren
    float groupTauMin = 6;        // Zeitkonstante der Bruehgruppe
    float coastS = 30;            // gelernte Vorhaltezeit beim Aufheizen
    float readyBandK = 0.5f;      // "Bereit" bis zu dieser Abweichung vom Sollwert

    LampMode lamp = LampMode::Continuous;
    PowerOn powerOn = PowerOn::Standby;
    bool lastOn = false;          // fuer PowerOn::Restore
    bool standbyEnabled = true;
    float standbyMin = 35;

    ScaleConfig scale;
    Grinder grinder;

    uint8_t backflushCycles = 5;
    float backflushFillS = 5;
    float backflushFlushS = 10;
};

/// Bringt alle Werte in zulaessige Grenzen (NaN/Inf => Standardwert). true, wenn etwas geaendert wurde.
bool sanitize(Settings& s);

/// Empfohlene Bruehtemperatur aus Sorte und Roestung.
float recommendedTemp(Species species, Roast roast);
/// Zielzeit der Extraktion in Sekunden ab Pumpenstart, ohne Praeinfusion und Pause: eigener Wert oder berechnet.
float goalTime(const Bean& bean);
/// Tatsaechlicher Sollwert der Bohne (eigener Wert oder Empfehlung).
float beanTemp(const Bean& bean);

enum class State : uint8_t {
    Unconfigured, Standby, Heating, Soaking, Ready, Brewing, Flushing,
    Steam, Cooldown, Backflush, Autotune, Fault
};

/// HeaterStuck: der Boiler wird waermer, obwohl die Heizung aus sein soll (Relais klebt).
enum class Fault : uint8_t { None, Sensor, OverTemp, NoHeat, HeatTimeout, HeaterStuck };

/// Done: Bezug von selbst beendet, der Kippschalter steht noch auf "ein".
enum class BrewPhase : uint8_t { Idle, Preinfusion, Pause, Extraction, Done };

/// Lampenmuster; die Heizlampe haengt parallel zur Heizung.
enum class LampPattern : uint8_t { Plain, Ready };

struct Inputs {
    bool tempValid = false;   // frischer, plausibler Messwert
    float tempC = 0;          // Rohwert des Sensors
    bool brewSwitch = false;  // entprellt, true = betaetigt
    bool steamSwitch = false;
    bool powerSwitch = false;
    bool scaleConnected = false;
    bool weightValid = false; // Messwert juenger als 1 s
    float weightG = 0;
};

/// Einmaliger Auftrag an die Waage, nur in dem Schritt gesetzt, in dem er entsteht.
enum class ScaleAction : uint8_t { None, BrewStart, BrewStop, Tare };

struct Outputs {
    float heaterPct = 0;      // 0..100
    bool pump = false;
    bool valve = false;
    LampPattern pattern = LampPattern::Plain;
    ScaleAction scale = ScaleAction::None;
};

struct Shot {
    uint32_t seq = 0;
    int64_t unixTime = 0;     // 0 = Uhrzeit unbekannt (setzt die Plattform)
    float seconds = 0;
    float extractS = 0;       // davon Extraktion, ohne Praeinfusion und Pause
    float startC = 0;
    float minC = 0;
    float setC = 0;
    float grams = 0;          // 0 = ohne Waage
    float doseG = 0;          // ab hier: Vorgaben der Bohne bei diesem Bezug
    float targetG = 0;
    float goalS = 0;
    float grind = 0;
    char bean[32] = "";
};

struct Status {
    State state = State::Standby;
    Fault fault = Fault::None;
    BrewPhase phase = BrewPhase::Idle;
    // NaN, solange es keinen Messwert gibt oder seit mehr als 5 s keiner mehr kam.
    float tempC = std::numeric_limits<float>::quiet_NaN(); // korrigierte Temperatur
    float rawC = std::numeric_limits<float>::quiet_NaN();
    float setC = 0;           // aktueller Regel-Sollwert, 0 = Maschine aus
    float brewSetC = 0;       // Sollwert der aktiven Bohne
    float groupC = 0;         // GESCHAETZTE Temperatur der Bruehgruppe
    Warmth warmth;            // zum Speichern, NaN vor dem ersten Messwert
    float heaterPct = 0;
    float p = 0, i = 0, d = 0, ff = 0;
    bool on = false;
    bool ready = false;
    int etaS = -1;            // Sekunden bis bereit, -1 = unbekannt
    float shotS = 0;          // laufender oder letzter Bezug
    bool scaleConnected = false;
    float weightG = 0;        // aktuelle Anzeige der Waage
    float shotG = 0;          // Gewicht im laufenden oder letzten Bezug
    float flowGs = 0;         // geglaetteter Fluss
    int standbyS = -1;        // Restzeit, -1 = aus
    int tuneCycle = 0;
    int tuneCycles = 0;
    uint8_t tuneError = 0;    // 0 = ok, siehe autotune.h
    int backflushCycle = 0;
};

} // namespace silvia
