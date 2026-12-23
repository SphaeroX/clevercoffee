#pragma once

#include <string>

namespace silvia::legacy_file {

/// Liest /config.json aus dem LittleFS der alten Firmware. Formatiert und schreibt nie. Leer, wenn nicht lesbar.
std::string read();

} // namespace silvia::legacy_file
