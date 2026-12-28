#include "session.h"

#include <cstring>

namespace silvia::scale {
namespace {

constexpr uint32_t kFastScanMs = 20000;
constexpr uint32_t kSlowScanMs = 60000;      // danach Suche neu starten
constexpr uint32_t kNameWaitMs = 1000;
constexpr uint32_t kConnectTimeoutMs = 8000; // der Funkstapel bricht selbst nach 5 s ab
constexpr uint32_t kPrepareTimeoutMs = 6000;
constexpr uint32_t kCloseTimeoutMs = 6000;
constexpr uint32_t kSilenceMs = 5000;
constexpr uint32_t kGreetAgainMs = 2500;
constexpr uint32_t kFirstWeightMs = 10000;
constexpr uint32_t kCommandMaxAgeMs = 2000;
constexpr uint32_t kRetryMinMs = 1000;
constexpr uint32_t kRetryMaxMs = 30000;
constexpr uint32_t kRetryKnownMs = 5000;     // gemerkte Waage: nicht lange warten lassen
constexpr uint32_t kRetryAfterLossMs = 250;
constexpr uint32_t kForgetMs = 30000;
constexpr uint32_t kFarewellMs = 500;

} // namespace

void Session::enter(uint32_t now, State state) {
    state_ = state;
    since_ = now;
}

void Session::scan(uint32_t now, bool fast) {
    candidate_ = {};
    fastScan_ = fast;
    if (radio_.startScan(fast)) {
        enter(now, State::Scanning);
    } else {
        wait_ = kRetryMinMs;
        enter(now, State::Idle);
    }
}

void Session::connect(uint32_t now, const Address& address, const char* name) {
    radio_.stopScan();
    peer_ = address;
    std::strncpy(name_, name, sizeof name_ - 1);
    name_[sizeof name_ - 1] = '\0';
    hasWeight_ = false;
    enter(now, State::Connecting);
    if (!radio_.connect(address)) waitAndRetry(now);
}

void Session::close(uint32_t now) {
    queued_ = 0;
    enter(now, State::Closing);
    radio_.disconnect();
}

/// Verbindung ist weg oder kam nicht zustande.
void Session::waitAndRetry(uint32_t now) {
    if (!active_) {
        wait_ = 0;
        failures_ = 0;
    } else if (hasWeight_) {
        wait_ = kRetryAfterLossMs;
        failures_ = 0;
    } else {
        wait_ = kRetryMinMs << failures_;
        const uint32_t longest = preferred_ != 0 ? kRetryKnownMs : kRetryMaxMs;
        if (wait_ > longest) wait_ = longest;
        if (failures_ < 5) ++failures_;
        if (preferred_ == 0 && avoid_ != peer_.mac) { // anderen Waagen eine Chance geben
            avoid_ = peer_.mac;
            avoidAt_ = now;
            avoidFor_ = wait_ + 3000;
        }
    }
    queued_ = 0;
    hasWeight_ = false;
    type_ = Type::None;
    enter(now, State::Idle);
}

void Session::setActive(uint32_t now, bool active) {
    if (active == active_) return;
    active_ = active;
    if (active) {
        wait_ = 0;
        failures_ = 0;
        return;
    }
    inactiveAt_ = now;
    switch (state_) {
    case State::Scanning:
        radio_.stopScan();
        wait_ = 0;
        enter(now, State::Idle);
        break;
    case State::Connecting:
        enter(now, State::Closing);
        radio_.cancelConnect();
        break;
    case State::Online:
        if (stopQueued()) break;   // runOnline() trennt, sobald er gesendet ist
        [[fallthrough]];
    case State::Preparing: close(now); break;
    default: break;
    }
}

void Session::setPreferred(uint32_t now, uint64_t mac) {
    if (mac == preferred_) return;
    if (mac == 0) {
        avoid_ = preferred_;
        avoidAt_ = now;
        avoidFor_ = kForgetMs;
    }
    preferred_ = mac;
    candidate_ = {};
    failures_ = 0;
    if (mac != 0 && peer_.mac == mac) return;
    if (state_ == State::Connecting) {
        enter(now, State::Closing);
        radio_.cancelConnect();
    } else if (state_ == State::Preparing || state_ == State::Online) {
        close(now);
    }
}

void Session::enqueue(uint32_t now, Cmd cmd) {
    if (state_ != State::Online || queued_ == kQueue) return;
    queue_[queued_++] = {cmd, now};
}

bool Session::stopQueued() const {
    for (int i = 0; i < queued_; ++i) {
        if (queue_[i].cmd == Cmd::TimerStop) return true;
    }
    return false;
}

void Session::tare(uint32_t now) { enqueue(now, Cmd::Tare); }

void Session::startTimer(uint32_t now) {
    // Bookoo setzt nur einen gestoppten Timer zurueck und startet nur einen zurueckgesetzten.
    // Wartet noch ein Tara, erledigt Bookoo Tara, Nullstellen und Start mit einem Befehl.
    if (type_ == Type::Bookoo && queued_ > 0 && queue_[queued_ - 1].cmd == Cmd::Tare) {
        queue_[queued_ - 1].cmd = Cmd::TareAndStart;
        return;
    }
    if (queued_ + 3 > kQueue) return;
    enqueue(now, Cmd::TimerStop);
    enqueue(now, Cmd::TimerReset);
    enqueue(now, Cmd::TimerStart);
}

void Session::stopTimer(uint32_t now) { enqueue(now, Cmd::TimerStop); }

void Session::greet(uint32_t now) {
    enqueue(now, Cmd::Identify);
    enqueue(now, Cmd::Subscribe);
}

/// true = erledigt (gesendet oder von dieser Waage nicht unterstuetzt).
bool Session::send(uint32_t now, Cmd cmd) {
    Packet packet;
    if (!buildCommand(type_, cmd, tareCounter_, packet)) return true;
    if (!radio_.write(packet)) return false;
    if (cmd == Cmd::Tare) ++tareCounter_;
    sentAt_ = now;
    return true;
}

void Session::runOnline(uint32_t now) {
    if (now - frameAt_ >= kSilenceMs || (!hasWeight_ && now - since_ >= kFirstWeightMs)) {
        close(now);
        return;
    }
    // Nach dem letzten Befehl noch einen Abstand warten, sonst ueberholt ihn die Trennung.
    const bool sent = queued_ == 0 && now - sentAt_ >= commandGapMs(type_);
    if (!active_ && (sent || now - inactiveAt_ >= kFarewellMs)) {
        close(now);
        return;
    }
    if (!hasWeight_ && !greetedAgain_ && now - since_ >= kGreetAgainMs) {
        greetedAgain_ = true;
        greet(now);
    }
    if (now - sentAt_ < commandGapMs(type_)) return;

    while (queued_ > 0) {
        const Queued next = queue_[0];
        const uint32_t before = sentAt_;
        const bool expired = now - next.at >= kCommandMaxAgeMs;
        if (!expired && !send(now, next.cmd)) return; // Sendepuffer voll, naechster Takt
        --queued_;
        std::memmove(queue_, queue_ + 1, sizeof(Queued) * static_cast<size_t>(queued_));
        if (!expired && sentAt_ != before) return;
    }

    const uint32_t beat = heartbeatMs(type_);
    if (beat && now - heartbeatAt_ >= beat && send(now, Cmd::Heartbeat)) heartbeatAt_ = now;
}

void Session::tick(uint32_t now) {
    if (avoid_ && now - avoidAt_ >= avoidFor_) avoid_ = 0;
    const uint32_t elapsed = now - since_;
    switch (state_) {
    case State::Down: break;
    case State::Idle:
        if (active_ && elapsed >= wait_) scan(now, true);
        break;
    case State::Scanning:
        if (candidate_.mac && now - candidateAt_ >= kNameWaitMs) {
            const Address address = candidate_;
            connect(now, address, "");
        } else if (elapsed >= (fastScan_ ? kFastScanMs : kSlowScanMs)) {
            radio_.stopScan();
            scan(now, false);
        }
        break;
    case State::Connecting:
        if (elapsed >= kConnectTimeoutMs) {
            enter(now, State::Closing);
            radio_.cancelConnect();
        }
        break;
    case State::Preparing:
        if (elapsed >= kPrepareTimeoutMs) close(now);
        break;
    case State::Online: runOnline(now); break;
    case State::Closing:
        if (elapsed >= kCloseTimeoutMs) {
            onReady(now, false);
            radio_.reset();
        }
        break;
    }
}

void Session::onReady(uint32_t now, bool ready) {
    if (ready == (state_ != State::Down)) return;
    if (ready) {
        enter(now, State::Idle);
        return;
    }
    waitAndRetry(now);
    enter(now, State::Down);
}

void Session::onAdvertisement(uint32_t now, const Address& address, const char* name) {
    if (state_ != State::Scanning || address.mac == 0) return;
    if (preferred_) {
        if (address.mac != preferred_) return;
        if (name[0] == '\0') { // Name steckt meist erst in der Scan-Antwort
            if (!candidate_.mac) {
                candidate_ = address;
                candidateAt_ = now;
            }
            return;
        }
    } else if (address.mac == avoid_ || !supportedName(name)) {
        return;
    }
    connect(now, address, name);
}

void Session::onScanStopped(uint32_t now) {
    if (state_ != State::Scanning) return;
    wait_ = kRetryMinMs;
    enter(now, State::Idle);
}

void Session::onConnected(uint32_t now) {
    if (state_ != State::Connecting) { // Abbruch kam zu spaet
        close(now);
        return;
    }
    enter(now, State::Preparing);
    if (!radio_.prepare()) close(now);
}

void Session::onConnectFailed(uint32_t now) {
    if (state_ == State::Connecting || state_ == State::Closing) waitAndRetry(now);
}

void Session::onPrepared(uint32_t now, Type type) {
    if (state_ != State::Preparing) return;
    type_ = type;
    decoder_.reset(type);
    hasWeight_ = false;
    greetedAgain_ = false;
    queued_ = 0;
    frameAt_ = heartbeatAt_ = now;
    sentAt_ = now - 1000;
    enter(now, State::Online);
    greet(now);
}

void Session::onPrepareFailed(uint32_t now) {
    if (state_ == State::Preparing) close(now);
}

void Session::onData(uint32_t now, const uint8_t* data, size_t len) {
    if (state_ != State::Online) return;
    const Decoded decoded = decoder_.feed(data, len);
    frameAt_ = now;   // auch Unbekanntes ist ein Lebenszeichen; ohne Gewicht endet es nach kFirstWeightMs
    if (!decoded.weight) return;
    grams_ = decoded.grams;
    weightAt_ = now;
    hasWeight_ = true;
    failures_ = 0;
}

void Session::onDisconnected(uint32_t now) {
    if (state_ == State::Preparing || state_ == State::Online || state_ == State::Closing) waitAndRetry(now);
}

} // namespace silvia::scale
