// Offline interoperability checks only. No socket, listener or desktop access.
// Constants are PUBLIC synthetic known-answer fixtures, never run-time credentials.
#include "security/jwe.h"
#include "../../server/wire.h"
#include <array>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <set>
#include <string_view>

namespace {
using namespace sher::security;
constexpr std::string_view synthetic_key = "AQIDBAUGBwgJCgsMDQ4PEA";
constexpr std::string_view message = "v=0\r\ns=synthetic-check\r\n";

// Independently produced with System.Security.Cryptography.AesGcm (tag 16,
// key octets 01..10 hex, IV octets 10..1b or 1c..27 hex). The AAD is the
// ASCII base64url-encoded protected header. JWE uses direct key management;
// the empty second segment is required. The outer encoding is base64url too.
constexpr std::string_view known_offer =
    "sher1:ZXlKaGJHY2lPaUprYVhJaUxDSmxibU1pT2lKQk1USTRSME5OSWl3aWRIbHdJam9pYzJobGNpMXZabVps"
    "Y2lKOS4uRUJFU0V4UVZGaGNZR1JvYi5HS2x4cWJUNWFoZHNQaG8zWHVaNTVxMXM1SGRSS0NwNi5BR3RBZV9X"
    "S0hvV1FEbWxYN0p6aFNR";
constexpr std::string_view known_answer =
    "sher1:ZXlKaGJHY2lPaUprYVhJaUxDSmxibU1pT2lKQk1USTRSME5OSWl3aWRIbHdJam9pYzJobGNpMWhibk4z"
    "WlhJaWZRLi5IQjBlSHlBaElpTWtKU1luLnhuY3RUM2szVWpKSnZFNzZCeDI1SXRXVXNjbWNfQ0lzLk9kXzU5V"
    "zd4RGl3ZU01MnNDaXpNVWc";

unsigned checks{};
void check(bool ok, const char* expr, int line) {
    ++checks;
    if (!ok) {
        std::cerr << "conformance failure at line " << line << ": " << expr << '\n';
        std::exit(1);
    }
}
#define CHECK(expr) check(!!(expr),#expr,__LINE__)

bool refuses_to_seal(const Secret& key, std::string_view data) {
    try { return seal(key, true, data).empty(); }
    catch (const std::exception&) { return true; }
}
void known_answers() {
    Secret key;
    CHECK(key.from_code(synthetic_key));
    CHECK(key.export_code() == synthetic_key);
    CHECK(sher::wire::inspect(known_offer) == sher::wire::Envelope::offer);
    CHECK(sher::wire::inspect(known_answer) == sher::wire::Envelope::answer);
    CHECK(!sher::wire::payload(message));
    CHECK(!sher::wire::payload("sher1:"));
    CHECK(!sher::wire::payload(std::string(known_offer) + "="));
    std::string output;
    CHECK(unseal(key, true, known_offer, output) && output == message);
    CHECK(unseal(key, false, known_answer, output) && output == message);
    CHECK(!unseal(key, false, known_offer, output) && output.empty());
    output = "stale";
    CHECK(!unseal(key, true, known_answer, output) && output.empty());
    for (const auto invalid : {std::string_view{}, message, known_offer.substr(1), known_answer.substr(0,6),
            known_offer.substr(0,known_offer.size()-1)}) {
        output = "stale";
        CHECK(!unseal(key, true, invalid, output) && output.empty());
    }
    CHECK(!unseal(key, true, std::string(65537, 'a'), output));
    CHECK(!unseal(key, true, std::string(known_offer) + "=", output));
    CHECK(refuses_to_seal(key, {}));
    CHECK(refuses_to_seal(key, std::string(35001, 's')));
    const auto maximum = std::string(35000,'s');
    const auto blob = seal(key, true, maximum);
    CHECK(blob.size() <= 65536 && unseal(key, true, blob, output) && output == maximum);
    CHECK(sher::wire::inspect(blob) == sher::wire::Envelope::offer);
}

void generated() {
    Secret key;
    key.generate();
    const auto code = key.export_code();
    CHECK(code.size() == 22);
    CHECK(code.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
          std::string::npos);
    Secret peer;
    CHECK(peer.from_code(code));
    std::set<std::string> nonces;
    for (int i = 0; i < 32; ++i) {
        const bool offer = (i%2)==0;
        const auto envelope = seal(key, offer, message);
        CHECK(envelope.starts_with("sher1:"));
        CHECK(sher::wire::inspect(envelope) ==
              (offer ? sher::wire::Envelope::offer : sher::wire::Envelope::answer));
        std::string compact;
        CHECK(unbase64url(std::string_view(envelope).substr(6), compact));
        const auto sep = compact.find("..");
        CHECK(sep != std::string::npos);
        const auto next = compact.find('.', sep+2);
        CHECK(next != std::string::npos && next-(sep+2) == 16);
        std::string nonce;
        CHECK(unbase64url(std::string_view(compact).substr(sep+2, 16), nonce) && nonce.size() == 12);
        CHECK(nonces.insert(nonce).second); // regression smoke check, not an entropy test
        const auto tag_separator = compact.find('.', next + 1);
        CHECK(tag_separator != std::string::npos);
        std::string tag;
        CHECK(unbase64url(std::string_view(compact).substr(tag_separator+1), tag) && tag.size() == 16);
        std::string text;
        CHECK(unseal(peer, offer, envelope, text) && text == message);
    }
}
void errors() {
    Secret key;
    CHECK(!key.from_code(""));
    CHECK(!key.from_code("ABC"));
    CHECK(!key.from_code("AQIDBAUGBwgJCgsMDQ4PEB")); // invalid non-zero padding bits
    CHECK(!key.from_code("AQIDBAUGBwgJCgsMDQ4PE+"));
    CHECK(!key.from_code("AQIDBAUGBwgJCgsMDQ4PEA=="));
    CHECK(key.from_code(synthetic_key));
    CHECK(!key.from_code(std::string(22,' ')));
    std::string text = "old contents";
    CHECK(!unseal(key, true, known_offer, text) && text.empty());
    CHECK(refuses_to_seal(key, message)); // failed parsing invalidates an earlier key
    Secret empty;
    CHECK(refuses_to_seal(empty, message));
}
} // namespace
int main() {
    known_answers();
    generated();
    errors();
    std::cout << "JWE interop: " << checks << " checks passed (offline synthetic fixtures)\n";
    return 0;
}
