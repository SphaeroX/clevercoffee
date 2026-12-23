// Kleiner JSON-Schreiber fuer Ausgaben mit fester Struktur.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace silvia {

class JsonWriter {
  public:
    JsonWriter& beginObject(const char* key = nullptr) { return open(key, '{'); }
    JsonWriter& endObject() { return close('}'); }
    JsonWriter& beginArray(const char* key = nullptr) { return open(key, '['); }
    JsonWriter& endArray() { return close(']'); }

    JsonWriter& boolean(const char* key, bool value) { return raw(key, value ? "true" : "false"); }
    JsonWriter& integer(const char* key, int64_t value) {
        char text[24];
        std::snprintf(text, sizeof text, "%lld", static_cast<long long>(value));
        return raw(key, text);
    }
    /// Feste Nachkommastellen fuer Messwerte; NaN/Inf wird null.
    JsonWriter& fixed(const char* key, float value, int decimals) {
        if (!std::isfinite(value)) return raw(key, "null");
        char text[56];
        std::snprintf(text, sizeof text, "%.*f", decimals, static_cast<double>(value));
        return raw(key, text);
    }
    /// Sechs signifikante Stellen fuer Einstellungen.
    JsonWriter& number(const char* key, float value) {
        if (!std::isfinite(value)) return raw(key, "null");
        char text[24];
        std::snprintf(text, sizeof text, "%.6g", static_cast<double>(value));
        return raw(key, text);
    }
    JsonWriter& string(const char* key, std::string_view value) {
        prefix(key);
        quote(value);
        return *this;
    }

    const std::string& str() const { return out_; }
    std::string take() { return std::move(out_); }

  private:
    JsonWriter& open(const char* key, char bracket) {
        prefix(key);
        out_ += bracket;
        first_ = true;
        return *this;
    }
    JsonWriter& close(char bracket) {
        out_ += bracket;
        first_ = false;
        return *this;
    }
    JsonWriter& raw(const char* key, const char* text) {
        prefix(key);
        out_ += text;
        return *this;
    }
    void prefix(const char* key) {
        if (!first_) out_ += ',';
        first_ = false;
        if (key) {
            quote(key);
            out_ += ':';
        }
    }
    void quote(std::string_view text) {
        out_ += '"';
        for (const char c : text) {
            if (c == '"' || c == '\\') {
                out_ += '\\';
                out_ += c;
            } else if (static_cast<unsigned char>(c) < 0x20) {
                char esc[8];
                std::snprintf(esc, sizeof esc, "\\u%04x", static_cast<unsigned>(c));
                out_ += esc;
            } else {
                out_ += c;
            }
        }
        out_ += '"';
    }

    std::string out_;
    bool first_ = true;
};

} // namespace silvia
