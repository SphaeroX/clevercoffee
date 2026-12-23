// WLAN: verbindet sich endlos neu, oeffnet bei Bedarf das Setup-Netz.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace silvia::wifi {

void begin(const char* hostname);
/// Etwa zweimal pro Sekunde aus der Netzwerktask.
void poll();

struct Info {
    std::string ip;
    std::string ssid;
    int rssi = 0;
    bool accessPoint = false;
};
Info info();

struct Network {
    std::string ssid;
    int rssi;
    bool secure;
};
/// Dauert einige Sekunden. false, wenn gerade ein Verbindungsversuch laeuft.
bool scan(std::vector<Network>& out);
/// Speichert die Zugangsdaten dauerhaft; wirksam nach dem Neustart.
bool saveCredentials(const std::string& ssid, const std::string& password);

} // namespace silvia::wifi
