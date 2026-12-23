// Weboberflaeche und HTTP-API.
#pragma once

#include <string>
#include <vector>

namespace silvia::web_server {

/// Startet den Server unter dem beim Start gueltigen Netzwerknamen; importNotes erscheinen in /api/info.
bool begin(std::string hostname, std::vector<std::string> importNotes);
/// Schickt den Live-Zustand an alle WebSocket-Clients. Nicht blockierend.
void push();

} // namespace silvia::web_server
