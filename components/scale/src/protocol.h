// Protokolle der Bluetooth-Waagen: Namen, UUIDs, Befehle und Dekoder. Ohne ESP-IDF, auf dem PC testbar.
#pragma once

#include <cstddef>
#include <cstdint>

namespace silvia::scale {

enum class Type : uint8_t {
    None,
    AcaiaOld,    // Lunar bis 2020
    AcaiaNew,    // Lunar 2021, Pyxis, Pearl S, Cinco
    Generic,     // Bookoo-Format unter Dienst ff10
    Bookoo,      // Themis Mini und Ultra
    Decent,      // Decent Scale, Half Decent Scale, EspressiScale
    WeighMyBru,
    Felicita
};

/// Prueft den Geraetenamen (Anfang, ohne Gross-/Kleinschreibung).
bool supportedName(const char* name);

/// Liest den Namen aus rohen Advertising-Daten. Laenge 0 = kein Name enthalten.
size_t advertisedName(const uint8_t* data, size_t len, char* out, size_t outSize);

/// "aa:bb:cc:dd:ee:ff" <-> Zahl; 0 = leer oder ungueltig.
uint64_t parseMac(const char* text);
void formatMac(uint64_t mac, char out[18]);

struct Decoded {
    bool frame = false;    // mindestens ein gueltiges Paket der Waage
    bool weight = false;   // darin ein Gewicht
    float grams = 0;
};

/// Setzt Pakete aus Benachrichtigungen zusammen, prueft Laenge und Pruefsumme und
/// findet nach Stoerungen den naechsten Paketanfang wieder.
class Decoder {
  public:
    void reset(Type type);
    Decoded feed(const uint8_t* data, size_t len);

  private:
    static constexpr size_t kBuffer = 96;
    void drain(Decoded& out);
    size_t takeFrame(Decoded& out);

    Type type_ = Type::None;
    uint8_t buf_[kBuffer] = {};
    size_t len_ = 0;
};

enum class Cmd : uint8_t { Identify, Subscribe, Heartbeat, Tare, TimerStart, TimerStop, TimerReset, TareAndStart };

struct Packet {
    uint8_t data[20];
    uint8_t len = 0;
};

/// false = diese Waage kennt den Befehl nicht. `counter` nutzt nur das Tara der Decent-Waage.
bool buildCommand(Type type, Cmd cmd, uint8_t counter, Packet& out);

/// Abstand der Lebenszeichen, 0 = nicht noetig.
uint32_t heartbeatMs(Type type);
/// Mindestabstand zwischen zwei Befehlen.
uint32_t commandGapMs(Type type);

/// 128-Bit-UUID, niederwertigstes Byte zuerst (wie NimBLE).
struct Uuid {
    uint8_t b[16];
    bool operator==(const Uuid&) const = default;
};
Uuid uuid16(uint16_t value);
Uuid uuid128(const char* text);

/// Erkennt den Waagentyp an den gefundenen Characteristics.
class ProfileMatcher {
  public:
    struct Match {
        Type type = Type::None;
        uint16_t notifyHandle = 0;
        uint16_t notifyEnd = 0;     // letztes Handle des Dienstes
        uint16_t writeHandle = 0;
        bool writeNoResponse = true;
    };

    void reset();
    void add(const Uuid& service, const Uuid& characteristic, uint16_t handle, uint16_t serviceEnd,
             bool canNotify, bool canWrite, bool canWriteNoResponse);
    Match result() const;

  private:
    static constexpr int kProfiles = 7;
    Match found_[kProfiles];
};

} // namespace silvia::scale
