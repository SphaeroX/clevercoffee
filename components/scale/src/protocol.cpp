// Portiert aus AcaiaArduinoBLE (ESP32/NimBLE-Fassung), siehe README.md fuer die Abweichungen.
//
// MIT License
//
// Copyright (c) 2023 Tate Mazer
// Generic Scale Support: Pio Baettig
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
#include "protocol.h"

#include <cstring>
#include <initializer_list>

namespace silvia::scale {
namespace {

constexpr uint8_t kAcaiaHead0 = 0xef;
constexpr uint8_t kAcaiaHead1 = 0xdd;
constexpr uint8_t kAcaiaEvent = 0x0c;
constexpr size_t kAcaiaMaxFrame = 40;
constexpr size_t kBookooFrame = 20;
constexpr size_t kFelicitaFrame = 18;

char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }

uint8_t xorSum(const uint8_t* d, size_t n) {
    uint8_t x = 0;
    for (size_t i = 0; i < n; ++i) x ^= d[i];
    return x;
}

/// Getrennte Summen ueber gerade und ungerade Stellen der Nutzdaten.
void acaiaSum(const uint8_t* payload, size_t n, uint8_t& even, uint8_t& odd) {
    even = odd = 0;
    for (size_t i = 0; i < n; ++i) (i % 2 ? odd : even) += payload[i];
}

void setWeight(Decoded& out, float grams) {
    if (!(grams > -1000.0f && grams < 10000.0f)) return;
    out.weight = true;
    out.grams = grams;
}

bool acaiaWeight(const uint8_t* d, Decoded& out) {
    static constexpr float kDivisor[] = {10.0f, 100.0f, 1000.0f, 10000.0f};
    const uint8_t unit = d[4];
    if (unit < 1 || unit > 4) return false;
    const float value = static_cast<float>(d[0] | d[1] << 8) / kDivisor[unit - 1];
    setWeight(out, d[5] & 0x02 ? -value : value);
    return true;
}

/// Ein Ereignispaket kann mehrere Teile enthalten (Gewicht + Timer, Quittung + Gewicht, Taste + ...).
void acaiaEvents(const uint8_t* d, size_t n, Decoded& out) {
    size_t i = 0;
    while (i < n) {
        const uint8_t kind = d[i++];
        const size_t left = n - i;
        switch (kind) {
        case 0x05: // Gewicht
            if (left < 6 || !acaiaWeight(d + i, out)) return;
            i += 6;
            break;
        case 0x06: i += 1; break; // Akku
        case 0x07: i += 3; break; // Timer
        case 0x08: i += 1; break; // Taste, danach folgt Gewicht oder Zeit
        case 0x0b: i += 2; break; // Quittung des Lebenszeichens
        default: return;
        }
    }
}

/// body = Laengenbyte + Nutzdaten + 2 Pruefbytes
bool acaiaBodyValid(const uint8_t* body, size_t n) {
    if (n < 3 || body[0] == 0 || n != body[0] + 2u) return false;
    uint8_t even, odd;
    acaiaSum(body, body[0], even, odd);
    return body[n - 2] == even && body[n - 1] == odd;
}

/// Byte 5 nennt nur die Anzeigeeinheit; das Gewicht kommt laut Hersteller immer in Gramm.
void bookooWeight(const uint8_t* d, Decoded& out) {
    const float value = static_cast<float>(d[7] << 16 | d[8] << 8 | d[9]) / 100.0f;
    setWeight(out, d[6] == '-' ? -value : value);
}

void decodeDecent(const uint8_t* d, size_t n, Decoded& out) {
    if ((n != 7 && n != 10) || d[0] != 0x03) return;
    const uint8_t sum = d[n - 1];
    // Neuere Firmware laesst die Pruefsumme weg (0) oder rechnet den Zeitstempel nicht mit ein.
    const bool ok = sum == xorSum(d, n - 1) || sum == 0 ||
                    (n == 10 && sum == (xorSum(d, 4) ^ xorSum(d + 7, 2)));
    if (!ok) return;
    out.frame = true;
    if (d[1] == 0xce || d[1] == 0xca) {
        setWeight(out, static_cast<float>(static_cast<int16_t>(d[2] << 8 | d[3])) * 0.1f);
    }
}

void decodeFelicita(const uint8_t* d, size_t n, Decoded& out) {
    if (n != kFelicitaFrame) return;
    uint32_t value = 0;
    for (size_t i = 3; i < 9; ++i) {
        if (d[i] < '0' || d[i] > '9') return;
        value = value * 10 + (d[i] - '0');
    }
    out.frame = true;
    if (d[9] == 'o' || d[10] == 'z') return; // Unzen: lieber kein Gewicht als ein falsches
    const float grams = static_cast<float>(value) / 100.0f;
    setWeight(out, d[2] == '-' ? -grams : grams);
}

bool put(Packet& out, std::initializer_list<uint8_t> bytes) {
    out.len = 0;
    for (uint8_t b : bytes) out.data[out.len++] = b;
    return true;
}

bool acaiaPacket(Packet& out, uint8_t kind, std::initializer_list<uint8_t> payload) {
    put(out, {kAcaiaHead0, kAcaiaHead1, kind});
    for (uint8_t b : payload) out.data[out.len++] = b;
    uint8_t even, odd;
    acaiaSum(out.data + 3, payload.size(), even, odd);
    out.data[out.len++] = even;
    out.data[out.len++] = odd;
    return true;
}

bool xorPacket(Packet& out, std::initializer_list<uint8_t> bytes) {
    put(out, bytes);
    out.data[out.len] = xorSum(out.data, out.len);
    ++out.len;
    return true;
}

bool acaiaCommand(Cmd cmd, Packet& out) {
    switch (cmd) {
    case Cmd::Identify:
        return acaiaPacket(out, 0x0b, {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '1', '2', '3', '4'});
    case Cmd::Subscribe: return acaiaPacket(out, 0x0c, {9, 0, 1, 1, 2, 2, 5, 3, 4});
    case Cmd::Heartbeat: return acaiaPacket(out, 0x00, {2, 0});
    case Cmd::Tare: return acaiaPacket(out, 0x04, {0});
    case Cmd::TimerStart: return acaiaPacket(out, 0x0d, {0, 0});
    case Cmd::TimerReset: return acaiaPacket(out, 0x0d, {0, 1});
    case Cmd::TimerStop: return acaiaPacket(out, 0x0d, {0, 2});
    default: break;
    }
    return false;
}

bool bookooCommand(Cmd cmd, Packet& out) {
    switch (cmd) {
    case Cmd::Tare: return xorPacket(out, {0x03, 0x0a, 0x01, 0, 0});
    case Cmd::TimerStart: return xorPacket(out, {0x03, 0x0a, 0x04, 0, 0});
    case Cmd::TimerStop: return xorPacket(out, {0x03, 0x0a, 0x05, 0, 0});
    case Cmd::TimerReset: return xorPacket(out, {0x03, 0x0a, 0x06, 0, 0});
    case Cmd::TareAndStart: return xorPacket(out, {0x03, 0x0a, 0x07, 0, 0});
    default: return false;
    }
}

bool decentCommand(Cmd cmd, uint8_t counter, Packet& out) {
    switch (cmd) {
    // Die Waage misst erst nach einem ersten Befehl. Byte 6 = 1: Lebenszeichen werden ueberwacht.
    case Cmd::Identify: return xorPacket(out, {0x03, 0x0a, 0x01, 0x01, 0, 0x01});
    case Cmd::Heartbeat: return put(out, {0x03, 0x0a, 0x03, 0xff, 0xff, 0x00, 0x0a});
    case Cmd::Tare: return xorPacket(out, {0x03, 0x0f, counter, 0, 0, 0x01});
    case Cmd::TimerStart: return xorPacket(out, {0x03, 0x0b, 0x03, 0, 0, 0});
    case Cmd::TimerStop: return xorPacket(out, {0x03, 0x0b, 0x00, 0, 0, 0});
    case Cmd::TimerReset: return xorPacket(out, {0x03, 0x0b, 0x02, 0, 0, 0});
    default: return false;
    }
}

bool weighMyBruCommand(Cmd cmd, Packet& out) {
    switch (cmd) {
    case Cmd::Tare: return put(out, {0x03, 0x0a, 0x01, 0x01});
    case Cmd::TimerStart: return put(out, {0x03, 0x0a, 0x02, 0x01});
    case Cmd::TimerStop: return put(out, {0x03, 0x0a, 0x03, 0x01});
    case Cmd::TimerReset: return put(out, {0x03, 0x0a, 0x04, 0x01});
    default: return false;
    }
}

bool felicitaCommand(Cmd cmd, Packet& out) {
    switch (cmd) {
    case Cmd::Tare: return put(out, {'T'});
    case Cmd::TimerStart: return put(out, {'R'});
    case Cmd::TimerStop: return put(out, {'S'});
    case Cmd::TimerReset: return put(out, {'C'});
    default: return false;
    }
}

struct Profile {
    Type type;
    const char* service; // nullptr = beliebiger Dienst
    const char* notify;
    const char* write;
};

// Reihenfolge = Vorrang bei der Erkennung.
constexpr Profile kProfileTable[] = {
    {Type::AcaiaOld, nullptr, "2a80", "2a80"},
    {Type::AcaiaNew, nullptr, "49535343-1e4d-4bd9-ba61-23c647249616", "49535343-8841-43f4-a8d4-ecbe34729bb3"},
    {Type::Generic, "ff10", "ff11", "ff12"},
    {Type::Bookoo, "0ffe", "ff11", "ff12"},
    {Type::Decent, "fff0", "fff4", "36f5"},
    {Type::WeighMyBru, "6e400001-b5a3-f393-e0a9-e50e24dcca9e", "6e400002-b5a3-f393-e0a9-e50e24dcca9e",
     "6e400003-b5a3-f393-e0a9-e50e24dcca9e"},
    {Type::Felicita, "ffe0", "ffe1", "ffe1"},
};

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

} // namespace

bool supportedName(const char* name) {
    static constexpr const char* kPrefixes[] = {"ACAIA", "LUNAR", "PYXIS", "PEARL", "CINCO", "PROCH",
                                                "BOOKOO", "DECENT", "ESPRESSISCALE", "WEIGHMYBRU", "FELICITA"};
    while (*name == ' ') ++name;
    for (const char* prefix : kPrefixes) {
        size_t i = 0;
        while (prefix[i] && upper(name[i]) == prefix[i]) ++i;
        if (!prefix[i]) return true;
    }
    return false;
}

size_t advertisedName(const uint8_t* data, size_t len, char* out, size_t outSize) {
    size_t written = 0;
    out[0] = '\0';
    for (size_t i = 0; i + 1 < len;) {
        const size_t field = data[i];
        if (field == 0 || i + 1 + field > len) break;
        const uint8_t kind = data[i + 1];
        if (kind == 0x09 || (kind == 0x08 && written == 0)) { // vollstaendiger oder gekuerzter Name
            written = 0;
            for (size_t k = 0; k + 1 < field && written + 1 < outSize; ++k) {
                const uint8_t c = data[i + 2 + k];
                if (c == 0) break;
                out[written++] = c >= 0x20 && c < 0x7f ? static_cast<char>(c) : '?';
            }
            out[written] = '\0';
        }
        i += 1 + field;
    }
    return written;
}

uint64_t parseMac(const char* text) {
    if (!text || std::strlen(text) != 17) return 0;
    uint64_t mac = 0;
    for (int i = 0; i < 17; ++i) {
        if (i % 3 == 2) {
            if (text[i] != ':') return 0;
            continue;
        }
        const int v = hexValue(text[i]);
        if (v < 0) return 0;
        mac = mac << 4 | static_cast<uint64_t>(v);
    }
    return mac;
}

void formatMac(uint64_t mac, char out[18]) {
    static constexpr char kHex[] = "0123456789abcdef";
    out[0] = out[17] = '\0';
    if (mac == 0) return;
    for (int i = 0, shift = 44; i < 17; ++i) {
        if (i % 3 == 2) {
            out[i] = ':';
        } else {
            out[i] = kHex[mac >> shift & 0xf];
            shift -= 4;
        }
    }
}

void Decoder::reset(Type type) {
    type_ = type;
    len_ = 0;
}

Decoded Decoder::feed(const uint8_t* data, size_t len) {
    Decoded out;
    switch (type_) {
    case Type::None: return out;
    // Diese Waagen schicken genau ein kurzes Paket je Benachrichtigung.
    case Type::Decent: decodeDecent(data, len, out); return out;
    case Type::Felicita: decodeFelicita(data, len, out); return out;
    case Type::Generic: // ohne verlaessliche Pruefsumme, nur Laenge und Wertebereich
        if (len == kBookooFrame) {
            out.frame = true;
            bookooWeight(data, out);
        }
        return out;
    case Type::AcaiaOld: // manche Pakete kommen ohne den 3-Byte-Kopf
        if (len_ == 0 && acaiaBodyValid(data, len)) {
            out.frame = true;
            acaiaEvents(data + 1, data[0] - 1u, out);
            return out;
        }
        break;
    case Type::Bookoo:
        // Ein ganzes Gewichtspaket je Benachrichtigung zaehlt auch mit falscher Pruefsumme: Uebertragungsfehler
        // faengt schon Bluetooth ab, und nicht jede Waagenfirmware rechnet die Summe wie beschrieben.
        if (len == kBookooFrame && data[0] == 0x03 && data[1] == 0x0b) {
            len_ = 0;
            out.frame = true;
            bookooWeight(data, out);
            return out;
        }
        break;
    default: break;
    }

    while (len > 0) {
        const size_t n = len < kBuffer - len_ ? len : kBuffer - len_;
        std::memcpy(buf_ + len_, data, n);
        len_ += n;
        data += n;
        len -= n;
        drain(out);
    }
    return out;
}

/// Liefert die verbrauchten Bytes, 0 = Paket noch unvollstaendig.
size_t Decoder::takeFrame(Decoded& out) {
    if (type_ == Type::AcaiaOld || type_ == Type::AcaiaNew) {
        if (buf_[0] != kAcaiaHead0) return 1;
        if (len_ >= 2 && buf_[1] != kAcaiaHead1) return 1;
        if (len_ < 4) return 0;
        const size_t total = buf_[3] + 5u;
        if (buf_[3] == 0 || total > kAcaiaMaxFrame) return 1;
        if (len_ < total) return 0;
        if (!acaiaBodyValid(buf_ + 3, total - 3)) return 1;
        out.frame = true;
        if (buf_[2] == kAcaiaEvent) acaiaEvents(buf_ + 4, buf_[3] - 1u, out);
        return total;
    }
    if (buf_[0] != 0x03) return 1;
    // Die Bookoo Ultra schickt auch Version (0c), Automatik (0d) und Pulvergewicht (0f).
    const bool other = type_ == Type::Bookoo && len_ >= 2 && (buf_[1] == 0x0c || buf_[1] == 0x0d || buf_[1] == 0x0f);
    if (len_ >= 2 && buf_[1] != 0x0b && !other) return 1;
    if (len_ < kBookooFrame) return 0;
    if (xorSum(buf_, kBookooFrame - 1) != buf_[kBookooFrame - 1]) return 1;
    out.frame = true;
    if (!other) bookooWeight(buf_, out);
    return kBookooFrame;
}

void Decoder::drain(Decoded& out) {
    while (len_ > 0) {
        const size_t used = takeFrame(out);
        if (used == 0) return;
        len_ -= used;
        std::memmove(buf_, buf_ + used, len_);
    }
}

bool buildCommand(Type type, Cmd cmd, uint8_t counter, Packet& out) {
    out.len = 0;
    switch (type) {
    case Type::AcaiaOld:
    case Type::AcaiaNew: return acaiaCommand(cmd, out);
    case Type::Generic:
    case Type::Bookoo: return bookooCommand(cmd, out);
    case Type::Decent: return decentCommand(cmd, counter, out);
    case Type::WeighMyBru: return weighMyBruCommand(cmd, out);
    case Type::Felicita: return felicitaCommand(cmd, out);
    case Type::None: break;
    }
    return false;
}

uint32_t heartbeatMs(Type type) {
    switch (type) {
    case Type::AcaiaOld:
    case Type::AcaiaNew: return 2750;
    case Type::Decent: return 2000;
    default: return 0;
    }
}

uint32_t commandGapMs(Type type) {
    switch (type) {
    case Type::AcaiaOld:
    case Type::AcaiaNew:
    case Type::Decent: return 200;
    default: return 100;
    }
}

Uuid uuid16(uint16_t value) {
    Uuid u = uuid128("00000000-0000-1000-8000-00805f9b34fb");
    u.b[12] = static_cast<uint8_t>(value);
    u.b[13] = static_cast<uint8_t>(value >> 8);
    return u;
}

Uuid uuid128(const char* text) {
    if (std::strlen(text) == 4) {
        uint16_t v = 0;
        for (int i = 0; i < 4; ++i) v = static_cast<uint16_t>(v << 4 | hexValue(text[i]));
        return uuid16(v);
    }
    Uuid u{};
    int nibble = 31;
    for (; *text && nibble >= 0; ++text) {
        if (*text == '-') continue;
        u.b[nibble / 2] |= static_cast<uint8_t>(hexValue(*text) << (nibble % 2 ? 4 : 0));
        --nibble;
    }
    return u;
}

void ProfileMatcher::reset() {
    static_assert(sizeof(kProfileTable) / sizeof(kProfileTable[0]) == kProfiles);
    for (Match& m : found_) m = Match{};
}

void ProfileMatcher::add(const Uuid& service, const Uuid& characteristic, uint16_t handle, uint16_t serviceEnd,
                         bool canNotify, bool canWrite, bool canWriteNoResponse) {
    for (int i = 0; i < kProfiles; ++i) {
        const Profile& p = kProfileTable[i];
        if (p.service && !(uuid128(p.service) == service)) continue;
        Match& m = found_[i];
        if (canNotify && !m.notifyHandle && uuid128(p.notify) == characteristic) {
            m.notifyHandle = handle;
            m.notifyEnd = serviceEnd;
        }
        if (!m.writeHandle && uuid128(p.write) == characteristic) {
            m.writeHandle = handle;
            m.writeNoResponse = canWriteNoResponse || !canWrite;
        }
        if (m.notifyHandle && m.writeHandle) m.type = p.type;
    }
}

ProfileMatcher::Match ProfileMatcher::result() const {
    for (const Match& m : found_) {
        if (m.type != Type::None) return m;
    }
    return {};
}

} // namespace silvia::scale
