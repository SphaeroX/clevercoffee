#include "control.h"

#include "board.h"
#include "core/grind.h"
#include "history.h"
#include "outputs.h"
#include "scale/scale.h"
#include "sensor.h"
#include "shot_log.h"
#include "store.h"
#include "switches.h"

#include "esp_random.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <optional>

namespace silvia::control {

namespace {

constexpr TickType_t kReplyTimeout = pdMS_TO_TICKS(1500);

enum class Kind : uint8_t { Command, Config, ConfigAndHold, ForgetScale, CorrectGrind, DeleteShot, SuspendStandby, SuspendIdle, Resume };

struct Request {
    Kind kind;
    Command command;
    uint32_t revision;
    uint32_t id = 0;
    uint32_t shotSeq = 0;
    float grind = 0;
};
struct Reply {
    uint32_t id;
    Result result;
};

QueueHandle_t s_requests = nullptr;
QueueHandle_t s_replies = nullptr;
SemaphoreHandle_t s_caller = nullptr;   // immer nur ein Auftrag gleichzeitig

portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
Status s_status;
AppConfig s_config;
AppConfig s_proposed;                   // Nutzlast von Kind::Config und ConfigAndHold
uint32_t s_revision = 1;
Health s_health;

uint32_t nowMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

bool busyState(State state) {
    return state == State::Brewing || state == State::Flushing || state == State::Backflush || state == State::Autotune;
}

/// Lebt nur in der Regeltask.
class Controller {
  public:
    Controller(const AppConfig& config, bool allowAutoStart, const Warmth& last) : config_(config), machine_(config.machine) {
        machine_.recall(last);
        machine_.begin(nowMs(), allowAutoStart);
        scale::setPreferred(config.machine.scale.address);
    }

    void cycle() {
        const uint32_t now = nowMs();
        Request request;
        while (xQueueReceive(s_requests, &request, 0) == pdTRUE) {
            const Reply reply{request.id, handle(request, now)};
            xQueueOverwrite(s_replies, &reply);
        }

        const sensor::Sample temp = sensor::read();
        const switches::State sw = switches::take();
        const scale::Reading weight = scale::read();
        if (suspended_) {
            outputs::set({}, LampMode::Off);
        } else {
            const Inputs in{
                .tempValid = temp.valid,
                .tempC = temp.celsius,
                .brewSwitch = sw.brew,
                .steamSwitch = sw.steam,
                .powerSwitch = sw.power,
                .scaleConnected = weight.link == scale::Link::Connected,
                .weightValid = weight.valid,
                .weightG = weight.grams,
            };
            const Outputs out = machine_.step(in, now);
            outputs::set(out, machine_.settings().lamp);
            driveScale(out.scale);
        }
        const Status& status = machine_.status();
        followScale(weight, status.on);

        Shot shot;
        if (machine_.takeShot(shot)) {
            shot_log::add(shot);
            const auto log = shots();
            learnFrom(*log);
        }
        if (machine_.takeSettingsChanged()) publishConfig();

        history::add(temp.valid ? std::optional(status.tempC) : std::nullopt, status.setC, suspended_ ? 0 : status.heaterPct);
        taskENTER_CRITICAL(&s_lock);
        s_status = status;
        taskEXIT_CRITICAL(&s_lock);
    }

  private:
    Result handle(const Request& request, uint32_t now) {
        switch (request.kind) {
        case Kind::Command:
            return !suspended_ && machine_.command(request.command, now) ? Result::Ok : Result::Rejected;
        case Kind::Config: return adoptProposal(request.revision);
        case Kind::ConfigAndHold: {
            if (suspended_ || busyState(machine_.status().state)) return Result::Rejected;
            before_ = config_;
            const Result result = adoptProposal(request.revision);
            if (result != Result::Ok) return result;
            restoreOnResume_ = true;
            return suspend(true);
        }
        case Kind::ForgetScale: forgetScale(); return Result::Ok;
        case Kind::CorrectGrind: return correctGrind(request.shotSeq, request.grind) ? Result::Ok : Result::Rejected;
        case Kind::DeleteShot: return deleteShot(request.shotSeq) ? Result::Ok : Result::Rejected;
        case Kind::SuspendStandby: {
            const State state = machine_.status().state;
            return suspend(state == State::Standby || state == State::Unconfigured);
        }
        case Kind::SuspendIdle: return suspend(!busyState(machine_.status().state));
        case Kind::Resume:
            if (suspended_) {
                if (restoreOnResume_) adopt(before_);
                restoreOnResume_ = false;
                machine_.command(Command::PowerOff, now);
                outputs::unlock();
                suspended_ = false;
            }
            return Result::Ok;
        }
        return Result::Rejected;
    }

    Result suspend(bool allowed) {
        if (!allowed || suspended_) return Result::Rejected;
        suspended_ = true;
        outputs::lockOff();
        return Result::Ok;
    }

    Result adoptProposal(uint32_t revision) {
        AppConfig next;
        taskENTER_CRITICAL(&s_lock);
        const bool current = revision == s_revision;
        if (current) next = s_proposed;
        taskEXIT_CRITICAL(&s_lock);
        if (!current) return Result::Conflict;
        adopt(next);
        return Result::Ok;
    }

    void adopt(const AppConfig& next) {
        config_ = next;
        machine_.updateSettings(next.machine);
        publishConfig();
    }

    void publishConfig() {
        config_.machine = machine_.settings();
        taskENTER_CRITICAL(&s_lock);
        s_config = config_;
        ++s_revision;
        taskEXIT_CRITICAL(&s_lock);
        store::configChanged();
    }

    static std::unique_ptr<shot_log::Log> shots() {
        auto log = std::make_unique<shot_log::Log>();
        shot_log::copy(*log);
        return log;
    }

    /// Der neueste Bezug wird ausgewertet; der Stand davor bleibt fuer eine Berichtigung stehen.
    void learnFrom(const shot_log::Log& log) {
        Settings s = machine_.settings();
        beforeLearning_ = s.grinder;
        const bool restarted = log.count > 0 && log.shots[0].seq < s.grinder.since;
        if (restarted) s.grinder.since = 0;   // Die Nummerierung hat neu begonnen, die Grenze gilt nicht mehr.
        const bool learned = learnGrinder(s.grinder, log.shots.data(), log.count);
        if (learned || restarted) {
            machine_.updateSettings(s);
            publishConfig();
        }
        afterLearning_ = machine_.settings().grinder;
        canRelearn_ = true;
    }

    bool correctGrind(uint32_t seq, float grind) {
        const auto log = shots();
        uint32_t at = 0;
        while (at < log->count && log->shots[at].seq != seq) ++at;
        if (at == log->count || !shot_log::setGrind(seq, grind)) return false;
        Shot& shot = log->shots[at];
        const float old = shot.grind;
        shot.grind = grind;

        Settings s = machine_.settings();
        // War es der letzte Bezug der Bohne und steht sie noch auf dem falschen Wert, gilt die Berichtigung auch fuer sie.
        bool newest = true;
        for (uint32_t i = 0; i < at; ++i) newest &= std::strcmp(log->shots[i].bean, shot.bean) != 0;
        for (int i = 0; newest && grind > 0 && i < s.beanCount; ++i) {
            Bean& bean = s.beans[i];
            if (std::strcmp(bean.name, shot.bean) == 0 && std::fabs(bean.grind - old) < 0.005f) bean.grind = grind;
        }
        // Neu lernen, ohne den Bezug doppelt zu zaehlen: entweder vom Stand davor aus, oder er zaehlte bisher gar nicht.
        const bool redo = canRelearn_ && sameGrinder(s.grinder, afterLearning_);
        if (redo) s.grinder = beforeLearning_;
        machine_.updateSettings(s);
        if (redo || (at == 0 && old <= 0)) learnFrom(*log);
        publishConfig();
        return true;
    }

    bool deleteShot(uint32_t seq) {
        const auto before = shots();
        if (!shot_log::remove(seq)) return false;
        if (before->shots[0].seq != seq) return true;

        // Es war der neueste: Gelerntes zuruecknehmen. Der naechstaeltere ist schon ausgewertet.
        Settings s = machine_.settings();
        const Grinder old = s.grinder;
        if (canRelearn_ && sameGrinder(old, afterLearning_)) s.grinder = beforeLearning_;
        canRelearn_ = false;
        // Die Grenze der alten Muehle darf nicht ueber dem neuesten Bezug liegen, sonst saehe es nach neuer Nummerierung aus.
        if (before->count > 1) s.grinder.since = std::min(s.grinder.since, before->shots[1].seq);
        if (!sameGrinder(s.grinder, old)) {
            machine_.updateSettings(s);
            publishConfig();
        }
        return true;
    }

    static bool sameGrinder(const Grinder& a, const Grinder& b) {
        return a.step == b.step && a.finerIsLower == b.finerIsLower && a.slope == b.slope && a.trust == b.trust && a.since == b.since;
    }

    void setRememberedScale(const char* name, const char* address) {
        Settings s = machine_.settings();
        std::memset(s.scale.name, 0, sizeof s.scale.name);
        std::memset(s.scale.address, 0, sizeof s.scale.address);
        std::strncpy(s.scale.name, name, sizeof s.scale.name - 1);
        std::strncpy(s.scale.address, address, sizeof s.scale.address - 1);
        machine_.updateSettings(s);
        scale::setPreferred(s.scale.address);
        publishConfig();
    }

    void forgetScale() {
        setRememberedScale("", "");
        forgetting_ = true;
    }

    void driveScale(ScaleAction action) {
        const ScaleConfig& s = machine_.settings().scale;
        switch (action) {
        case ScaleAction::None: break;
        case ScaleAction::BrewStart:
            if (s.autoTare) scale::tare();
            if (s.timer) scale::startTimer();
            break;
        case ScaleAction::BrewStop:
            if (s.timer) scale::stopTimer();
            break;
        case ScaleAction::Tare: scale::tare(); break;
        }
    }

    void followScale(const scale::Reading& reading, bool machineOn) {
        const bool connected = reading.link == scale::Link::Connected;
        // Nach "vergessen" steht die alte Verbindung noch kurz; sie darf nicht wieder gemerkt werden.
        if (!connected) forgetting_ = false;
        const ScaleConfig& s = machine_.settings().scale;
        scale::setActive(machineOn && s.enabled && !suspended_);
        if (connected && !forgetting_ && s.address[0] == '\0' && reading.address[0] != '\0') {
            setRememberedScale(reading.name, reading.address);
        }
    }

    AppConfig config_;
    Machine machine_;
    AppConfig before_;   // Stand vor ConfigAndHold
    bool restoreOnResume_ = false;
    bool suspended_ = false;
    bool forgetting_ = false;
    Grinder beforeLearning_, afterLearning_;   // rund um den neuesten Bezug seit dem Einschalten
    bool canRelearn_ = false;
};

struct StartArgs {
    bool allowAutoStart;
    Warmth last;
} s_start;

void controlTask(void*) {
    ESP_ERROR_CHECK(esp_task_wdt_add(nullptr));
    static Controller controller(s_config, s_start.allowAutoStart, s_start.last);
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        const int64_t begin = esp_timer_get_time();
        controller.cycle();
        const auto took = static_cast<uint32_t>(esp_timer_get_time() - begin);
        esp_task_wdt_reset();

        const bool onTime = xTaskDelayUntil(&wake, pdMS_TO_TICKS(kStepMs)) == pdTRUE;
        if (!onTime) wake = xTaskGetTickCount();   // versaeumte Schritte nicht im Schwall nachholen
        taskENTER_CRITICAL(&s_lock);
        ++s_health.steps;
        if (!onTime) ++s_health.missedDeadlines;
        if (took > s_health.maxStepUs) s_health.maxStepUs = took;
        taskEXIT_CRITICAL(&s_lock);
    }
}

Result ask(Request request, const AppConfig* proposal = nullptr) {
    static uint32_t lastId = 0;
    xSemaphoreTake(s_caller, portMAX_DELAY);
    if (proposal) {
        taskENTER_CRITICAL(&s_lock);
        s_proposed = *proposal;
        taskEXIT_CRITICAL(&s_lock);
    }
    request.id = ++lastId;
    xQueueSend(s_requests, &request, 0);
    Reply reply{};
    // Eine verspaetete Antwort auf einen frueheren Auftrag wird uebersprungen.
    while (reply.id != request.id && xQueueReceive(s_replies, &reply, kReplyTimeout) == pdTRUE) {
    }
    const Result result = reply.id == request.id ? reply.result : Result::Busy;
    if (result == Result::Busy) xQueueReset(s_requests);
    xSemaphoreGive(s_caller);
    return result;
}

/// Ohne rechtzeitige Antwort ist offen, ob die Maschine angehalten wurde; dann wird sie sicher wieder freigegeben.
Result askToHold(Request request, const AppConfig* proposal = nullptr) {
    const Result result = ask(request, proposal);
    if (result == Result::Busy) resume();
    return result;
}

} // namespace

void begin(const AppConfig& config, bool allowAutoStart, const Warmth& last) {
    s_config = config;
    s_revision = esp_random();   // eine offene Seite erkennt so auch einen schnellen Neustart
    s_start = {allowAutoStart, last};
    s_requests = xQueueCreate(4, sizeof(Request));
    s_replies = xQueueCreate(1, sizeof(Reply));
    s_caller = xSemaphoreCreateMutex();
    const BaseType_t ok =
        s_requests && s_replies && s_caller
            ? xTaskCreatePinnedToCore(controlTask, "control", 7168, nullptr, board::kPrioControl, nullptr, board::kControlCore)
            : pdFAIL;
    ESP_ERROR_CHECK(ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}

Status status() {
    taskENTER_CRITICAL(&s_lock);
    const Status copy = s_status;
    taskEXIT_CRITICAL(&s_lock);
    return copy;
}

AppConfig config(uint32_t* revision) {
    taskENTER_CRITICAL(&s_lock);
    const AppConfig copy = s_config;
    if (revision) *revision = s_revision;
    taskEXIT_CRITICAL(&s_lock);
    return copy;
}

Result applyConfig(const AppConfig& config, uint32_t revision) {
    return ask({.kind = Kind::Config, .command = {}, .revision = revision}, &config);
}

Result applyAndHold(const AppConfig& config, uint32_t revision) {
    return askToHold({.kind = Kind::ConfigAndHold, .command = {}, .revision = revision}, &config);
}

Result command(Command cmd) {
    return ask({.kind = Kind::Command, .command = cmd, .revision = 0});
}

Result forgetScale() {
    return ask({.kind = Kind::ForgetScale, .command = {}, .revision = 0});
}

Result correctGrind(uint32_t seq, float grind) {
    return ask({.kind = Kind::CorrectGrind, .command = {}, .revision = 0, .shotSeq = seq, .grind = grind});
}

Result deleteShot(uint32_t seq) {
    return ask({.kind = Kind::DeleteShot, .command = {}, .revision = 0, .shotSeq = seq});
}

Result suspend(bool standbyOnly) {
    return askToHold({.kind = standbyOnly ? Kind::SuspendStandby : Kind::SuspendIdle, .command = {}, .revision = 0});
}

void resume() {
    // Endet immer: Haengt die Regeltask wirklich, startet der Watchdog die Maschine nach 5 s neu.
    while (ask({.kind = Kind::Resume, .command = {}, .revision = 0}) == Result::Busy) {
    }
}

Health health() {
    taskENTER_CRITICAL(&s_lock);
    const Health copy = s_health;
    taskEXIT_CRITICAL(&s_lock);
    return copy;
}

} // namespace silvia::control
