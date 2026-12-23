#include "own_host.h"

#include <strings.h>

namespace silvia {

namespace {

constexpr std::string_view kLocalSuffixes[] = {"", ".local", ".fritz.box", ".lan", ".home", ".home.arpa", ".internal", ".localdomain"};

bool sameText(std::string_view a, std::string_view b) {
    return a.size() == b.size() && strncasecmp(a.data(), b.data(), a.size()) == 0;
}

} // namespace

bool ownHost(std::string_view host, std::string_view hostname) {
    std::string_view name = host.substr(0, host.find(':'));
    if (name.ends_with('.')) name.remove_suffix(1);
    if (name.empty()) return false;
    if (name.find_first_not_of("0123456789.") == std::string_view::npos) return true;
    if (!sameText(name.substr(0, hostname.size()), hostname)) return false;
    for (const std::string_view suffix : kLocalSuffixes) {
        if (sameText(name.substr(hostname.size()), suffix)) return true;
    }
    return false;
}

} // namespace silvia
