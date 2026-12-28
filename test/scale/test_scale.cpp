// Pruefungen fuer Protokolle und Verbindungsablauf der Bluetooth-Waage (PC, ohne ESP-IDF).
#include "protocol.h"
#include "session.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <random>
#include <string>
#include <vector>

using namespace silvia::scale;
using Bytes = std::vector<uint8_t>;

static int failures = 0;
static int checks = 0;
#define CHECK(x)                                                        \
    do {                                                                \
        ++checks;                                                       \
        if (!(x)) {                                                     \
            ++failures;                                                 \
            std::printf("FEHLER Zeile %d: %s\n", __LINE__, #x);         \
        }                                                               \
    } while (0)

static bool near(float a, float b) { return std::fabs(a - b) < 0.006f; }

static Decoded feed(Decoder& d, const Bytes& b) { return d.feed(b.data(), b.size()); }

static Bytes acaia(uint8_t kind, Bytes body) {
    body.insert(body.begin(), static_cast<uint8_t>(body.size() + 1));
    Bytes out{0xef, 0xdd, kind};
    uint8_t sum[2] = {0, 0};
    for (size_t i = 0; i < body.size(); ++i) sum[i % 2] += body[i];
    out.insert(out.end(), body.begin(), body.end());
    out.push_back(sum[0]);
    out.push_back(sum[1]);
    return out;
}

static Bytes acaiaWeight(uint16_t raw, uint8_t unit = 2, bool negative = false) {
    return acaia(0x0c, {5, uint8_t(raw), uint8_t(raw >> 8), 0, 0, unit, uint8_t(negative ? 2 : 0)});
}

static Bytes withXor(Bytes b) {
    uint8_t x = 0;
    for (uint8_t v : b) x ^= v;
    b.push_back(x);
    return b;
}

static Bytes bookoo(int centigrams) {
    const uint32_t v = static_cast<uint32_t>(std::abs(centigrams));
    return withXor({3, 0x0b, 0, 1, 2, 2, uint8_t(centigrams < 0 ? '-' : '+'), uint8_t(v >> 16), uint8_t(v >> 8),
                    uint8_t(v), '+', 0, 0, 80, 0, 5, 1, 0, 0});
}

static bool isCommand(Type t, Cmd c, const Bytes& want, uint8_t counter = 0) {
    Packet p;
    return buildCommand(t, c, counter, p) && Bytes(p.data, p.data + p.len) == want;
}

static void testNames() {
    for (const char* n : {"ACAIA1", "LUNAR-123", "PYXIS-1", "PEARLS-1", "PEARL-1", "CINCO1", "PROCHBT001", "BOOKOO_SC 1",
                          "Decent Scale", "EspressiScale", "WeighMyBru", "FELICITA", " lunar"}) {
        CHECK(supportedName(n));
    }
    for (const char* n : {"", "L", "LUNA", "MyLUNAR", "Mi Band", "DECEN"}) CHECK(!supportedName(n));

    char name[8];
    const uint8_t adv[] = {2, 1, 6, 6, 9, 'L', 'U', 'N', 'A', 'R'};
    CHECK(advertisedName(adv, sizeof adv, name, sizeof name) == 5 && !std::strcmp(name, "LUNAR"));
    CHECK(advertisedName(adv, sizeof adv - 1, name, sizeof name) == 0 && name[0] == 0); // abgeschnitten
    const uint8_t two[] = {3, 8, 'L', 'U', 11, 9, 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J'};
    CHECK(advertisedName(two, sizeof two, name, sizeof name) == 7 && !std::strcmp(name, "ABCDEFG"));
    CHECK(advertisedName(nullptr, 0, name, sizeof name) == 0);

    char text[18];
    CHECK(parseMac("A1:b2:03:04:05:ff") == 0xa1b2030405ffULL);
    formatMac(0xa1b2030405ffULL, text);
    CHECK(!std::strcmp(text, "a1:b2:03:04:05:ff"));
    formatMac(0, text);
    CHECK(text[0] == 0);
    for (const char* bad : {"", "a1:b2:03:04:05", "a1:b2:03:04:05:fg", "a1-b2-03-04-05-ff", "a1:b2:03:04:05:ff0"}) {
        CHECK(parseMac(bad) == 0);
    }
    CHECK(parseMac(nullptr) == 0);
}

static void testCommands() {
    // Byte fuer Byte wie in der Vorlage.
    for (Type t : {Type::AcaiaOld, Type::AcaiaNew}) {
        CHECK(isCommand(t, Cmd::Identify, {0xef, 0xdd, 0x0b, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39,
                                           0x30, 0x31, 0x32, 0x33, 0x34, 0x9a, 0x6d}));
        CHECK(isCommand(t, Cmd::Subscribe, {0xef, 0xdd, 0x0c, 9, 0, 1, 1, 2, 2, 5, 3, 4, 0x15, 6}));
        CHECK(isCommand(t, Cmd::Heartbeat, {0xef, 0xdd, 0, 2, 0, 2, 0}));
        CHECK(isCommand(t, Cmd::Tare, {0xef, 0xdd, 4, 0, 0, 0}));
        CHECK(isCommand(t, Cmd::TimerStart, {0xef, 0xdd, 0x0d, 0, 0, 0, 0}));
        CHECK(isCommand(t, Cmd::TimerStop, {0xef, 0xdd, 0x0d, 0, 2, 0, 2}));
        CHECK(isCommand(t, Cmd::TimerReset, {0xef, 0xdd, 0x0d, 0, 1, 0, 1}));
    }
    // Pruefsummen nach Herstellerangabe; die Vorlage hatte bei Timer-Befehlen falsche Werte.
    CHECK(isCommand(Type::Bookoo, Cmd::Tare, {3, 0x0a, 1, 0, 0, 8}));
    CHECK(isCommand(Type::Bookoo, Cmd::TimerStart, {3, 0x0a, 4, 0, 0, 0x0d}));
    CHECK(isCommand(Type::Bookoo, Cmd::TimerStop, {3, 0x0a, 5, 0, 0, 0x0c}));
    CHECK(isCommand(Type::Bookoo, Cmd::TimerReset, {3, 0x0a, 6, 0, 0, 0x0f}));
    CHECK(isCommand(Type::Decent, Cmd::Identify, {3, 0x0a, 1, 1, 0, 1, 8}));
    CHECK(isCommand(Type::Decent, Cmd::Heartbeat, {3, 0x0a, 3, 0xff, 0xff, 0, 0x0a}));
    CHECK(isCommand(Type::Decent, Cmd::Tare, {3, 0x0f, 0, 0, 0, 1, 0x0d}));
    CHECK(isCommand(Type::Decent, Cmd::Tare, {3, 0x0f, 7, 0, 0, 1, 0x0a}, 7));
    CHECK(isCommand(Type::Decent, Cmd::TimerStart, {3, 0x0b, 3, 0, 0, 0, 0x0b}));
    CHECK(isCommand(Type::Decent, Cmd::TimerStop, {3, 0x0b, 0, 0, 0, 0, 8}));
    CHECK(isCommand(Type::Decent, Cmd::TimerReset, {3, 0x0b, 2, 0, 0, 0, 0x0a}));
    CHECK(isCommand(Type::WeighMyBru, Cmd::Tare, {3, 0x0a, 1, 1}));
    CHECK(isCommand(Type::WeighMyBru, Cmd::TimerStart, {3, 0x0a, 2, 1}));
    CHECK(isCommand(Type::WeighMyBru, Cmd::TimerStop, {3, 0x0a, 3, 1}));
    CHECK(isCommand(Type::WeighMyBru, Cmd::TimerReset, {3, 0x0a, 4, 1}));
    CHECK(isCommand(Type::Felicita, Cmd::Tare, {'T'}));
    Packet p;
    for (Type t : {Type::Generic, Type::Bookoo, Type::WeighMyBru, Type::Felicita, Type::None}) {
        CHECK(!buildCommand(t, Cmd::Identify, 0, p));
        CHECK(!buildCommand(t, Cmd::Heartbeat, 0, p));
        CHECK(heartbeatMs(t) == 0);
    }
}

static void testAcaia() {
    Decoder d;
    d.reset(Type::AcaiaNew);
    Decoded r = feed(d, acaiaWeight(3615));
    CHECK(r.frame && r.weight && near(r.grams, 36.15f));
    CHECK(acaiaWeight(1).size() == 13);
    r = feed(d, acaiaWeight(123, 1, true));
    CHECK(r.weight && near(r.grams, -12.3f));

    // Mitgeschnittene Quittung mit Gewicht (Beispiel aus esp-arduino-ble-scales)
    r = feed(d, {0xef, 0xdd, 0x0c, 0x0b, 0x0b, 0x00, 0xe0, 0x05, 0x5c, 0x17, 0, 0, 1, 2, 0x29, 0x48});
    CHECK(r.weight && near(r.grams, -598.0f));
    // Gewicht + Timer (17 Byte), Tastendruck mit Zeit und Gewicht
    r = feed(d, acaia(0x0c, {5, 0xe8, 3, 0, 0, 2, 0, 7, 0, 12, 3}));
    CHECK(r.weight && near(r.grams, 10.0f));
    r = feed(d, acaia(0x0c, {8, 10, 7, 0, 25, 1, 5, 0x64, 0, 0, 0, 1, 0}));
    CHECK(r.weight && near(r.grams, 10.0f));
    // Gueltig, aber ohne Gewicht: Status, Akku, unbekannte Einheit
    for (const Bytes& b : {acaia(8, {80, 2, 0, 5, 0, 1}), acaia(0x0c, {6, 90}), acaiaWeight(100, 0), acaiaWeight(100, 5)}) {
        r = feed(d, b);
        CHECK(r.frame && !r.weight);
    }

    // Jede Zerlegung in Teilstuecke
    const Bytes full = acaiaWeight(2500);
    for (size_t cut = 1; cut < full.size(); ++cut) {
        CHECK(!feed(d, Bytes(full.begin(), full.begin() + cut)).frame);
        r = feed(d, Bytes(full.begin() + cut, full.end()));
        CHECK(r.weight && near(r.grams, 25.0f));
    }
    for (size_t i = 0; i < full.size(); ++i) r = d.feed(&full[i], 1);
    CHECK(r.weight && near(r.grams, 25.0f));

    // Mehrere Pakete in einem Stueck: das letzte Gewicht zaehlt
    Bytes joined = acaiaWeight(100);
    for (uint8_t b : acaiaWeight(200)) joined.push_back(b);
    r = feed(d, joined);
    CHECK(near(r.grams, 2.0f));

    // Jeder einzelne Bitfehler faellt auf; danach geht es von selbst weiter
    for (size_t i = 0; i < full.size() * 8; ++i) {
        Bytes bad = full;
        bad[i / 8] ^= uint8_t(1 << i % 8);
        d.reset(Type::AcaiaNew);
        r = feed(d, bad);
        CHECK(!r.weight || i / 8 == 2);
        int tries = 0;
        do r = feed(d, acaiaWeight(777));
        while (!r.weight && ++tries < 5);
        CHECK(near(r.grams, 7.77f) && tries < 4);
    }
    // Muell und falscher Paketanfang davor
    d.reset(Type::AcaiaNew);
    Bytes junk{0xef, 0xef, 0x00, 0xef, 0xdd, 0xef, 0xdd, 0x0c, 0xff, 0x13, 0xef};
    junk.insert(junk.end(), full.begin(), full.end());
    r = feed(d, junk);
    CHECK(r.weight && near(r.grams, 25.0f));

    // Alte Lunar: Kopf und Rumpf getrennt, oder Rumpf allein (10 bzw. 14 Byte)
    d.reset(Type::AcaiaOld);
    CHECK(!feed(d, {0xef, 0xdd, 0x0c}).frame);
    const Bytes body(full.begin() + 3, full.end());
    CHECK(body.size() == 10);
    r = feed(d, body);
    CHECK(r.weight && near(r.grams, 25.0f));
    r = feed(d, body);
    CHECK(r.weight && near(r.grams, 25.0f));
    Bytes badBody = body;
    badBody[2] ^= 1;
    CHECK(!feed(d, badBody).frame);
    CHECK(feed(d, body).weight);
    d.reset(Type::AcaiaNew);
    CHECK(!feed(d, body).frame);
}

static void testOthers() {
    Decoder d;
    for (Type t : {Type::Bookoo, Type::WeighMyBru, Type::Generic}) {
        d.reset(t);
        CHECK(near(feed(d, bookoo(3612)).grams, 36.12f));
        CHECK(near(feed(d, bookoo(-5)).grams, -0.05f));
        CHECK(near(feed(d, bookoo(200000)).grams, 2000.0f)); // ueber 16 Bit
        CHECK(!feed(d, bookoo(5000000)).weight);
    }
    for (Type t : {Type::Bookoo, Type::WeighMyBru}) {
        d.reset(t);
        const Bytes f = bookoo(1234);
        for (size_t i = 0; i < f.size(); ++i) {
            Bytes bad = f;
            bad[i] ^= 0x10;
            // Bookoo: nur der Kopf entscheidet, nicht jede Waagenfirmware rechnet die Pruefsumme richtig
            // (Stelle 7 ergibt hier ueber 10 kg und faellt deshalb heraus)
            CHECK(feed(d, bad).weight == (t == Type::Bookoo && i > 1 && i != 7));
            d.reset(t);
        }
        for (size_t cut = 1; cut < f.size(); ++cut) {
            CHECK(!feed(d, Bytes(f.begin(), f.begin() + cut)).frame);
            CHECK(near(feed(d, Bytes(f.begin() + cut, f.end())).grams, 12.34f));
        }
        // Rest eines verlorenen Pakets
        feed(d, Bytes(f.begin(), f.begin() + 7));
        CHECK(near(feed(d, f).grams, 12.34f));
    }
    // Bookoo: Anzeige in Gramm oder Unze, das Gewicht bleibt in Gramm
    d.reset(Type::Bookoo);
    for (uint8_t unit : {0, 1, 2}) {
        Bytes f = bookoo(3612);
        f[5] = unit;
        f.pop_back();
        CHECK(near(feed(d, withXor(f)).grams, 36.12f));
    }
    // Andere Pakettypen der Ultra zaehlen als Lebenszeichen, nie als Gewicht
    for (uint8_t kind : {0x0c, 0x0d, 0x0f}) {
        Bytes f = bookoo(3612);
        f[1] = kind;
        f.pop_back();
        const Decoded other = feed(d, withXor(f));
        CHECK(other.frame && !other.weight);
        CHECK(near(feed(d, bookoo(1234)).grams, 12.34f));
    }
    d.reset(Type::Generic);
    CHECK(!feed(d, Bytes(19, 0)).frame);

    d.reset(Type::Decent);
    CHECK(near(feed(d, {3, 0xce, 0, 0x65, 0, 0, 0xa8}).grams, 10.1f)); // Beispiele des Herstellers
    CHECK(near(feed(d, {3, 0xce, 7, 0x94, 0, 0, 0x5e}).grams, 194.0f));
    CHECK(near(feed(d, {3, 0xce, 0, 0x65, 1, 2, 4, 0, 0, 0xa8}).grams, 10.1f));
    CHECK(near(feed(d, withXor({3, 0xca, 0xff, 0xf6, 1, 2, 4, 0, 0})).grams, -1.0f));
    CHECK(near(feed(d, {3, 0xce, 0, 0x65, 1, 2, 4, 0, 0, 0}).grams, 10.1f));
    CHECK(!feed(d, {3, 0xce, 0, 0x65, 0, 0, 0xa9}).frame);
    CHECK(!feed(d, {3, 0xce, 0, 0x65, 0, 0xa8}).frame);
    Decoded r = feed(d, withXor({3, 0x0f, 1, 0, 0, 0xfe}));
    CHECK(r.frame && !r.weight);

    d.reset(Type::Felicita);
    Bytes f{1, 2, '+', '0', '0', '3', '6', '1', '5', ' ', 'g', 0, 0, 0, 0, 140, 13, 10};
    CHECK(near(feed(d, f).grams, 36.15f));
    f[2] = '-';
    CHECK(near(feed(d, f).grams, -36.15f));
    f[9] = 'o', f[10] = 'z';
    CHECK(feed(d, f).frame && !feed(d, f).weight);
    f[5] = 'x';
    CHECK(!feed(d, f).frame);
    f.pop_back();
    CHECK(!feed(d, f).frame);
}

static void testRandom() {
    std::mt19937 rng(4711);
    long weights = 0;
    for (int t = 0; t <= int(Type::Felicita); ++t) {
        Decoder d;
        d.reset(Type(t));
        for (int i = 0; i < 200000; ++i) {
            Bytes b(rng() % 65);
            for (uint8_t& v : b) v = uint8_t(rng());
            if (i % 3 == 0 && b.size() > 3) b[0] = 0xef, b[1] = 0xdd, b[3] = uint8_t(rng() % 40);
            if (i % 3 == 1 && b.size() > 1) b[0] = 0x03, b[1] = 0x0b;
            const Decoded r = d.feed(b.data(), b.size());
            CHECK(!r.weight || (r.frame && std::isfinite(r.grams) && r.grams > -1000 && r.grams < 10000));
            weights += r.weight;
        }
        // Nach beliebigem Muell kommt ein echter Messwert wieder an
        if (Type(t) == Type::AcaiaOld || Type(t) == Type::AcaiaNew || Type(t) == Type::Bookoo) {
            const Bytes good = Type(t) == Type::Bookoo ? bookoo(4200) : acaiaWeight(4200);
            Decoded r;
            int n = 0;
            while (!(r.weight && near(r.grams, 42.0f)) && n++ < 6) r = feed(d, good);
            CHECK(n < 6);
        }
    }
    std::printf("Zufallsdaten: %ld zufaellig gueltige Gewichte\n", weights);

    char name[24];
    for (int i = 0; i < 100000; ++i) {
        Bytes b(rng() % 32);
        for (uint8_t& v : b) v = uint8_t(rng() % 34);
        CHECK(advertisedName(b.data(), b.size(), name, sizeof name) < sizeof name);
    }
}

static void testProfiles() {
    ProfileMatcher m;
    m.reset();
    CHECK(m.result().type == Type::None);
    // Neue Acaia: der Dienst traegt eine andere UUID als die Characteristics
    const Uuid isc = uuid128("49535343-fe7d-4ae5-8fa9-9fafd205e455");
    m.add(isc, uuid128("49535343-1e4d-4bd9-ba61-23c647249616"), 10, 20, true, false, false);
    CHECK(m.result().type == Type::None);
    m.add(isc, uuid128("49535343-8841-43f4-a8d4-ecbe34729bb3"), 13, 20, false, true, true);
    CHECK(m.result().type == Type::AcaiaNew && m.result().notifyHandle == 10 && m.result().writeHandle == 13 &&
          m.result().notifyEnd == 20 && m.result().writeNoResponse);
    m.reset();
    m.add(uuid16(0x1820), uuid16(0x2a80), 5, 6, true, true, false);
    CHECK(m.result().type == Type::AcaiaOld && m.result().writeHandle == 5 && !m.result().writeNoResponse);

    struct Case {
        Type type;
        const char *service, *notify, *write;
    };
    for (const Case& c : {Case{Type::Generic, "ff10", "ff11", "ff12"}, Case{Type::Bookoo, "0ffe", "ff11", "ff12"},
                          Case{Type::Decent, "fff0", "fff4", "36f5"}, Case{Type::Felicita, "ffe0", "ffe1", "ffe1"},
                          Case{Type::WeighMyBru, "6e400001-b5a3-f393-e0a9-e50e24dcca9e",
                               "6e400002-b5a3-f393-e0a9-e50e24dcca9e", "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"}}) {
        m.reset();
        m.add(uuid128(c.service), uuid128(c.notify), 7, 9, true, true, true);
        m.add(uuid128(c.service), uuid128(c.write), 8, 9, false, true, true);
        CHECK(m.result().type == c.type);
        m.reset();
        m.add(uuid16(0x1800), uuid128(c.notify), 7, 9, true, true, true);
        CHECK(m.result().type == Type::None);
    }
    CHECK(uuid16(0x36f5) == uuid128("000036F5-0000-1000-8000-00805F9B34FB"));
    CHECK(uuid16(0x36f5).b[0] == 0xfb && uuid16(0x36f5).b[12] == 0xf5);
}

struct FakeRadio : Radio {
    bool scanning = false, fast = false, connecting = false, linked = false, preparing = false;
    bool scanWorks = true, writeWorks = true;
    int scans = 0, connects = 0, resets = 0, disconnects = 0;
    Address peer;
    std::vector<Bytes> sent;
    std::vector<uint32_t> sentAt;
    uint32_t now = 0;

    bool startScan(bool f) override {
        CHECK(!scanning && !connecting && !linked);
        ++scans;
        fast = f;
        return scanning = scanWorks;
    }
    void stopScan() override { scanning = false; }
    bool connect(const Address& a) override {
        CHECK(!scanning && !connecting && !linked);
        ++connects;
        peer = a;
        return connecting = true;
    }
    void cancelConnect() override {}
    bool prepare() override {
        CHECK(linked);
        return preparing = true;
    }
    bool write(const Packet& p) override {
        CHECK(linked);
        if (!writeWorks) return false;
        sent.emplace_back(p.data, p.data + p.len);
        sentAt.push_back(now);
        return true;
    }
    void disconnect() override { ++disconnects; }
    void reset() override { ++resets, scanning = connecting = linked = preparing = false; }
};

constexpr uint64_t kA = 0x0000aabbccddeeff, kB = 0x0000112233445566;

struct Rig {
    FakeRadio radio;
    Session s{radio};
    uint32_t now;
    explicit Rig(uint32_t start = 0xffffffffu - 3000) : now(start) {
        s.onReady(now, true);
        s.setActive(now, true);
        run(50);
        CHECK(radio.scanning && radio.fast);
    }
    void run(uint32_t ms, const Bytes* data = nullptr) {
        for (uint32_t t = 0; t < ms; t += 50) {
            now += 50;
            radio.now = now;
            if (data) s.onData(now, data->data(), data->size());
            s.tick(now);
        }
    }
    void see(uint64_t mac, const char* name) { s.onAdvertisement(now, {mac, 1}, name); }
    void link() {
        radio.connecting = false;
        radio.linked = true;
        s.onConnected(now);
    }
    void online(Type type) {
        see(kA, "LUNAR-1");
        CHECK(s.state() == Session::State::Connecting);
        link();
        CHECK(s.state() == Session::State::Preparing);
        s.onPrepared(now, type);
        CHECK(s.state() == Session::State::Online);
    }
    void drop() {
        radio.linked = false;
        s.onDisconnected(now);
    }
};

static void testSession() {
    using State = Session::State;
    const Bytes weight = acaiaWeight(1000);
    const Bytes bWeight = bookoo(1000);
    {   // Handschlag, Lebenszeichen, Befehlsreihenfolge und -abstand; Uhr laeuft ueber 2^32
        Rig r;
        r.see(kB, "Kopfhoerer");
        CHECK(r.s.state() == State::Scanning);
        r.online(Type::AcaiaNew);
        r.run(1000, &weight);
        CHECK(r.radio.sent.size() == 2 && r.radio.sent[0][2] == 0x0b && r.radio.sent[1][2] == 0x0c);
        CHECK(r.radio.sentAt[1] - r.radio.sentAt[0] >= 200);
        CHECK(r.s.hasWeight() && near(r.s.grams(), 10.0f));
        r.run(6000, &weight);
        CHECK(r.radio.sent.size() == 4 && r.radio.sent[3][2] == 0x00);
        r.radio.sent.clear(), r.radio.sentAt.clear();
        r.s.tare(r.now);
        r.s.startTimer(r.now);
        r.run(900, &weight);
        std::string order;
        for (const Bytes& b : r.radio.sent) {
            if (b[2] == 4) order += 'T';
            if (b[2] == 0x0d) order += "sxr"[b[4]];
        }
        CHECK(order == "Trxs"); // Tara, Stopp, Null, Start
        for (size_t i = 1; i < r.radio.sentAt.size(); ++i) CHECK(r.radio.sentAt[i] - r.radio.sentAt[i - 1] >= 200);
        CHECK(!std::strcmp(r.s.name(), "LUNAR-1") && r.s.mac() == kA);

        // Sendepuffer voll: Befehl wird nachgeholt, aber nicht beliebig spaet
        r.radio.sent.clear();
        r.radio.writeWorks = false;
        r.s.tare(r.now);
        r.run(500, &weight);
        r.radio.writeWorks = true;
        r.run(100, &weight);
        CHECK(r.radio.sent.size() >= 1 && r.radio.sent[0][2] == 4);
        r.radio.sent.clear();
        r.radio.writeWorks = false;
        r.s.tare(r.now);
        r.run(2500, &weight);
        r.radio.writeWorks = true;
        r.run(1000, &weight);
        for (const Bytes& b : r.radio.sent) CHECK(b[2] != 4);
    }
    {   // 5 s Stille trennt, danach schnelle Wiederverbindung; alte Befehle werden nicht nachgeholt
        Rig r;
        r.online(Type::Bookoo);
        r.run(1000, &bWeight);
        CHECK(r.radio.sent.empty());
        r.run(4800);
        CHECK(r.s.state() == State::Online);
        r.run(300);
        CHECK(r.s.state() == State::Closing && !r.s.hasWeight() && r.radio.disconnects == 1);
        r.s.tare(r.now);
        r.drop();
        r.s.tare(r.now);
        r.run(400);
        CHECK(r.s.state() == State::Scanning);
        r.online(Type::Bookoo);
        CHECK(!r.s.hasWeight());
        r.run(500, &bWeight);
        CHECK(r.radio.sent.empty() && r.s.hasWeight());
    }
    {   // Bookoo: Tara und Timer gehen als ein Befehl raus, ohne Acaia-Handschlag
        Rig r;
        r.online(Type::Bookoo);
        r.run(500, &bWeight);
        CHECK(r.radio.sent.empty());
        r.s.tare(r.now);
        r.s.startTimer(r.now);
        r.run(500, &bWeight);
        CHECK(r.radio.sent.size() == 1 && r.radio.sent[0] == Bytes({3, 0x0a, 7, 0, 0, 0x0e}));
        r.radio.sent.clear();
        r.s.startTimer(r.now); // ohne Tara: Stopp, Null, Start
        r.run(600, &bWeight);
        CHECK(r.radio.sent.size() == 3 && r.radio.sent[0][2] == 5 && r.radio.sent[1][2] == 6 && r.radio.sent[2][2] == 4);
    }
    {   // Nur Quittungen, nie ein Gewicht: zweiter Handschlag, dann Trennung nach 10 s
        Rig r;
        r.online(Type::AcaiaNew);
        const Bytes status = acaia(8, {80, 2, 0});
        r.run(3500, &status);
        int identifies = 0;
        for (const Bytes& b : r.radio.sent) identifies += b[2] == 0x0b;
        CHECK(identifies == 2);
        r.run(7000, &status);
        CHECK(r.s.state() == State::Closing);
    }
    for (const bool known : {false, true}) {   // Wartezeit waechst bei Fehlschlaegen bis 30 s, bei der gemerkten Waage bis 5 s
        Rig r;
        if (known) r.s.setPreferred(r.now, kA);
        const uint32_t longest = known ? 5000 : 30000;
        uint32_t last = 0;
        for (int i = 0; i < 8; ++i) {
            if (!known) r.run(4000);   // Sperre nach dem Fehlschlag abwarten
            r.see(kA, "LUNAR-1");
            CHECK(r.s.state() == State::Connecting);
            r.radio.connecting = false;
            r.s.onConnectFailed(r.now);
            const uint32_t start = r.now;
            while (r.s.state() == State::Idle && r.now - start < 60000) r.run(50);
            const uint32_t waited = r.now - start;
            CHECK(waited >= last && waited <= longest + 50);
            last = waited;
        }
        CHECK(last >= longest);
    }
    {   // Verbindungsaufbau haengt: Abbruch, dann Neustart des Funkstapels
        Rig r;
        r.see(kA, "LUNAR-1");
        r.run(8100);
        CHECK(r.s.state() == State::Closing);
        r.run(6100);
        CHECK(r.s.state() == State::Down && r.radio.resets == 1);
        r.s.onReady(r.now, true);
        r.run(5000);
        CHECK(r.s.state() == State::Scanning);
    }
    {   // Einrichten haengt
        Rig r;
        r.see(kA, "LUNAR-1");
        r.link();
        r.run(6100);
        CHECK(r.s.state() == State::Closing && r.radio.disconnects == 1);
    }
    {   // Abschalten in jedem Zustand endet ohne Verbindung und ohne Suche
        for (int stage = 0; stage < 4; ++stage) {
            Rig r;
            if (stage == 1) r.see(kA, "LUNAR-1");
            if (stage == 2) r.see(kA, "LUNAR-1"), r.link();
            if (stage == 3) r.online(Type::Bookoo);
            r.s.setActive(r.now, false);
            CHECK(!r.radio.scanning && !r.s.hasWeight());
            if (stage == 1) r.radio.connecting = false, r.s.onConnectFailed(r.now);
            if (stage >= 2) {
                CHECK(r.radio.disconnects == 1);
                r.drop();
            }
            const int scans = r.radio.scans;
            r.run(40000);
            CHECK(r.s.state() == State::Idle && r.radio.scans == scans);
            r.s.setActive(r.now, true);
            r.run(50);
            CHECK(r.radio.scanning);
        }
        // Verbindung kommt noch, obwohl schon abgebrochen wurde
        Rig r;
        r.see(kA, "LUNAR-1");
        r.s.setActive(r.now, false);
        r.link();
        CHECK(r.radio.disconnects == 1);
    }
    {   // Ausschalten im Bezug: Der Timerstopp geht noch hinaus, erst danach wird getrennt
        const Bytes stop{3, 0x0a, 5, 0, 0, 0x0c};
        Rig r;
        r.online(Type::Bookoo);
        r.run(500, &bWeight);
        r.s.stopTimer(r.now);
        r.s.setActive(r.now, false);
        CHECK(r.s.state() == State::Online && r.radio.disconnects == 0);
        r.run(50, &bWeight);
        CHECK(r.radio.sent.size() == 1 && r.radio.sent[0] == stop && r.radio.disconnects == 0);
        r.run(50, &bWeight);
        CHECK(r.s.state() == State::Online);   // der Befehl braucht noch einen Funkabstand
        r.run(50, &bWeight);
        CHECK(r.s.state() == State::Closing && r.radio.disconnects == 1);

        Rig full;   // Sendepuffer bleibt voll: Trennung nach einer halben Sekunde
        full.online(Type::Bookoo);
        full.run(500, &bWeight);
        full.radio.writeWorks = false;
        full.s.stopTimer(full.now);
        full.s.setActive(full.now, false);
        full.run(450, &bWeight);
        CHECK(full.s.state() == State::Online);
        full.run(50, &bWeight);
        CHECK(full.s.state() == State::Closing && full.radio.disconnects == 1);

        Rig back;   // sofort wieder eingeschaltet: Verbindung bleibt
        back.online(Type::Bookoo);
        back.run(500, &bWeight);
        back.s.stopTimer(back.now);
        back.s.setActive(back.now, false);
        back.s.setActive(back.now, true);
        back.run(2000, &bWeight);
        CHECK(back.s.state() == State::Online && back.radio.disconnects == 0 && back.radio.sent.size() == 1);
    }
    {   // Gemerkte Waage: andere ignorieren, auch ohne Namen verbinden, Vergessen uebergeht sie kurz
        Rig r;
        r.s.setPreferred(r.now, kA);
        r.see(kB, "LUNAR-2");
        CHECK(r.s.state() == State::Scanning);
        r.see(kA, "");
        CHECK(r.s.state() == State::Scanning);
        r.run(1100);
        CHECK(r.s.state() == State::Connecting && r.radio.peer.mac == kA && r.radio.peer.type == 1);
        r.link();
        r.s.onPrepared(r.now, Type::Bookoo);
        r.run(500, &bWeight);
        r.s.setPreferred(r.now, kA);
        CHECK(r.s.state() == State::Online);
        r.s.setPreferred(r.now, 0);
        CHECK(r.s.state() == State::Closing);
        r.drop();
        r.run(500);
        r.see(kA, "LUNAR-1");
        CHECK(r.s.state() == State::Scanning);
        r.see(kB, "LUNAR-2");
        CHECK(r.s.state() == State::Connecting);
        Rig q;
        q.s.setPreferred(q.now, kA);
        q.s.setPreferred(q.now, 0);
        q.run(31000);
        q.see(kA, "LUNAR-1");
        CHECK(q.s.state() == State::Connecting);
    }
    {   // Erste gefundene Waage wird waehrend der Verbindung gemerkt: Verbindung bleibt
        Rig r;
        r.online(Type::Bookoo);
        r.s.setPreferred(r.now, kA);
        CHECK(r.s.state() == State::Online);
        r.s.setPreferred(r.now, kB);
        CHECK(r.s.state() == State::Closing);
    }
    {   // Suche wird nach 20 s sparsamer, Stopp durch den Funkstapel wird aufgefangen
        Rig r;
        r.run(20100);
        CHECK(r.radio.scanning && !r.radio.fast);
        r.radio.scanning = false;
        r.s.onScanStopped(r.now);
        r.run(1100);
        CHECK(r.radio.scanning);
        r.radio.scanning = false;
        r.s.onReady(r.now, false);
        r.run(5000);
        CHECK(!r.radio.scanning && r.s.state() == State::Down);
    }
    {   // Zufaellige Ereignisfolge: keine Verletzung der Funk-Regeln, am Ende wieder betriebsbereit
        std::mt19937 rng(99);
        Rig r;
        for (int i = 0; i < 300000; ++i) {
            FakeRadio& f = r.radio;
            switch (rng() % 14) {
            case 0: r.s.setActive(r.now, rng() % 4 != 0); break;
            case 1: r.s.setPreferred(r.now, rng() % 3 == 0 ? kB : rng() % 2 ? kA : 0); break;
            case 2: if (f.scanning) r.see(kA, "LUNAR-1"); break;
            case 3: if (f.scanning) r.see(kB, rng() % 2 ? "BOOKOO" : ""); break;
            case 4: if (f.connecting) r.link(); break;
            case 5: if (f.connecting) f.connecting = false, r.s.onConnectFailed(r.now); break;
            case 6: if (f.preparing && f.linked) f.preparing = false, r.s.onPrepared(r.now, Type::Bookoo); break;
            case 7: if (f.preparing && f.linked && rng() % 4 == 0) f.preparing = false, r.s.onPrepareFailed(r.now); break;
            case 8: if (f.linked && rng() % 3 == 0) f.preparing = false, r.drop(); break;
            case 9: r.s.startTimer(r.now); break;
            case 10: r.s.tare(r.now); break;
            case 11: if (r.s.state() == State::Down) r.s.onReady(r.now, true); break;
            case 12: if (f.linked) r.s.onData(r.now, bWeight.data(), bWeight.size()); break;
            default: r.run(50 * (1 + rng() % 40)); break;
            }
        }
        FakeRadio& f = r.radio;
        if (f.connecting) f.connecting = false, r.s.onConnectFailed(r.now);
        if (f.linked) r.drop();
        r.s.onReady(r.now, true);
        r.s.setActive(r.now, true);
        r.run(31000);
        CHECK(f.scanning && r.s.state() == State::Scanning);
    }
}

int main() {
    testNames();
    testCommands();
    testAcaia();
    testOthers();
    testProfiles();
    testRandom();
    testSession();
    std::printf("%d Pruefungen, %d Fehler\n", checks, failures);
    return failures ? 1 : 0;
}
