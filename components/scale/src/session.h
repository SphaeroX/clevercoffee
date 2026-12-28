// Ablauf der Verbindung: suchen, verbinden, einrichten, Befehle, Lebenszeichen, Zeitgrenzen, Wiederanlauf.
// Ohne ESP-IDF; alle Aufrufe kommen aus einer einzigen Task.
#pragma once

#include "protocol.h"

namespace silvia::scale {

struct Address {
    uint64_t mac = 0;
    uint8_t type = 0;
};

/// Funkseite. Kein Aufruf wartet auf die Gegenstelle; Ergebnisse kommen ueber Session::on...().
class Radio {
  public:
    virtual ~Radio() = default;
    virtual bool startScan(bool fast) = 0;
    virtual void stopScan() = 0;
    virtual bool connect(const Address& address) = 0;
    virtual void cancelConnect() = 0;
    virtual bool prepare() = 0;    // Dienste suchen, Typ erkennen, Benachrichtigungen einschalten
    virtual bool write(const Packet& packet) = 0;
    virtual void disconnect() = 0;
    virtual void reset() = 0;      // Funkstapel neu starten, danach wieder onReady(true)
};

class Session {
  public:
    enum class State : uint8_t { Down, Idle, Scanning, Connecting, Preparing, Online, Closing };

    explicit Session(Radio& radio) : radio_(radio) {}

    /// Beim Abschalten geht ein wartender Timerstopp noch hinaus, alles andere endet sofort.
    void setActive(uint32_t now, bool active);
    /// 0 = erste passende Waage. Vergessen trennt die Verbindung und uebergeht diese Waage kurz.
    void setPreferred(uint32_t now, uint64_t mac);
    void tare(uint32_t now);
    void startTimer(uint32_t now);
    void stopTimer(uint32_t now);
    void tick(uint32_t now);

    void onReady(uint32_t now, bool ready);
    void onAdvertisement(uint32_t now, const Address& address, const char* name);
    void onScanStopped(uint32_t now);
    void onConnected(uint32_t now);
    void onConnectFailed(uint32_t now);
    void onPrepared(uint32_t now, Type type);
    void onPrepareFailed(uint32_t now);
    void onData(uint32_t now, const uint8_t* data, size_t len);
    void onDisconnected(uint32_t now);

    State state() const { return state_; }
    bool active() const { return active_; }
    Type type() const { return type_; }
    const char* name() const { return name_; }
    uint64_t mac() const { return peer_.mac; }
    bool hasWeight() const { return state_ == State::Online && hasWeight_; }
    float grams() const { return grams_; }
    uint32_t weightAt() const { return weightAt_; }

  private:
    struct Queued {
        Cmd cmd;
        uint32_t at;
    };
    static constexpr int kQueue = 12;

    void enter(uint32_t now, State state);
    void scan(uint32_t now, bool fast);
    void connect(uint32_t now, const Address& address, const char* name);
    void close(uint32_t now);
    void waitAndRetry(uint32_t now);
    void enqueue(uint32_t now, Cmd cmd);
    bool stopQueued() const;
    void greet(uint32_t now);
    void runOnline(uint32_t now);
    bool send(uint32_t now, Cmd cmd);

    Radio& radio_;
    State state_ = State::Down;
    uint32_t since_ = 0;
    bool active_ = false;
    uint32_t inactiveAt_ = 0;
    uint64_t preferred_ = 0;

    uint32_t wait_ = 0;
    uint8_t failures_ = 0;
    bool fastScan_ = false;
    uint64_t avoid_ = 0;
    uint32_t avoidAt_ = 0;
    uint32_t avoidFor_ = 0;
    Address candidate_;          // gemerkte Waage gesehen, Name fehlt noch
    uint32_t candidateAt_ = 0;

    Address peer_;
    char name_[24] = "";
    Type type_ = Type::None;
    Decoder decoder_;
    bool hasWeight_ = false;
    float grams_ = 0;
    uint32_t weightAt_ = 0;
    uint32_t frameAt_ = 0;
    uint32_t sentAt_ = 0;
    uint32_t heartbeatAt_ = 0;
    bool greetedAgain_ = false;
    uint8_t tareCounter_ = 0;
    Queued queue_[kQueue] = {};
    int queued_ = 0;
};

} // namespace silvia::scale
