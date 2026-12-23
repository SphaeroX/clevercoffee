// Prueft den Host-Header gegen DNS-Rebinding.
#pragma once

#include <string_view>

namespace silvia {

/// true fuer IP-Adressen, den eigenen Namen und den eigenen Namen mit einer Endung, die nur im Heimnetz gilt.
/// Fremde Domains wie "silvia.example.com" koennten per DNS auf die Maschine zeigen und werden abgelehnt.
bool ownHost(std::string_view host, std::string_view hostname);

} // namespace silvia
