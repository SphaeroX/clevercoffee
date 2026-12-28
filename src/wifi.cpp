#include "wifi.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mdns.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace silvia::wifi {

namespace {

constexpr char kTag[] = "wifi";
constexpr char kApSsid[] = "Silvia-Setup";
constexpr char kApPassword[] = "CleverCoffee";
constexpr char kTimeZone[] = "CET-1CEST,M3.5.0,M10.5.0/3";

constexpr uint32_t kBackoffMinMs = 1000;
constexpr uint32_t kBackoffMaxMs = 60000;
constexpr uint32_t kAttemptMs = 20000;
constexpr uint32_t kApAfterMs = 180000;

esp_netif_t* s_sta = nullptr;
bool s_started = false;
bool s_hasCredentials = false;
bool s_apOn = false;

std::atomic<bool> s_online{false};
std::atomic<bool> s_dropped{false};   // Trennung seit dem letzten poll()

bool s_connecting = false;
uint32_t s_attemptAt = 0;
uint32_t s_waitMs = 0;
uint32_t s_backoffMs = kBackoffMinMs;
uint32_t s_offlineSince = 0;

uint32_t nowMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

void onEvent(void*, esp_event_base_t base, int32_t id, void*) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_online = false;
        s_dropped = true;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_online = true;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        s_online = false;
    }
}

void setAccessPoint(bool on) {
    if (on == s_apOn) return;
    if (esp_wifi_set_mode(on ? WIFI_MODE_APSTA : WIFI_MODE_STA) != ESP_OK) return;
    if (on) {
        wifi_config_t ap{};
        std::memcpy(ap.ap.ssid, kApSsid, sizeof kApSsid - 1);
        ap.ap.ssid_len = sizeof kApSsid - 1;
        std::memcpy(ap.ap.password, kApPassword, sizeof kApPassword - 1);
        ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
        ap.ap.max_connection = 3;
        ap.ap.channel = 1;
        if (esp_wifi_set_config(WIFI_IF_AP, &ap) != ESP_OK) {
            // Ohne Passwortschutz darf das Netz nicht offen bleiben.
            esp_wifi_set_mode(WIFI_MODE_STA);
            return;
        }
    }
    s_apOn = on;
    ESP_LOGI(kTag, "Setup-Netz %s", on ? "an" : "aus");
}

void startServices(const char* hostname) {
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(hostname);
        mdns_instance_name_set("Silvia");
        mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0);
    }
    setenv("TZ", kTimeZone, 1);
    tzset();
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    sntp.wait_for_sync = false;
    esp_netif_sntp_init(&sntp);
}

bool startWifi(const char* hostname) {
    if (esp_netif_init() != ESP_OK || esp_event_loop_create_default() != ESP_OK) return false;
    s_sta = esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();
    if (!s_sta) return false;
    esp_netif_set_hostname(s_sta, hostname);

    const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&init) != ESP_OK) return false;
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, onEvent, nullptr);
    esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, onEvent, nullptr);

    // Die Zugangsdaten der alten Firmware liegen im NVS des WLAN-Treibers und werden hier unveraendert weiterbenutzt.
    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) return false;
    wifi_config_t stored{};
    s_hasCredentials = esp_wifi_get_config(WIFI_IF_STA, &stored) == ESP_OK && stored.sta.ssid[0] != 0;
    if (esp_wifi_start() != ESP_OK) return false;
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);   // vom gemeinsamen Betrieb mit Bluetooth verlangt
    startServices(hostname);
    return true;
}

} // namespace

void begin(const char* hostname) {
    s_offlineSince = nowMs();
    s_started = startWifi(hostname);
    if (!s_started) ESP_LOGE(kTag, "WLAN nicht verfuegbar, die Maschine arbeitet ohne Netzwerk weiter");
}

void poll() {
    if (!s_started) return;
    const uint32_t now = nowMs();
    if (s_online) {
        s_dropped = false;
        s_connecting = false;
        s_backoffMs = kBackoffMinMs;
        s_waitMs = 0;
        s_offlineSince = now;
        setAccessPoint(false);
        return;
    }
    if (!s_hasCredentials) {
        setAccessPoint(true);
        return;
    }
    if (now - s_offlineSince >= kApAfterMs) setAccessPoint(true);

    const bool dropped = s_dropped.exchange(false);
    if (s_connecting && (dropped || now - s_attemptAt >= kAttemptMs)) {
        s_connecting = false;
        s_attemptAt = now;
        s_waitMs = s_backoffMs + esp_random() % (s_backoffMs / 4);
        s_backoffMs = std::min(s_backoffMs * 2, kBackoffMaxMs);
    }
    if (!s_connecting && now - s_attemptAt >= s_waitMs) {
        s_attemptAt = now;
        s_connecting = true;
        if (const esp_err_t err = esp_wifi_connect(); err != ESP_OK) ESP_LOGW(kTag, "Verbinden: %s", esp_err_to_name(err));
    }
}

Info info() {
    Info out;
    out.accessPoint = s_apOn;
    esp_netif_ip_info_t ip{};
    if (s_online && esp_netif_get_ip_info(s_sta, &ip) == ESP_OK) {
        char text[16];
        out.ip = esp_ip4addr_ntoa(&ip.ip, text, sizeof text);
        wifi_ap_record_t ap{};
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            out.ssid = reinterpret_cast<const char*>(ap.ssid);
            out.rssi = ap.rssi;
        }
    } else if (s_apOn) {
        out.ip = "192.168.4.1";
        out.ssid = kApSsid;
    }
    return out;
}

bool scan(std::vector<Network>& out) {
    if (!s_started || esp_wifi_scan_start(nullptr, true) != ESP_OK) return false;
    uint16_t count = 0;
    esp_wifi_scan_get_ap_num(&count);
    std::vector<wifi_ap_record_t> records(std::min<uint16_t>(count, 24));
    count = static_cast<uint16_t>(records.size());
    if (count == 0) {
        esp_wifi_clear_ap_list();
        return true;
    }
    if (esp_wifi_scan_get_ap_records(&count, records.data()) != ESP_OK) return false;
    records.resize(count);
    // Vom Treiber nach Signalstaerke sortiert: Der erste Eintrag je Name ist der staerkste.
    for (const wifi_ap_record_t& r : records) {
        const std::string ssid = reinterpret_cast<const char*>(r.ssid);
        const bool known = std::any_of(out.begin(), out.end(), [&](const Network& n) { return n.ssid == ssid; });
        if (!ssid.empty() && !known) out.push_back({ssid, r.rssi, r.authmode != WIFI_AUTH_OPEN});
    }
    return true;
}

bool saveCredentials(const std::string& ssid, const std::string& password) {
    wifi_config_t config{};
    if (!s_started || ssid.empty() || ssid.size() > sizeof config.sta.ssid || password.size() > sizeof config.sta.password) return false;
    std::memcpy(config.sta.ssid, ssid.data(), ssid.size());
    std::memcpy(config.sta.password, password.data(), password.size());
    config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    config.sta.threshold.authmode = password.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    config.sta.pmf_cfg.capable = true;
    // Nur einen laufenden Verbindungsversuch abbrechen, er verhindert das Speichern. Eine bestehende Verbindung
    // bleibt bis zum Neustart, damit die Antwort noch beim Browser ankommt.
    if (!s_online) esp_wifi_disconnect();
    return esp_wifi_set_config(WIFI_IF_STA, &config) == ESP_OK;
}

} // namespace silvia::wifi
