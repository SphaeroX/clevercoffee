#include "web_server.h"

#include "auth.h"
#include "board.h"
#include "control.h"
#include "generated/web_page.h"
#include "history.h"
#include "logic/config_json.h"
#include "logic/json_writer.h"
#include "logic/own_host.h"
#include "logic/state_json.h"
#include "ota.h"
#include "scale/scale.h"
#include "shot_log.h"
#include "store.h"
#include "system.h"
#include "wifi.h"

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>
#include <memory>
#include <strings.h>

namespace silvia::web_server {

namespace {

constexpr char kTag[] = "web";
constexpr size_t kMaxBody = 8 * 1024;
constexpr size_t kOtaChunk = 4096;
constexpr size_t kMaxDrain = 2 * 1024 * 1024;   // mehr als jede passende Firmware
constexpr int kMaxStalls = 3;   // je 5 s ohne Daten
// Obergrenzen je Anfrage: Alle Anfragen teilen sich eine Task, ein troepfelnder Client darf sie nicht festhalten.
constexpr int kBodySeconds = 10;
constexpr int kFirmwareSeconds = 300;
constexpr int kDrainSeconds = 2;
constexpr int kFirmwareDrainSeconds = 45;

httpd_handle_t s_server = nullptr;
std::string s_hostname;   // ein neuer Name gilt erst nach dem Neustart
std::vector<std::string> s_notes;
std::atomic<bool> s_pushQueued{false};

// --- Antworten ---

esp_err_t sendJson(httpd_req_t* req, const std::string& body, const char* status = "200 OK") {
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body.data(), static_cast<ssize_t>(body.size()));
}

esp_err_t sendOk(httpd_req_t* req) {
    return sendJson(req, R"({"ok":true})");
}

esp_err_t sendError(httpd_req_t* req, const char* status, std::string_view message) {
    JsonWriter w;
    w.beginObject().string("error", message).endObject();
    return sendJson(req, w.str(), status);
}

int64_t deadlineIn(int seconds) {
    return esp_timer_get_time() + seconds * 1'000'000LL;
}

constexpr char kBadRequest[] = "400 Bad Request";
constexpr char kForbidden[] = "403 Forbidden";
constexpr char kConflict[] = "409 Conflict";
constexpr char kTooLarge[] = "413 Content Too Large";
constexpr char kServerError[] = "500 Internal Server Error";
constexpr char kUnavailable[] = "503 Service Unavailable";

/// Lehnt eine Anfrage ab, deren Koerper noch nicht gelesen ist, und schliesst die Verbindung.
/// Der Rest wird vorher verworfen: Ein Schliessen mit ungelesenen Daten wuerde die Antwort verschlucken.
esp_err_t refuseBody(httpd_req_t* req, const char* status, const char* message, size_t drain = 2 * kMaxBody, int seconds = kDrainSeconds) {
    httpd_resp_set_hdr(req, "Connection", "close");
    sendError(req, status, message);
    const int64_t deadline = deadlineIn(seconds);
    char scrap[256];
    for (int got; drain >= sizeof scrap && esp_timer_get_time() < deadline && (got = httpd_req_recv(req, scrap, sizeof scrap)) > 0;) drain -= static_cast<size_t>(got);
    return ESP_FAIL;
}

// --- Zugriffsschutz ---

std::string header(httpd_req_t* req, const char* name) {
    const size_t length = httpd_req_get_hdr_value_len(req, name);
    if (length == 0) return {};
    std::string value(length + 1, '\0');
    if (httpd_req_get_hdr_value_str(req, name, value.data(), value.size()) != ESP_OK) return {};
    value.resize(length);
    return value;
}

bool sameOrigin(httpd_req_t* req, const std::string& host) {
    const std::string origin = header(req, "Origin");
    if (origin.empty()) return true;
    const size_t scheme = origin.find("://");
    return scheme != std::string::npos && strcasecmp(origin.c_str() + scheme + 3, host.c_str()) == 0;
}

enum class Access { Granted, Denied };

/// Beantwortet abgelehnte Anfragen selbst.
Access checkAccess(httpd_req_t* req, bool writing) {
    // Einen Koerper, den der Handler nicht liest, wuerde der Server danach ohne Zeitgrenze verwerfen.
    if (!writing && req->content_len > 0) {
        refuseBody(req, kBadRequest, "Diese Anfrage darf keinen Inhalt haben");
        return Access::Denied;
    }
    const auto config = std::make_unique<AppConfig>(control::config());
    const std::string host = header(req, "Host");
    if (!ownHost(host, s_hostname) || !sameOrigin(req, host)) {
        refuseBody(req, kForbidden, "Bitte die Maschine über ihre IP-Adresse oder ihren Netzwerknamen aufrufen");
        return Access::Denied;
    }
    if (config->auth.enabled && !auth::check(config->auth, header(req, "Authorization"))) {
        httpd_resp_set_hdr(req, "WWW-Authenticate", R"(Basic realm="Silvia", charset="UTF-8")");
        refuseBody(req, "401 Unauthorized", "Anmeldung erforderlich");
        return Access::Denied;
    }
    if (writing && header(req, "X-Silvia") != "1") {
        refuseBody(req, kForbidden, "Der Header X-Silvia fehlt");
        return Access::Denied;
    }
    return Access::Granted;
}

struct Route {
    const char* path;
    httpd_method_t method;
    esp_err_t (*handler)(httpd_req_t*);
};

esp_err_t dispatch(httpd_req_t* req) {
    const auto* route = static_cast<const Route*>(req->user_ctx);
    if (checkAccess(req, route->method == HTTP_POST) != Access::Granted) return ESP_FAIL;
    return route->handler(req);
}

// --- Anfragekoerper ---

/// Liest hoechstens `size` Bytes; <= 0 bei Abbruch oder Zeitueberschreitung.
int receive(httpd_req_t* req, char* data, size_t size, int64_t deadline) {
    for (int stalls = 0; stalls < kMaxStalls && esp_timer_get_time() < deadline; ++stalls) {
        const int got = httpd_req_recv(req, data, size);
        if (got != HTTPD_SOCK_ERR_TIMEOUT) return got;
    }
    return -1;
}

/// false = Fehler wurde bereits beantwortet.
bool readBody(httpd_req_t* req, std::string& body) {
    if (req->content_len > kMaxBody) {
        refuseBody(req, kTooLarge, "Die Anfrage ist zu groß");
        return false;
    }
    const int64_t deadline = deadlineIn(kBodySeconds);
    body.resize(req->content_len);
    for (size_t done = 0; done < body.size();) {
        const int got = receive(req, body.data() + done, body.size() - done, deadline);
        if (got <= 0) return false;
        done += static_cast<size_t>(got);
    }
    return true;
}

struct JsonDelete {
    void operator()(cJSON* node) const { cJSON_Delete(node); }
};
using JsonPtr = std::unique_ptr<cJSON, JsonDelete>;

const char* textField(const cJSON* root, const char* key) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(root, key);
    return cJSON_IsString(item) ? item->valuestring : nullptr;
}

// --- Texte fuer abgelehnte Befehle ---

const char* rejection(Command cmd, const Status& s) {
    if (cmd == Command::Tare) return "Die Waage ist nicht verbunden";
    if (cmd == Command::ClearFault) return s.fault == Fault::None ? "Es liegt kein Fehler vor" : "Die Ursache des Fehlers besteht noch";
    switch (s.state) {
    case State::Unconfigured: return "Die Hardware ist noch nicht bestätigt";
    case State::Fault: return "Zuerst den Fehler quittieren";
    case State::Standby: return "Die Maschine ist ausgeschaltet";
    case State::Brewing:
    case State::Flushing: return "Während eines Bezugs nicht möglich";
    case State::Backflush: return "Während des Rückspülens nicht möglich";
    case State::Autotune: return "Während Autotune nicht möglich";
    case State::Steam: return "Im Dampfbetrieb nicht möglich";
    default: break;
    }
    if (cmd == Command::BackflushStart) return "Der Boiler ist zum Durchwärmen gerade zu heiß, bitte warten, bis er abgekühlt ist";
    if (cmd == Command::AutotuneStart) return "Autotune geht erst, wenn die Maschine durchgewärmt ist und der Boiler auf Brühtemperatur steht";
    return "Im Moment nicht möglich";
}

esp_err_t sendRejection(httpd_req_t* req, Command cmd, control::Result result) {
    if (result == control::Result::Busy) return sendError(req, kUnavailable, "Die Steuerung antwortet nicht");
    return sendError(req, kConflict, rejection(cmd, control::status()));
}

/// Die Maschine liess sich fuer einen Neustart nicht anhalten.
esp_err_t sendHoldRefused(httpd_req_t* req, control::Result result) {
    if (result == control::Result::Busy) return sendError(req, kUnavailable, "Die Steuerung antwortet nicht");
    return sendError(req, kConflict, "Bitte warten, bis der laufende Vorgang beendet ist");
}

// --- Handler ---

esp_err_t getPage(httpd_req_t* req) {
    httpd_resp_set_hdr(req, "ETag", kWebPageEtag);
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    if (header(req, "If-None-Match") == kWebPageEtag) {
        httpd_resp_set_status(req, "304 Not Modified");
        return httpd_resp_send(req, nullptr, 0);
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "Content-Security-Policy",
                       "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; img-src 'self' data: blob:; "
                       "connect-src 'self' ws:; base-uri 'none'; form-action 'none'; frame-ancestors 'none'");
    return httpd_resp_send(req, reinterpret_cast<const char*>(kWebPage), sizeof kWebPage);
}

std::string liveJson() {
    static constexpr const char* kLinks[] = {"off", "searching", "connecting", "connected"};
    uint32_t revision = 0;
    const auto config = std::make_unique<AppConfig>(control::config(&revision));
    const Settings& s = config->machine;
    return stateJson({
        .status = control::status(),
        .scaleLink = kLinks[static_cast<size_t>(scale::read().link)],
        .bean = s.beans[s.activeBean].name,
        .shotSeq = shot_log::lastSeq(),
        .revision = revision,
        .storageOk = store::healthy(),
    });
}

esp_err_t getState(httpd_req_t* req) {
    return sendJson(req, liveJson());
}

esp_err_t getSettings(httpd_req_t* req) {
    const auto config = std::make_unique<AppConfig>(control::config());
    return sendJson(req, settingsJson(*config));
}

/// Eine neue Verdrahtung gilt nur nach einem Neustart; Speichern und Neustart gehoeren deshalb untrennbar zusammen.
/// Die Maschine ist hier schon angehalten, die Einstellungen sind uebernommen, aber noch nicht im Flash.
esp_err_t finishHardwareChange(httpd_req_t* req) {
    if (!store::flushConfig()) {
        control::resume();
        return sendError(req, kServerError, "Die Einstellungen konnten nicht gespeichert werden. Es gilt weiter der alte Stand, die Maschine ist jetzt aus.");
    }
    ota::confirm();
    const auto config = std::make_unique<AppConfig>(control::config());
    sendJson(req, restartingJson(*config));
    system::restartSoon();
    return ESP_OK;
}

esp_err_t postSettings(httpd_req_t* req) {
    std::string body;
    if (!readBody(req, body)) return ESP_FAIL;
    const auto config = std::make_unique<AppConfig>();
    // Lernt die Maschine genau jetzt einen Wert, wird das Teilobjekt auf den neuen Stand angewendet.
    for (int attempt = 0; attempt < 3; ++attempt) {
        uint32_t revision = 0;
        *config = control::config(&revision);
        const HardwareConfig hw = config->machine.hw;
        std::string error;
        if (!applyPatch(body.data(), body.size(), *config, error)) return sendError(req, kBadRequest, error);
        const bool restart = !sameHardware(hw, config->machine.hw);
        const control::Result result = restart ? control::applyAndHold(*config, revision) : control::applyConfig(*config, revision);
        if (result == control::Result::Conflict) continue;
        if (restart) return result == control::Result::Ok ? finishHardwareChange(req) : sendHoldRefused(req, result);
        if (result != control::Result::Ok) return sendError(req, kUnavailable, "Die Steuerung antwortet nicht");
        return getSettings(req);
    }
    return sendError(req, kConflict, "Die Einstellungen haben sich gerade geändert, bitte erneut speichern");
}

esp_err_t postCommand(httpd_req_t* req) {
    std::string body;
    if (!readBody(req, body)) return ESP_FAIL;
    const JsonPtr root(parseJson(body.data(), body.size()));
    const char* name = textField(root.get(), "cmd");
    if (!name) return sendError(req, kBadRequest, "Feld „cmd“ fehlt");
    const std::string_view cmd = name;

    if (cmd == "restart") {
        const control::Result result = control::suspend(false);
        if (result != control::Result::Ok) return sendHoldRefused(req, result);
        ota::confirm();
        system::restartSoon();
        return sendOk(req);
    }
    if (cmd == "clear_shots") {
        shot_log::clear();
        return sendOk(req);
    }
    if (cmd == "scale_forget") {
        return control::forgetScale() == control::Result::Ok ? sendOk(req) : sendError(req, kUnavailable, "Die Steuerung antwortet nicht");
    }
    static constexpr struct {
        std::string_view name;
        Command command;
    } kCommands[] = {
        {"on", Command::PowerOn},
        {"off", Command::PowerOff},
        {"steam_on", Command::SteamOn},
        {"steam_off", Command::SteamOff},
        {"backflush_start", Command::BackflushStart},
        {"backflush_stop", Command::BackflushStop},
        {"autotune_start", Command::AutotuneStart},
        {"autotune_stop", Command::AutotuneStop},
        {"clear_fault", Command::ClearFault},
        {"tare", Command::Tare},
    };
    for (const auto& entry : kCommands) {
        if (cmd != entry.name) continue;
        const control::Result result = control::command(entry.command);
        return result == control::Result::Ok ? sendOk(req) : sendRejection(req, entry.command, result);
    }
    return sendError(req, kBadRequest, "Unbekannter Befehl");
}

esp_err_t getHistory(httpd_req_t* req) {
    const history::Snapshot data = history::snapshot();
    if (!data.points) return sendError(req, kUnavailable, "Zu wenig Speicher");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    std::string chunk;
    chunk.reserve(1100);
    bool ok = true;
    const auto flush = [&](size_t above) {
        if (ok && chunk.size() > above) {
            ok = httpd_resp_send_chunk(req, chunk.data(), static_cast<ssize_t>(chunk.size())) == ESP_OK;
            chunk.clear();
        }
    };
    const auto series = [&](const char* name, auto&& format) {
        chunk += std::string(",\"") + name + "\":[";
        for (size_t i = 0; ok && i < data.count; ++i) {
            char text[16];
            format(data.points[i], text, sizeof text);
            if (i) chunk += ',';
            chunk += text;
            flush(1000);
        }
        chunk += ']';
    };
    chunk = "{\"dt\":" + std::to_string(history::kIntervalS);
    series("temp", [](const history::Point& p, char* text, size_t size) {
        if (p.centiTemp == history::Point::kNoTemp) std::snprintf(text, size, "null");
        else std::snprintf(text, size, "%.1f", p.centiTemp / 100.0);
    });
    series("set", [](const history::Point& p, char* text, size_t size) { std::snprintf(text, size, "%.1f", p.centiSet / 100.0); });
    series("power", [](const history::Point& p, char* text, size_t size) { std::snprintf(text, size, "%.1f", p.halfPower / 2.0); });
    chunk += '}';
    flush(0);
    return ok ? httpd_resp_send_chunk(req, nullptr, 0) : ESP_FAIL;
}

esp_err_t getShots(httpd_req_t* req) {
    const auto log = std::make_unique<shot_log::Log>();
    shot_log::copy(*log);
    JsonWriter w;
    w.beginObject().beginArray("shots");
    for (uint32_t i = 0; i < log->count; ++i) {
        const Shot& s = log->shots[i];
        w.beginObject()
            .integer("seq", s.seq)
            .integer("time", s.unixTime)
            .fixed("seconds", s.seconds, 1)
            .fixed("startC", s.startC, 1)
            .fixed("minC", s.minC, 1)
            .fixed("setC", s.setC, 1)
            .fixed("grams", s.grams, 1)
            .fixed("extract", s.extractS, 1)
            .fixed("goal", s.goalS, 1)
            .fixed("target", s.targetG, 1)
            .fixed("dose", s.doseG, 1)
            .number("grind", s.grind)
            .string("bean", s.bean)
            .endObject();
    }
    w.endArray();
    // Eine Empfehlung je Bohne, in der Reihenfolge der Einstellungen.
    const auto config = std::make_unique<AppConfig>(control::config());
    writeAdvice(w, config->machine, log->shots.data(), log->count);
    w.endObject();
    return sendJson(req, w.str());
}

/// {"seq":12,"grind":10.5}: Mahlgrad eines Bezugs berichtigen, 0 = unbekannt. {"seq":12,"delete":true}: loeschen. Antwort wie GET.
esp_err_t postShots(httpd_req_t* req) {
    std::string body;
    if (!readBody(req, body)) return ESP_FAIL;
    const JsonPtr root(parseJson(body.data(), body.size()));
    const cJSON* seq = cJSON_GetObjectItemCaseSensitive(root.get(), "seq");
    const cJSON* grind = cJSON_GetObjectItemCaseSensitive(root.get(), "grind");
    const cJSON* remove = cJSON_GetObjectItemCaseSensitive(root.get(), "delete");
    if (!cJSON_IsNumber(seq) || !(seq->valuedouble >= 1 && seq->valuedouble <= UINT32_MAX)) {
        return sendError(req, kBadRequest, "Feld „seq“ fehlt");
    }
    if (remove && (!cJSON_IsTrue(remove) || grind)) return sendError(req, kBadRequest, "„delete“ muss true sein und allein stehen");
    if (!remove && (!cJSON_IsNumber(grind) ||
        !(grind->valuedouble == 0 || (grind->valuedouble >= 0.01 && grind->valuedouble <= kMaxGrind)))) {
        return sendError(req, kBadRequest, "Der Mahlgrad muss zwischen 0,01 und 500 liegen, oder 0 für unbekannt");
    }
    const auto number = static_cast<uint32_t>(seq->valuedouble);
    switch (remove ? control::deleteShot(number) : control::correctGrind(number, static_cast<float>(grind->valuedouble))) {
    case control::Result::Ok: return getShots(req);
    case control::Result::Rejected: return sendError(req, kConflict, "Diesen Bezug gibt es nicht mehr");
    default: return sendError(req, kUnavailable, "Die Steuerung antwortet nicht");
    }
}

esp_err_t getInfo(httpd_req_t* req) {
    const wifi::Info net = wifi::info();
    const auto config = std::make_unique<AppConfig>(control::config());
    const esp_app_desc_t* app = esp_app_get_description();
    char scaleTrace[220];
    scale::describe(scaleTrace, sizeof scaleTrace);
    JsonWriter w;
    w.beginObject()
        .string("version", app->version)
        .string("idf", app->idf_ver)
        .integer("uptimeS", esp_timer_get_time() / 1'000'000)
        .integer("heapFree", heap_caps_get_free_size(MALLOC_CAP_8BIT))
        .string("ip", net.ip)
        .string("ssid", net.ssid)
        .integer("rssi", net.rssi)
        .string("hostname", s_hostname)
        .string("reset", system::resetReason())
        .boolean("ap", net.accessPoint)
        .boolean("authEnabled", config->auth.enabled)
        .string("scale", scaleTrace)
        .beginArray("importNotes");
    for (const std::string& note : s_notes) w.string(nullptr, note);
    w.endArray().endObject();
    return sendJson(req, w.str());
}

esp_err_t getWifiScan(httpd_req_t* req) {
    std::vector<wifi::Network> networks;
    if (!wifi::scan(networks)) return sendError(req, kUnavailable, "Die Suche ist gerade nicht möglich, bitte gleich noch einmal versuchen");
    JsonWriter w;
    w.beginObject().beginArray("networks");
    for (const wifi::Network& n : networks) {
        w.beginObject().string("ssid", n.ssid).integer("rssi", n.rssi).boolean("secure", n.secure).endObject();
    }
    w.endArray().endObject();
    return sendJson(req, w.str());
}

esp_err_t postWifi(httpd_req_t* req) {
    std::string body;
    if (!readBody(req, body)) return ESP_FAIL;
    const JsonPtr root(parseJson(body.data(), body.size()));
    const char* ssid = textField(root.get(), "ssid");
    const char* password = textField(root.get(), "password");
    if (!ssid || !password) return sendError(req, kBadRequest, "Netzwerkname oder Passwort fehlt");
    const size_t length = std::strlen(password);
    if (*ssid == '\0' || std::strlen(ssid) > 32) return sendError(req, kBadRequest, "Der Netzwerkname muss 1 bis 32 Zeichen haben");
    if (length != 0 && (length < 8 || length > 64)) return sendError(req, kBadRequest, "Ein WLAN-Passwort hat 8 bis 64 Zeichen");

    const control::Result result = control::suspend(false);
    if (result != control::Result::Ok) return sendHoldRefused(req, result);
    if (!wifi::saveCredentials(ssid, password)) {
        control::resume();
        return sendError(req, kServerError, "Die Zugangsdaten konnten nicht gespeichert werden");
    }
    ota::confirm();
    sendOk(req);
    system::restartSoon();
    return ESP_OK;
}

esp_err_t postAuth(httpd_req_t* req) {
    std::string body;
    if (!readBody(req, body)) return ESP_FAIL;
    const JsonPtr root(parseJson(body.data(), body.size()));
    const cJSON* enabled = cJSON_GetObjectItemCaseSensitive(root.get(), "enabled");
    if (!cJSON_IsBool(enabled)) return sendError(req, kBadRequest, "„enabled“ muss true oder false sein");

    Auth next;
    if (cJSON_IsTrue(enabled)) {
        const char* username = textField(root.get(), "username");
        const char* password = textField(root.get(), "password");
        if (!username || *username == '\0' || std::strlen(username) >= sizeof next.username || std::strchr(username, ':')) {
            return sendError(req, kBadRequest, "Der Benutzername muss 1 bis 32 Zeichen haben und darf keinen Doppelpunkt enthalten");
        }
        const size_t length = password ? std::strlen(password) : 0;
        if (length < 8 || length > 64) return sendError(req, kBadRequest, "Das Passwort muss 8 bis 64 Zeichen haben");
        next.enabled = true;
        std::strncpy(next.username, username, sizeof next.username - 1);
        if (!auth::setPassword(next, password)) return sendError(req, kServerError, "Das Passwort konnte nicht gesetzt werden");
    }
    const auto config = std::make_unique<AppConfig>();
    for (int attempt = 0; attempt < 3; ++attempt) {
        uint32_t revision = 0;
        *config = control::config(&revision);
        config->auth = next;
        const control::Result result = control::applyConfig(*config, revision);
        if (result == control::Result::Ok) return sendOk(req);
        if (result != control::Result::Conflict) break;
    }
    return sendError(req, kUnavailable, "Die Steuerung antwortet nicht");
}

/// nullptr oder Fehlertext.
const char* receiveFirmware(httpd_req_t* req) {
    const std::unique_ptr<char[]> buffer(new (std::nothrow) char[kOtaChunk]);
    if (!buffer) return "Zu wenig Speicher";
    ota::Update update;
    if (const char* error = update.begin(req->content_len)) return error;
    const int64_t deadline = deadlineIn(kFirmwareSeconds);
    size_t left = req->content_len;
    size_t filled = 0;
    while (left > 0) {
        const int got = receive(req, buffer.get() + filled, std::min(left, kOtaChunk - filled), deadline);
        if (got <= 0) return "Die Übertragung wurde unterbrochen";
        filled += static_cast<size_t>(got);
        left -= static_cast<size_t>(got);
        if (filled == kOtaChunk || left == 0) {
            if (const char* error = update.write(reinterpret_cast<const uint8_t*>(buffer.get()), filled)) return error;
            filled = 0;
        }
    }
    return update.finish();
}

esp_err_t postOta(httpd_req_t* req) {
    const control::Result result = control::suspend(true);
    if (result != control::Result::Ok) return refuseBody(req, kConflict, "Ein Update geht nur bei ausgeschalteter Maschine", kMaxDrain, kFirmwareDrainSeconds);
    if (const char* error = receiveFirmware(req)) {
        ESP_LOGW(kTag, "Update abgelehnt: %s", error);
        control::resume();
        return refuseBody(req, kBadRequest, error, kMaxDrain, kFirmwareDrainSeconds);
    }
    sendOk(req);
    system::restartSoon();
    return ESP_OK;
}

esp_err_t notFound(httpd_req_t* req, httpd_err_code_t) {
    return refuseBody(req, "404 Not Found", "Diese Adresse gibt es nicht");
}

// --- WebSocket ---

esp_err_t webSocketHandshake(httpd_req_t* req) {
    return checkAccess(req, false) == Access::Granted ? ESP_OK : ESP_FAIL;
}

/// Clients senden nichts Nuetzliches; kurze Frames werden verworfen, lange beenden die Verbindung.
esp_err_t webSocket(httpd_req_t* req) {
    if (req->method == HTTP_GET) return ESP_OK;
    uint8_t scratch[128];
    httpd_ws_frame_t frame{};
    if (httpd_ws_recv_frame(req, &frame, 0) != ESP_OK || frame.len > sizeof scratch) return ESP_FAIL;
    frame.payload = scratch;
    return frame.len ? httpd_ws_recv_frame(req, &frame, sizeof scratch) : ESP_OK;
}

void pushToClients(void*) {
    s_pushQueued = false;
    int fds[CONFIG_LWIP_MAX_SOCKETS];
    size_t count = std::size(fds);
    if (httpd_get_client_list(s_server, &count, fds) != ESP_OK) return;
    std::string text;
    for (size_t i = 0; i < count; ++i) {
        if (httpd_ws_get_fd_info(s_server, fds[i]) != HTTPD_WS_CLIENT_WEBSOCKET) continue;
        if (text.empty()) text = liveJson();
        httpd_ws_frame_t frame{};
        frame.final = true;
        frame.type = HTTPD_WS_TYPE_TEXT;
        frame.payload = reinterpret_cast<uint8_t*>(text.data());
        frame.len = text.size();
        if (httpd_ws_send_frame_async(s_server, fds[i], &frame) != ESP_OK) httpd_sess_trigger_close(s_server, fds[i]);
    }
}

constexpr Route kRoutes[] = {
    {"/", HTTP_GET, getPage},
    {"/api/state", HTTP_GET, getState},
    {"/api/settings", HTTP_GET, getSettings},
    {"/api/settings", HTTP_POST, postSettings},
    {"/api/cmd", HTTP_POST, postCommand},
    {"/api/history", HTTP_GET, getHistory},
    {"/api/shots", HTTP_GET, getShots},
    {"/api/shots", HTTP_POST, postShots},
    {"/api/info", HTTP_GET, getInfo},
    {"/api/wifi/scan", HTTP_GET, getWifiScan},
    {"/api/wifi", HTTP_POST, postWifi},
    {"/api/auth", HTTP_POST, postAuth},
    {"/api/ota", HTTP_POST, postOta},
};

} // namespace

bool begin(std::string hostname, std::vector<std::string> importNotes) {
    s_hostname = std::move(hostname);
    s_notes = std::move(importNotes);
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.task_priority = board::kPrioHttpd;
    config.core_id = board::kNetCore;
    config.stack_size = 10240;
    config.max_uri_handlers = std::size(kRoutes) + 1;
    config.max_resp_headers = 8;
    config.max_open_sockets = 7;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 5;
    config.send_wait_timeout = 3;
    if (httpd_start(&s_server, &config) != ESP_OK) {
        s_server = nullptr;
        return false;
    }
    for (const Route& route : kRoutes) {
        httpd_uri_t uri{};
        uri.uri = route.path;
        uri.method = route.method;
        uri.handler = dispatch;
        uri.user_ctx = const_cast<Route*>(&route);
        ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &uri));
    }
    httpd_uri_t socket{};
    socket.uri = "/ws";
    socket.method = HTTP_GET;
    socket.handler = webSocket;
    socket.is_websocket = true;
    socket.ws_pre_handshake_cb = webSocketHandshake;
    ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &socket));
    httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND, notFound);
    return true;
}

void push() {
    if (!s_server || s_pushQueued.exchange(true)) return;
    if (httpd_queue_work(s_server, pushToClients, nullptr) != ESP_OK) s_pushQueued = false;
}

} // namespace silvia::web_server
