#include "auth.h"

#include "esp_random.h"
#include "mbedtls/base64.h"
#include "psa/crypto.h"

#include <cstring>

namespace silvia::auth {

namespace {

bool digest(const uint8_t (&salt)[16], std::string_view password, uint8_t (&out)[32]) {
    std::string input(reinterpret_cast<const char*>(salt), sizeof salt);
    input += password;
    size_t length = 0;
    return psa_crypto_init() == PSA_SUCCESS &&
           psa_hash_compute(PSA_ALG_SHA_256, reinterpret_cast<const uint8_t*>(input.data()), input.size(), out, sizeof out, &length) ==
               PSA_SUCCESS &&
           length == sizeof out;
}

/// Laufzeit haengt nicht vom Inhalt ab.
template <size_t N>
bool equal(const uint8_t (&a)[N], const uint8_t (&b)[N]) {
    volatile uint8_t diff = 0;
    for (size_t i = 0; i < N; ++i) diff = diff | (a[i] ^ b[i]);
    return diff == 0;
}

} // namespace

bool setPassword(Auth& auth, std::string_view password) {
    esp_fill_random(auth.salt, sizeof auth.salt);
    return digest(auth.salt, password, auth.hash);
}

bool check(const Auth& auth, std::string_view header) {
    constexpr std::string_view scheme = "Basic ";
    if (header.substr(0, scheme.size()) != scheme) return false;
    header.remove_prefix(scheme.size());
    uint8_t plain[160];
    size_t length = 0;
    if (mbedtls_base64_decode(plain, sizeof plain, &length, reinterpret_cast<const uint8_t*>(header.data()), header.size()) != 0) return false;
    const std::string_view credentials(reinterpret_cast<const char*>(plain), length);
    const size_t colon = credentials.find(':');
    if (colon == std::string_view::npos) return false;

    char username[sizeof auth.username] = "";
    const bool fits = colon < sizeof username;
    std::memcpy(username, credentials.data(), fits ? colon : 0);
    uint8_t hash[32];
    const bool hashed = digest(auth.salt, credentials.substr(colon + 1), hash);
    const bool userOk = equal(reinterpret_cast<const uint8_t(&)[33]>(username), reinterpret_cast<const uint8_t(&)[33]>(auth.username));
    const bool passwordOk = equal(hash, auth.hash);
    return fits && hashed && userOk && passwordOk;
}

} // namespace silvia::auth
