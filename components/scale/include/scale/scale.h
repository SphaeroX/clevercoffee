// Bluetooth-Waage. Alle Aufrufe sind nicht blockierend und aus jeder Task erlaubt.
#pragma once

#include <cstddef>
#include <cstdint>

namespace silvia::scale {

enum class Link : uint8_t { Off, Searching, Connecting, Connected };

struct Reading {
    Link link = Link::Off;
    bool valid = false;       // Messwert juenger als 1 s
    float grams = 0;
    char name[24] = "";
    char address[18] = "";    // "aa:bb:cc:dd:ee:ff"
};

/// Startet NimBLE und die eigene Task auf Core 0. false = Bluetooth nicht verfuegbar.
bool begin();
/// Suche und Verbindung erlauben oder beenden.
void setActive(bool active);
/// Nur mit dieser Adresse verbinden; leer = erste passende Waage.
void setPreferred(const char* address);
Reading read();

/// Kurzer Text zur Fehlersuche: Signal, Pakete, letzter Trenngrund.
void describe(char* out, size_t size);

void tare();
void startTimer();            // setzt vorher auf 0
void stopTimer();

} // namespace silvia::scale
