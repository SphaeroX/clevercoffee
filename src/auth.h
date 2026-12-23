// HTTP Basic Auth mit gesalzenem SHA-256 und Vergleich in konstanter Zeit.
#pragma once

#include "logic/app_config.h"

#include <string>
#include <string_view>

namespace silvia::auth {

/// Neues Salz, neuer Hash. false = Kryptofunktion nicht verfuegbar.
bool setPassword(Auth& auth, std::string_view password);
/// Prueft den Inhalt des Authorization-Headers.
bool check(const Auth& auth, std::string_view header);

} // namespace silvia::auth
