// NimBLE-Anbindung. Alle Rueckrufe und der Takt laufen in der NimBLE-Host-Task auf Core 0;
// andere Tasks tauschen nur ueber `shared` aus (kurze kritische Abschnitte).
#include "scale/scale.h"

#include "session.h"

#include "esp_bt.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

#include <cstdio>
#include <cstring>

// Ohne GATT-Server bleibt die Rueckfrage der Bookoo nach der Paketgroesse unbeantwortet: verbunden, aber keine Messwerte.
// Eine vorhandene sdkconfig.silvia uebernimmt Aenderungen aus sdkconfig.defaults nicht von selbst.
#if !CONFIG_BT_NIMBLE_GATT_SERVER
#error "sdkconfig.silvia ist veraltet (GATT-Server fehlt): Datei loeschen und neu bauen"
#endif

namespace silvia::scale {
namespace {

constexpr char kTag[] = "scale";
constexpr uint32_t kTickMs = 50;
constexpr uint32_t kFreshMs = 1000;
constexpr int kMaxServices = 16;

uint32_t nowMs() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

enum class Order : uint8_t { Tare, TimerStart, TimerStop };

struct Shared {
    Reading reading;             // ohne `valid`, das entsteht beim Lesen
    bool hasWeight = false;
    uint32_t weightAt = 0;
    bool active = false;
    uint64_t preferred = 0;
    Order orders[8] = {};
    uint8_t orderCount = 0;
};

/// Nur zur Fehlersuche; geschrieben von der NimBLE-Task, gelesen unter `lock`.
struct Trace {
    int8_t rssi = 0;             // letzte Anzeige der Waage, 0 = nie gehoert
    uint16_t connects = 0;
    uint16_t failedConnects = 0;
    uint32_t packets = 0;        // Benachrichtigungen seit dem letzten Verbinden
    uint32_t foreign = 0;        // davon von einem anderen Merkmal
    int reason = 0;              // letzter Trenngrund, 0 = keiner
    uint8_t type = 0;
    uint16_t notifyHandle = 0;
    uint16_t cccdHandle = 0;
    uint16_t mtu = 0;            // ausgehandelt, 0 = nie
    uint8_t head[20] = {};       // Anfang des letzten Pakets
    uint8_t headLen = 0;
};

portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
Shared shared;
Trace trace;

template <class Change> void note(Change change) {
    portENTER_CRITICAL(&lock);
    change(trace);
    portEXIT_CRITICAL(&lock);
}

int onGapEvent(ble_gap_event* event, void*);

class NimbleRadio final : public Radio {
  public:
    bool startScan(bool fast) override {
        ble_gap_disc_params params{};
        // Aktiv, weil viele Waagen den Namen nur in der Scan-Antwort senden. Kurze Fenster lassen dem WLAN Zeit.
        params.itvl = BLE_GAP_SCAN_ITVL_MS(fast ? 100 : 300);
        params.window = BLE_GAP_SCAN_WIN_MS(30);
        return check(ble_gap_disc(ownAddress, BLE_HS_FOREVER, &params, onGapEvent, nullptr), "Suche");
    }

    void stopScan() override {
        if (ble_gap_disc_active()) ble_gap_disc_cancel();
    }

    bool connect(const Address& address) override {
        ble_addr_t peer{};
        peer.type = address.type;
        for (int i = 0; i < 6; ++i) peer.val[i] = static_cast<uint8_t>(address.mac >> (8 * i));
        ble_gap_conn_params params{};
        params.scan_itvl = BLE_GAP_SCAN_ITVL_MS(60);
        params.scan_window = BLE_GAP_SCAN_WIN_MS(30);
        params.itvl_min = BLE_GAP_CONN_ITVL_MS(30);
        params.itvl_max = BLE_GAP_CONN_ITVL_MS(50);
        params.supervision_timeout = BLE_GAP_SUPERVISION_TIMEOUT_MS(5000);
        return check(ble_gap_connect(ownAddress, &peer, 5000, &params, onGapEvent, nullptr), "Verbinden");
    }

    void cancelConnect() override { ble_gap_conn_cancel(); }

    bool prepare() override {
        matcher.reset();
        serviceCount = 0;
        cccdHandle = 0;
        cccdPassed = false;
        // Zuerst die Paketgroesse aushandeln; manche Waagen senden sonst keine Messwerte. Die Bookoo fragt selbst danach,
        // dann meldet NimBLE hier BLE_HS_EALREADY und es geht gleich weiter.
        if (check(ble_gattc_exchange_mtu(connection, onMtu, nullptr), "Paketgroesse")) return true;
        return discover();
    }

    bool write(const Packet& packet) override {
        const int rc = match.writeNoResponse
                           ? ble_gattc_write_no_rsp_flat(connection, match.writeHandle, packet.data, packet.len)
                           : ble_gattc_write_flat(connection, match.writeHandle, packet.data, packet.len, nullptr, nullptr);
        return check(rc, "Senden");
    }

    void disconnect() override {
        if (connection != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
    }

    void reset() override {
        ESP_LOGW(kTag, "Bluetooth antwortet nicht, Neustart des Funkstapels");
        ble_hs_sched_reset(BLE_HS_ETIMEOUT);
    }

    uint8_t ownAddress = 0;
    uint16_t connection = BLE_HS_CONN_HANDLE_NONE;
    ProfileMatcher::Match match;

  private:
    bool discover() { return check(ble_gattc_disc_all_svcs(connection, onService, nullptr), "Dienstsuche"); }

    static int onMtu(uint16_t conn, const ble_gatt_error* error, uint16_t mtu, void*);
    static int onService(uint16_t conn, const ble_gatt_error* error, const ble_gatt_svc* service, void*);
    static int onCharacteristic(uint16_t conn, const ble_gatt_error* error, const ble_gatt_chr* chr, void*);
    static int onDescriptor(uint16_t conn, const ble_gatt_error* error, uint16_t, const ble_gatt_dsc* dsc, void*);
    static int onSubscribed(uint16_t conn, const ble_gatt_error* error, ble_gatt_attr*, void*);

    static bool check(int rc, const char* what) {
        if (rc != 0) ESP_LOGD(kTag, "%s: Fehler %d", what, rc);
        return rc == 0;
    }

    struct Service {
        Uuid uuid;
        uint16_t start;
        uint16_t end;
    };
    Service services[kMaxServices] = {};
    int serviceCount = 0;
    ProfileMatcher matcher;
    uint16_t cccdHandle = 0;
    bool cccdPassed = false;   // naechste Characteristic erreicht
};

NimbleRadio radio;
Session session(radio);
ble_npl_callout tickTimer;

Uuid toUuid(const ble_uuid_any_t& in) {
    if (in.u.type == BLE_UUID_TYPE_16) return uuid16(in.u16.value);
    Uuid out{};
    if (in.u.type == BLE_UUID_TYPE_128) std::memcpy(out.b, in.u128.value, sizeof out.b);
    return out;
}

void publish() {
    Reading next;
    if (session.active()) {
        switch (session.state()) {
        case Session::State::Down: break;
        case Session::State::Online: next.link = Link::Connected; break;
        case Session::State::Connecting:
        case Session::State::Preparing: next.link = Link::Connecting; break;
        default: next.link = Link::Searching; break;
        }
    }
    if (next.link == Link::Connected) {
        static_assert(sizeof next.name == 24);
        std::strncpy(next.name, session.name(), sizeof next.name - 1);
        formatMac(session.mac(), next.address);
        next.grams = session.grams();
    }
    portENTER_CRITICAL(&lock);
    shared.reading = next;
    shared.hasWeight = session.hasWeight();
    shared.weightAt = session.weightAt();
    portEXIT_CRITICAL(&lock);
}

void onTick(ble_npl_event*) {
    Order orders[8];
    uint8_t count;
    bool active;
    uint64_t preferred;
    portENTER_CRITICAL(&lock);
    count = shared.orderCount;
    std::memcpy(orders, shared.orders, sizeof orders);
    shared.orderCount = 0;
    active = shared.active;
    preferred = shared.preferred;
    portEXIT_CRITICAL(&lock);

    const uint32_t now = nowMs();
    // Auftraege zuerst: Beim Ausschalten im Bezug kommen Timerstopp und Abschalten im selben Takt.
    for (uint8_t i = 0; i < count; ++i) {
        switch (orders[i]) {
        case Order::Tare: session.tare(now); break;
        case Order::TimerStart: session.startTimer(now); break;
        case Order::TimerStop: session.stopTimer(now); break;
        }
    }
    session.setActive(now, active);
    session.setPreferred(now, preferred);
    session.tick(now);
    publish();
    ble_npl_callout_reset(&tickTimer, ble_npl_time_ms_to_ticks32(kTickMs));
}

int NimbleRadio::onMtu(uint16_t conn, const ble_gatt_error*, uint16_t, void*) {
    if (conn != radio.connection) return BLE_HS_EDONE;
    // Lehnt die Waage ab, gilt die Standardgroesse weiter.
    if (!radio.discover()) session.onPrepareFailed(nowMs());
    return 0;
}

int NimbleRadio::onService(uint16_t conn, const ble_gatt_error* error, const ble_gatt_svc* service, void*) {
    if (conn != radio.connection) return BLE_HS_EDONE;
    if (error->status == 0) {
        if (radio.serviceCount < kMaxServices) {
            radio.services[radio.serviceCount++] = {toUuid(service->uuid), service->start_handle, service->end_handle};
        }
        return 0;
    }
    if (error->status != BLE_HS_EDONE ||
        !check(ble_gattc_disc_all_chrs(conn, 1, 0xffff, onCharacteristic, nullptr), "Merkmalsuche")) {
        session.onPrepareFailed(nowMs());
    }
    return 0;
}

int NimbleRadio::onCharacteristic(uint16_t conn, const ble_gatt_error* error, const ble_gatt_chr* chr, void*) {
    if (conn != radio.connection) return BLE_HS_EDONE;
    if (error->status == 0) {
        for (int i = 0; i < radio.serviceCount; ++i) {
            const Service& s = radio.services[i];
            if (chr->val_handle < s.start || chr->val_handle > s.end) continue;
            radio.matcher.add(s.uuid, toUuid(chr->uuid), chr->val_handle, s.end,
                              chr->properties & BLE_GATT_CHR_PROP_NOTIFY, chr->properties & BLE_GATT_CHR_PROP_WRITE,
                              chr->properties & BLE_GATT_CHR_PROP_WRITE_NO_RSP);
            break;
        }
        return 0;
    }
    radio.match = radio.matcher.result();
    const auto& m = radio.match;
    if (error->status != BLE_HS_EDONE || m.type == Type::None) {
        ESP_LOGW(kTag, "Kein bekanntes Waagenprotokoll gefunden (%d)", error->status);
        session.onPrepareFailed(nowMs());
    } else if (m.notifyHandle >= m.notifyEnd) {
        session.onPrepared(nowMs(), m.type); // kein Platz fuer einen Deskriptor, die Waage sendet von selbst
    } else if (!check(ble_gattc_disc_all_dscs(conn, m.notifyHandle, m.notifyEnd, onDescriptor, nullptr), "Deskriptorsuche")) {
        session.onPrepareFailed(nowMs());
    }
    return 0;
}

int NimbleRadio::onDescriptor(uint16_t conn, const ble_gatt_error* error, uint16_t, const ble_gatt_dsc* dsc, void*) {
    if (conn != radio.connection) return BLE_HS_EDONE;
    if (error->status == 0) {
        const uint16_t uuid = ble_uuid_u16(&dsc->uuid.u);
        if (uuid == BLE_ATT_UUID_CHARACTERISTIC) radio.cccdPassed = true;
        if (uuid == BLE_GATT_DSC_CLT_CFG_UUID16 && !radio.cccdPassed && !radio.cccdHandle) radio.cccdHandle = dsc->handle;
        return 0;
    }
    static constexpr uint8_t kNotifyOn[2] = {1, 0};
    note([](Trace& t) {
        t.type = static_cast<uint8_t>(radio.match.type);
        t.notifyHandle = radio.match.notifyHandle;
        t.cccdHandle = radio.cccdHandle;
    });
    if (error->status != BLE_HS_EDONE) {
        session.onPrepareFailed(nowMs());
    } else if (!radio.cccdHandle) {
        session.onPrepared(nowMs(), radio.match.type);
    } else if (!check(ble_gattc_write_flat(conn, radio.cccdHandle, kNotifyOn, sizeof kNotifyOn, onSubscribed, nullptr),
                      "Benachrichtigung")) {
        session.onPrepareFailed(nowMs());
    }
    return 0;
}

int NimbleRadio::onSubscribed(uint16_t conn, const ble_gatt_error* error, ble_gatt_attr*, void*) {
    if (conn != radio.connection) return BLE_HS_EDONE;
    if (error->status == 0) {
        session.onPrepared(nowMs(), radio.match.type);
    } else {
        session.onPrepareFailed(nowMs());
    }
    return 0;
}

void onAdvertisement(const ble_gap_disc_desc& d) {
    if (d.event_type == BLE_HCI_ADV_RPT_EVTYPE_NONCONN_IND) return;
    Address address;
    address.type = d.addr.type;
    for (int i = 5; i >= 0; --i) address.mac = address.mac << 8 | d.addr.val[i];
    char name[24];
    advertisedName(d.data, d.length_data, name, sizeof name);
    if (supportedName(name)) note([&](Trace& t) { t.rssi = d.rssi; });
    session.onAdvertisement(nowMs(), address, name);
}

int onGapEvent(ble_gap_event* event, void*) {
    const uint32_t now = nowMs();
    switch (event->type) {
    case BLE_GAP_EVENT_DISC: onAdvertisement(event->disc); return 0;
    case BLE_GAP_EVENT_DISC_COMPLETE: session.onScanStopped(now); break;
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            radio.connection = event->connect.conn_handle;
            note([](Trace& t) {
                ++t.connects;
                t.packets = t.foreign = 0;
                t.headLen = 0;
            });
            session.onConnected(now);
        } else {
            radio.connection = BLE_HS_CONN_HANDLE_NONE;
            note([](Trace& t) { ++t.failedConnects; });
            session.onConnectFailed(now);
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(kTag, "Waage getrennt (%d)", event->disconnect.reason);
        note([&](Trace& t) { t.reason = event->disconnect.reason; });
        radio.connection = BLE_HS_CONN_HANDLE_NONE;
        session.onDisconnected(now);
        break;
    case BLE_GAP_EVENT_MTU: note([&](Trace& t) { t.mtu = event->mtu.value; }); return 0;
    case BLE_GAP_EVENT_NOTIFY_RX: {
        if (event->notify_rx.conn_handle != radio.connection) return 0;
        uint8_t data[64];
        uint16_t len = 0;
        const bool whole = ble_hs_mbuf_to_flat(event->notify_rx.om, data, sizeof data, &len) == 0;
        const bool ours = event->notify_rx.attr_handle == radio.match.notifyHandle;
        note([&](Trace& t) {
            ++t.packets;
            if (!ours) ++t.foreign;
            t.headLen = static_cast<uint8_t>(len < sizeof t.head ? len : sizeof t.head);
            std::memcpy(t.head, data, t.headLen);
        });
        if (!whole || !ours) return 0;
        session.onData(now, data, len);
        break;
    }
    default: return 0;
    }
    publish();
    return 0;
}

void onSync() {
    if (ble_hs_util_ensure_addr(0) != 0 || ble_hs_id_infer_auto(0, &radio.ownAddress) != 0) {
        ESP_LOGE(kTag, "Keine Bluetooth-Adresse");
        return;
    }
    esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_DEFAULT, ESP_PWR_LVL_P9);
    session.onReady(nowMs(), true);
}

void onReset(int reason) {
    ESP_LOGW(kTag, "Bluetooth-Reset (%d)", reason);
    radio.connection = BLE_HS_CONN_HANDLE_NONE;
    session.onReady(nowMs(), false);
    publish();
}

void hostTask(void*) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void order(Order what) {
    portENTER_CRITICAL(&lock);
    if (shared.reading.link == Link::Connected && shared.orderCount < sizeof shared.orders / sizeof shared.orders[0]) {
        shared.orders[shared.orderCount++] = what;
    }
    portEXIT_CRITICAL(&lock);
}

} // namespace

bool begin() {
    static bool started = false;
    if (started) return true;
    if (const esp_err_t err = nimble_port_init(); err != ESP_OK) {
        ESP_LOGE(kTag, "Bluetooth nicht verfuegbar: %s", esp_err_to_name(err));
        return false;
    }
    started = true;
    ble_hs_cfg.sync_cb = onSync;
    ble_hs_cfg.reset_cb = onReset;
    ble_npl_callout_init(&tickTimer, nimble_port_get_dflt_eventq(), onTick, nullptr);
    ble_npl_callout_reset(&tickTimer, ble_npl_time_ms_to_ticks32(kTickMs));
    nimble_port_freertos_init(hostTask);
    return true;
}

void setActive(bool active) {
    portENTER_CRITICAL(&lock);
    shared.active = active;
    portEXIT_CRITICAL(&lock);
}

void setPreferred(const char* address) {
    const uint64_t mac = parseMac(address);
    if (mac == 0 && address && address[0] != '\0') {
        ESP_LOGW(kTag, "Ungueltige Waagenadresse ignoriert");
        return;
    }
    portENTER_CRITICAL(&lock);
    shared.preferred = mac;
    portEXIT_CRITICAL(&lock);
}

Reading read() {
    portENTER_CRITICAL(&lock);
    Reading out = shared.reading;
    const bool hasWeight = shared.hasWeight;
    const uint32_t weightAt = shared.weightAt;
    portEXIT_CRITICAL(&lock);
    // Der Messwert kann nach diesem Zeitpunkt nicht mehr juenger werden, die Differenz ist nie negativ.
    out.valid = out.link == Link::Connected && hasWeight && nowMs() - weightAt < kFreshMs;
    return out;
}

void describe(char* out, size_t size) {
    portENTER_CRITICAL(&lock);
    const Trace t = trace;
    portEXIT_CRITICAL(&lock);
    char head[2 * sizeof t.head + 1] = "";
    for (int i = 0; i < t.headLen; ++i) std::snprintf(head + 2 * i, 3, "%02x", t.head[i]);
    std::snprintf(out, size, "Signal %d dBm, verbunden %u, gescheitert %u, Typ %u, Merkmal %u/%u, MTU %u, Pakete %lu (fremd %lu), zuletzt %s, Trenngrund %d",
                  t.rssi, t.connects, t.failedConnects, t.type, t.notifyHandle, t.cccdHandle, t.mtu, static_cast<unsigned long>(t.packets),
                  static_cast<unsigned long>(t.foreign), head[0] ? head : "-", t.reason);
}

void tare() { order(Order::Tare); }
void startTimer() { order(Order::TimerStart); }
void stopTimer() { order(Order::TimerStop); }

} // namespace silvia::scale
