#include "signaling/wan_code.h"
#include "signaling/poll_http.h"
#include <windows.h>
#include <winhttp.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <memory>
#include <thread>
#include <utility>
#include <vector>
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "advapi32.lib")

#ifndef SHER_DEFAULT_RENDEZVOUS_URL
#define SHER_DEFAULT_RENDEZVOUS_URL ""
#endif

namespace sher::wan_code {
namespace {
using namespace std::chrono_literals;
using Tick = ULONGLONG;

constexpr wchar_t config_key[] = L"Software\\SherScreenPro\\UI";
constexpr wchar_t config_value[] = L"RendezvousUrl";
constexpr wchar_t turn_value[] = L"TurnUrl";
constexpr std::size_t max_response = 40960;

void erase(std::string& s) noexcept {
    if (!s.empty()) SecureZeroMemory(s.data(), s.size());
    s.clear();
}

std::wstring wide(std::string_view s) { return {s.begin(), s.end()}; }

bool narrow_ascii(std::wstring_view s, std::string& out) {
    out.clear();
    out.reserve(s.size());
    for (wchar_t c : s) {
        if (c < 32 || c > 126) return false;
        out.push_back(static_cast<char>(c));
    }
    return true;
}

std::string_view trim_ascii(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.remove_suffix(1);
    return s;
}

bool valid_token(std::string_view s) noexcept {
    return s.size() == 43 && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

bool valid_digits(std::string_view s) noexcept {
    return s.size() == 4 && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool valid_digits_w(std::wstring_view s) noexcept {
    return s.size() == 4 && std::all_of(s.begin(), s.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
}

bool valid_sdp_shape(std::string_view s) noexcept {
    if (s.size() < 32 || s.size() > max_sdp) return false;
    if (!s.starts_with("v=0\r\n") || !s.ends_with("a=end-of-candidates\r\n")) return false;
    for (unsigned char c : s) {
        if (c != '\r' && c != '\n' && (c < 32 || c > 126)) return false;
    }
    return true;
}

bool valid_dns_host(std::string_view raw, std::string& normalized) noexcept {
    if (raw.empty() || raw.size() > 253) return false;
    normalized.clear();
    normalized.reserve(raw.size());
    std::size_t labels = 0;
    std::string_view last_label;
    std::string_view rest = raw;
    for (;;) {
        const auto dot = rest.find('.');
        const auto label = rest.substr(0, dot);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-') return false;
        for (char c : label) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
            normalized.push_back(c);
        }
        ++labels;
        last_label = label;
        if (dot == rest.npos) break;
        normalized.push_back('.');
        rest.remove_prefix(dot + 1);
    }
    if (labels < 2) return false;
    // Reject dotted IPv4 literals (TLD must contain at least one ASCII letter).
    const bool tld_has_alpha = std::any_of(last_label.begin(), last_label.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    });
    return tld_has_alpha;
}

struct Handle {
    HANDLE h{};
    Handle() = default;
    explicit Handle(HANDLE v) noexcept : h(v) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    explicit operator bool() const noexcept { return h && h != INVALID_HANDLE_VALUE; }
};

struct Internet {
    HINTERNET h{};
    explicit Internet(HINTERNET v) noexcept : h(v) {}
    ~Internet() { if (h) WinHttpCloseHandle(h); }
    Internet(const Internet&) = delete;
    Internet& operator=(const Internet&) = delete;
};

bool option(HINTERNET h, DWORD name, DWORD value) noexcept {
    return WinHttpSetOption(h, name, &value, sizeof(value)) != FALSE;
}

struct Lifetime {
    std::stop_token stop;
    Tick end{};
    bool stopped() const noexcept { return stop.stop_requested(); }
    bool alive() const noexcept { return !stopped() && GetTickCount64() < end; }
};

struct Transfer {
    Handle event{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::atomic<DWORD> status{}, received{};
    std::array<char, 8192> buffer{};
    std::wstring headers;
    std::string body;
    ~Transfer() {
        if (!headers.empty()) SecureZeroMemory(headers.data(), headers.size() * sizeof(wchar_t));
        erase(body);
        SecureZeroMemory(buffer.data(), buffer.size());
    }
    bool completed(DWORD expected, const Lifetime& life) const {
        while (life.alive()) {
            const DWORD wait = WaitForSingleObject(event.h, 35);
            if (wait == WAIT_OBJECT_0) return status.load() == expected;
            if (wait != WAIT_TIMEOUT) return false;
        }
        return false;
    }
};

using Context = std::shared_ptr<Transfer>;

void CALLBACK notify(HINTERNET, DWORD_PTR raw, DWORD status, void*, DWORD length) noexcept {
    auto* owner = reinterpret_cast<Context*>(raw);
    if (!owner) return;
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
        delete owner;
        return;
    }
    if (status != WINHTTP_CALLBACK_STATUS_REQUEST_ERROR &&
        status != WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE &&
        status != WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE &&
        status != WINHTTP_CALLBACK_STATUS_READ_COMPLETE) return;
    const auto ref = *owner;
    ref->received.store(length);
    ref->status.store(status);
    SetEvent(ref->event.h);
}

bool origin_allowed(const Origin& o) noexcept {
#ifdef SHER_WAN_CODE_TESTING
    if (!o.https) return o.host == "127.0.0.1" && o.port >= 1024;
#else
    if (!o.https) return false;
#endif
    std::string normalized;
    return o.port != 0 && valid_dns_host(o.host, normalized) && normalized == o.host;
}

Result post_request(const Origin& origin, const wchar_t* path, std::string_view bearer,
                    std::string_view payload, std::size_t max_out, unsigned recv_timeout_ms,
                    DWORD& http_status, std::string& out, const Lifetime& life, unsigned* poll_delay = nullptr) {
    out.clear();
    http_status = 0;
    if (!origin_allowed(origin) || payload.size() > max_sdp || max_out > max_response) return Result::invalid;
    if (!bearer.empty() && !valid_token(bearer)) return Result::invalid;
    if (!life.alive()) return life.stopped() ? Result::cancelled : Result::network;

    const DWORD flags = (origin.https ? WINHTTP_FLAG_SECURE : 0u) | WINHTTP_FLAG_REFRESH;
    HINTERNET hSession = nullptr;
    if (origin.https) {
        hSession = WinHttpOpen(L"SherScreenPro/0.5", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    }
    if (!hSession) {
        hSession = WinHttpOpen(L"SherScreenPro/0.5", WINHTTP_ACCESS_TYPE_NO_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    }
    Internet session(hSession);
    if (!session.h || !WinHttpSetTimeouts(session.h, 3000, 3500, 3500, static_cast<int>(recv_timeout_ms)))
        return Result::network;

    if (origin.https) {
        constexpr DWORD tls12 = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
        if (!option(session.h, WINHTTP_OPTION_SECURE_PROTOCOLS, tls12 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3))
#endif
        {
            if (!option(session.h, WINHTTP_OPTION_SECURE_PROTOCOLS, tls12)) return Result::network;
        }
    }

    const std::wstring whost = wide(origin.host);
    Internet conn(WinHttpConnect(session.h, whost.c_str(), static_cast<INTERNET_PORT>(origin.port), 0));
    if (!conn.h) return Result::network;

    Internet req(WinHttpOpenRequest(conn.h, L"POST", path, nullptr, WINHTTP_NO_REFERER,
                                    WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!req.h ||
        !option(req.h, WINHTTP_OPTION_DISABLE_FEATURE,
                WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION) ||
        !option(req.h, WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE, 16384)) {
        return Result::network;
    }

    auto io = std::make_shared<Transfer>();
    if (!io->event) return Result::network;
    io->body.assign(payload);
    io->headers = L"Accept: application/octet-stream\r\n"
                  L"Accept-Encoding: identity\r\n"
                  L"Cache-Control: no-store\r\n"
                  L"Content-Type: application/octet-stream\r\n"
                  L"Content-Length: " + std::to_wstring(payload.size()) + L"\r\n";
    if (!bearer.empty()) {
        io->headers += L"Authorization: Bearer ";
        for (char c : bearer) io->headers.push_back(static_cast<wchar_t>(c));
        io->headers += L"\r\n";
    }

    auto owner = std::make_unique<Context>(io);
    DWORD_PTR ctx = reinterpret_cast<DWORD_PTR>(owner.get());
    if (!WinHttpSetOption(req.h, WINHTTP_OPTION_CONTEXT_VALUE, &ctx, sizeof(ctx))) return Result::network;
    constexpr DWORD events = WINHTTP_CALLBACK_FLAG_HANDLES | WINHTTP_CALLBACK_FLAG_REQUEST_ERROR |
                             WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE | WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE |
                             WINHTTP_CALLBACK_FLAG_READ_COMPLETE;
    if (WinHttpSetStatusCallback(req.h, notify, events, 0) == WINHTTP_INVALID_STATUS_CALLBACK)
        return Result::network;
    (void)owner.release();

    auto interrupted = [&]() { return life.stopped() ? Result::cancelled : Result::network; };
    const auto bytes = static_cast<DWORD>(payload.size());
    if (!life.alive() ||
        !WinHttpSendRequest(req.h, io->headers.c_str(), static_cast<DWORD>(io->headers.size()),
                            bytes ? io->body.data() : WINHTTP_NO_REQUEST_DATA, bytes, bytes, ctx) ||
        !io->completed(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE, life) ||
        !life.alive() ||
        !WinHttpReceiveResponse(req.h, nullptr) ||
        !io->completed(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE, life)) {
        return interrupted();
    }

    DWORD code{}, n = sizeof(code);
    if (!WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &code, &n, WINHTTP_NO_HEADER_INDEX)) {
        return interrupted();
    }
    if (!life.alive()) return interrupted();
    http_status = code;

    if (code == 429) {
        if (poll_delay) *poll_delay = net::poll_retry_after(req.h);
        return Result::rate_limited;
    }
    if (code == 401 || code == 403 || code == 409) return Result::denied;
    if (code == 404) return Result::not_found;
    if (code == 410) return Result::expired;
    if (code >= 500) return Result::network;
    if (code == 204) return Result::ok;
    if (code != 200) return Result::invalid;

    wchar_t ctype[128]{};
    n = sizeof(ctype);
    if (!WinHttpQueryHeaders(req.h, WINHTTP_QUERY_CONTENT_TYPE, WINHTTP_HEADER_NAME_BY_INDEX,
                             ctype, &n, WINHTTP_NO_HEADER_INDEX)) {
        return Result::invalid;
    }
    std::wstring_view ct_view(ctype);
    if (const auto semi = ct_view.find(L';'); semi != ct_view.npos) ct_view = ct_view.substr(0, semi);
    while (!ct_view.empty() && ct_view.back() == L' ') ct_view.remove_suffix(1);
    if (_wcsicmp(std::wstring(ct_view).c_str(), L"application/octet-stream") != 0) return Result::invalid;

    std::string body;
    for (;;) {
        if (!life.alive() ||
            !WinHttpReadData(req.h, io->buffer.data(), static_cast<DWORD>(io->buffer.size()), nullptr) ||
            !io->completed(WINHTTP_CALLBACK_STATUS_READ_COMPLETE, life)) {
            return interrupted();
        }
        const DWORD got = io->received.load();
        if (!got) break;
        if (got > io->buffer.size() || got > max_out - body.size()) return Result::invalid;
        body.append(io->buffer.data(), got);
    }
    if (!life.alive()) return interrupted();
    out = std::move(body);
    return Result::ok;
}

std::string read_adjacent_text(const wchar_t* filename, std::size_t limit) {
    std::wstring path(32768, L'\0');
    const DWORD len = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!len || len >= path.size()) return {};
    path.resize(len);
    const auto slash = path.find_last_of(L'\\');
    if (slash == path.npos) return {};
    path.resize(slash + 1);
    path += filename;
    Handle f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!f || !GetFileInformationByHandle(f.h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        return {};
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(f.h, &size) || size.QuadPart <= 0 || static_cast<std::size_t>(size.QuadPart) > limit) return {};
    std::string raw(static_cast<std::size_t>(size.QuadPart), '\0');
    DWORD got{};
    if (!ReadFile(f.h, raw.data(), static_cast<DWORD>(raw.size()), &got, nullptr) || got != raw.size()) return {};
    return raw;
}

std::string read_adjacent_config() {
    const std::string raw = read_adjacent_text(L"rendezvous.txt", 512);
    std::string_view rest = raw;
    while (!rest.empty()) {
        const auto nl = rest.find('\n');
        auto line = trim_ascii(rest.substr(0, nl));
        if (!line.empty() && line.front() != '#') return std::string(line);
        if (nl == rest.npos) break;
        rest.remove_prefix(nl + 1);
    }
    return {};
}

bool env_string(const wchar_t* name, std::string& out) {
    out.clear();
    wchar_t buf[512]{};
    const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    if (!n || n >= std::size(buf)) return false;
    std::string ascii;
    if (!narrow_ascii(std::wstring_view(buf, n), ascii)) return false;
    out.assign(trim_ascii(ascii));
    return !out.empty();
}

} // namespace

bool parse_origin(std::string_view raw, Origin& out, bool allow_loopback_http) noexcept {
    out = {};
    if (raw.size() < 10 || raw.size() > 253) return false;
    bool https = true;
    std::uint16_t port = 443;
    if (raw.starts_with("https://")) {
        raw.remove_prefix(8);
    } else if (allow_loopback_http && raw.starts_with("http://")) {
        https = false;
        port = 0;
        raw.remove_prefix(7);
    } else {
        return false;
    }
    if (raw.ends_with('/')) raw.remove_suffix(1);
    if (raw.empty()) return false;
    for (char c : raw) {
        if (c <= 32 || c >= 127 || c == '/' || c == '?' || c == '#' || c == '@' || c == '\\') return false;
    }
    const auto colon = raw.find(':');
    const auto host_part = raw.substr(0, colon);
    if (colon != raw.npos) {
        const auto port_part = raw.substr(colon + 1);
        if (port_part.empty() || port_part.size() > 5 || port_part.front() == '0') return false;
        unsigned parsed = 0;
        const auto rc = std::from_chars(port_part.data(), port_part.data() + port_part.size(), parsed);
        if (rc.ec != std::errc{} || rc.ptr != port_part.data() + port_part.size() || parsed == 0 || parsed > 65535)
            return false;
        port = static_cast<std::uint16_t>(parsed);
    }
    if (!https) {
        if (host_part != "127.0.0.1" || port < 1024) return false;
        out = {"127.0.0.1", port, false};
        return true;
    }
    std::string normalized;
    if (!valid_dns_host(host_part, normalized)) return false;
    out = {std::move(normalized), port, true};
    return true;
}

std::string format_origin(const Origin& origin) {
    std::string s = origin.https ? "https://" : "http://";
    s += origin.host;
    if ((origin.https && origin.port != 443) || (!origin.https && origin.port != 80)) {
        s += ':';
        s += std::to_string(origin.port);
    }
    return s;
}

std::wstring load_saved_url() {
    wchar_t buf[300]{};
    DWORD bytes = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, config_key, config_value, RRF_RT_REG_SZ,
                     nullptr, buf, &bytes) != ERROR_SUCCESS || bytes < sizeof(wchar_t)) {
        return {};
    }
    buf[std::size(buf) - 1] = L'\0';
    return std::wstring(buf);
}

bool save_url(std::wstring_view url) {
    std::string ascii;
    if (!narrow_ascii(url, ascii)) return false;
    const auto trimmed = trim_ascii(ascii);
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, config_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    bool ok = false;
    if (trimmed.empty()) {
        const auto rc = RegDeleteValueW(key, config_value);
        ok = (rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND);
    } else {
        Origin parsed;
        if (parse_origin(trimmed, parsed, false)) {
            const auto formatted = wide(format_origin(parsed));
            const DWORD size = static_cast<DWORD>((formatted.size() + 1) * sizeof(wchar_t));
            ok = RegSetValueExW(key, config_value, 0, REG_SZ,
                                reinterpret_cast<const BYTE*>(formatted.c_str()), size) == ERROR_SUCCESS;
        }
    }
    RegCloseKey(key);
    return ok;
}

bool configured_origin(Origin& out) {
    out = {};
    std::string env_url;
    if (env_string(L"SHER_RENDEZVOUS_URL", env_url)) {
#ifdef SHER_WAN_CODE_TESTING
        return parse_origin(env_url, out, true);
#else
        return parse_origin(env_url, out, false);
#endif
    }
    // Keep loopback-constrained tests isolated from user Registry/config settings.
    std::string bind_addr;
    if (env_string(L"SHER_BIND_ADDRESS", bind_addr) && bind_addr == "127.0.0.1") {
        return false;
    }
    const auto saved = load_saved_url();
    if (!saved.empty()) {
        std::string ascii;
        if (narrow_ascii(saved, ascii) && parse_origin(trim_ascii(ascii), out, false)) return true;
    }
    const auto adjacent = read_adjacent_config();
    if (!adjacent.empty() && parse_origin(adjacent, out, false)) return true;
    constexpr std::string_view baked = SHER_DEFAULT_RENDEZVOUS_URL;
    if (!baked.empty() && parse_origin(trim_ascii(baked), out, false)) return true;
    return false;
}

std::wstring effective_url() {
    Origin o;
    return configured_origin(o) ? wide(format_origin(o)) : std::wstring{};
}

bool parse_turn_url(std::string_view raw, std::string& normalized) noexcept {
    normalized.clear();
    raw = trim_ascii(raw);
    if (raw.size() < 9 || raw.size() > 512) return false;
    for (char c : raw) {
        if (c <= 32 || c >= 127 || c == '\\' || c == '#') return false;
    }
    std::string scheme;
    if (raw.size() >= 6 && _strnicmp(raw.data(), "turns:", 6) == 0) {
        scheme = "turns:";
        raw.remove_prefix(6);
    } else if (raw.size() >= 5 && _strnicmp(raw.data(), "turn:", 5) == 0) {
        scheme = "turn:";
        raw.remove_prefix(5);
    } else {
        return false;
    }
    if (raw.starts_with("//")) raw.remove_prefix(2);
    std::string_view query;
    if (const auto q = raw.find('?'); q != raw.npos) {
        query = raw.substr(q);
        raw = raw.substr(0, q);
        if (query != "?transport=udp" && query != "?transport=tcp") return false;
    }
    std::string_view creds;
    if (const auto at = raw.rfind('@'); at != raw.npos) {
        creds = raw.substr(0, at);
        raw = raw.substr(at + 1);
        if (creds.empty() || creds.find('@') != creds.npos) return false;
    }
    if (raw.empty() || raw.find('/') != raw.npos) return false;
    std::string_view host_part = raw;
    std::string_view port_part;
    if (const auto colon = raw.rfind(':'); colon != raw.npos) {
        host_part = raw.substr(0, colon);
        port_part = raw.substr(colon + 1);
        if (port_part.empty() || port_part.size() > 5 || port_part.front() == '0') return false;
        unsigned port = 0;
        const auto rc = std::from_chars(port_part.data(), port_part.data() + port_part.size(), port);
        if (rc.ec != std::errc{} || rc.ptr != port_part.data() + port_part.size() || port == 0 || port > 65535)
            return false;
    }
    std::string host_norm;
    if (!valid_dns_host(host_part, host_norm)) return false;
    normalized = scheme;
    if (!creds.empty()) {
        normalized += creds;
        normalized += '@';
    }
    normalized += host_norm;
    if (!port_part.empty()) {
        normalized += ':';
        normalized += port_part;
    }
    normalized += query;
    return true;
}

namespace {
void collect_turn_list(std::string_view text, std::vector<std::string>& out) {
    while (!text.empty() && out.size() < 4) {
        const auto split = text.find_first_of(";\r\n");
        auto part = trim_ascii(text.substr(0, split));
        if (!part.empty() && part.front() != '#') {
            std::string norm;
            if (parse_turn_url(part, norm) &&
                std::find(out.begin(), out.end(), norm) == out.end()) {
                out.push_back(std::move(norm));
            }
        }
        if (split == text.npos) break;
        text.remove_prefix(split + 1);
    }
}
} // namespace

std::wstring load_saved_turn() {
    wchar_t buf[1024]{};
    DWORD bytes = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, config_key, turn_value, RRF_RT_REG_SZ,
                     nullptr, buf, &bytes) != ERROR_SUCCESS || bytes < sizeof(wchar_t)) {
        return {};
    }
    buf[std::size(buf) - 1] = L'\0';
    return std::wstring(buf);
}

bool save_turn(std::wstring_view urls) {
    std::string ascii;
    if (!narrow_ascii(urls, ascii)) return false;
    const auto trimmed = trim_ascii(ascii);
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, config_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    bool ok = false;
    if (trimmed.empty()) {
        const auto rc = RegDeleteValueW(key, turn_value);
        ok = (rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND);
    } else {
        std::vector<std::string> parsed;
        std::string_view rest = trimmed;
        bool all_valid = true;
        while (!rest.empty()) {
            const auto split = rest.find_first_of(";\r\n");
            auto part = trim_ascii(rest.substr(0, split));
            if (!part.empty()) {
                std::string norm;
                if (!parse_turn_url(part, norm)) { all_valid = false; break; }
                if (parsed.size() < 4 && std::find(parsed.begin(), parsed.end(), norm) == parsed.end())
                    parsed.push_back(std::move(norm));
            }
            if (split == rest.npos) break;
            rest.remove_prefix(split + 1);
        }
        if (all_valid && !parsed.empty()) {
            std::string joined;
            for (size_t i = 0; i < parsed.size(); ++i) {
                if (i) joined += ';';
                joined += parsed[i];
            }
            const auto formatted = wide(joined);
            const DWORD size = static_cast<DWORD>((formatted.size() + 1) * sizeof(wchar_t));
            ok = RegSetValueExW(key, turn_value, 0, REG_SZ,
                                reinterpret_cast<const BYTE*>(formatted.c_str()), size) == ERROR_SUCCESS;
        }
    }
    RegCloseKey(key);
    return ok;
}

std::vector<std::string> configured_turn_servers() {
    std::vector<std::string> out;
    std::string env_turn;
    if (env_string(L"SHER_TURN_URL", env_turn)) {
        collect_turn_list(env_turn, out);
        return out;
    }
    std::string bind_addr;
    if (env_string(L"SHER_BIND_ADDRESS", bind_addr) && bind_addr == "127.0.0.1") {
        return out;
    }
    const auto saved = load_saved_turn();
    if (!saved.empty()) {
        std::string ascii;
        if (narrow_ascii(saved, ascii)) collect_turn_list(ascii, out);
        if (!out.empty()) return out;
    }
    const auto adjacent = read_adjacent_text(L"turn.txt", 2048);
    if (!adjacent.empty()) collect_turn_list(adjacent, out);
    return out;
}

std::wstring effective_turn() {
    const auto list = configured_turn_servers();
    std::wstring out;
    for (size_t i = 0; i < list.size(); ++i) {
        if (i) out += L";";
        out += wide(list[i]);
    }
    return out;
}

Result create_room(const Origin& origin, std::string_view offer_sdp, Created& out, std::stop_token stop) {
    out = {};
    if (!valid_sdp_shape(offer_sdp)) return Result::invalid;
    try {
        const Lifetime life{stop, GetTickCount64() + 10000};
        DWORD status{};
        std::string body;
        const auto res = post_request(origin, L"/v1/code/create", {}, offer_sdp, 256, 8000, status, body, life);
        if (res != Result::ok) return res;
        if (status != 200) return Result::invalid;
        const auto nl1 = body.find('\n');
        if (nl1 == body.npos) return Result::invalid;
        const auto nl2 = body.find('\n', nl1 + 1);
        if (nl2 == body.npos) return Result::invalid;
        auto nl3 = body.find('\n', nl2 + 1);
        if (nl3 == body.npos) nl3 = body.size();
        const std::string_view code = std::string_view(body).substr(0, nl1);
        const std::string_view token = std::string_view(body).substr(nl1 + 1, nl2 - nl1 - 1);
        const std::string_view ttl_str = std::string_view(body).substr(nl2 + 1, nl3 - nl2 - 1);
        unsigned ttl = 0;
        const auto rc = std::from_chars(ttl_str.data(), ttl_str.data() + ttl_str.size(), ttl);
        if (!valid_digits(code) || !valid_token(token) || rc.ec != std::errc{} ||
            rc.ptr != ttl_str.data() + ttl_str.size() || ttl < 5000 || ttl > default_ttl_ms) {
            erase(body);
            return Result::invalid;
        }
        out.code = wide(code);
        out.host_token.assign(token);
        out.ttl_ms = ttl;
        erase(body);
        return Result::ok;
    } catch (...) {
        return Result::network;
    }
}

Result poll_answer(const Origin& origin, std::string_view host_token, std::string& answer_sdp,
                   unsigned remaining_ms, std::stop_token stop) {
    answer_sdp.clear();
    if (!valid_token(host_token) || !remaining_ms || remaining_ms > default_ttl_ms) return Result::invalid;
    try {
        const Tick deadline = GetTickCount64() + remaining_ms;
        unsigned consecutive_errors = 0;
        net::PollRetry retry;
        while (!stop.stop_requested()) {
            const Tick now = GetTickCount64();
            if (now >= deadline) return Result::expired;
            const unsigned left = static_cast<unsigned>(deadline - now);
            const unsigned slice = std::min<unsigned>(left, 21000);
            const Lifetime life{stop, now + slice};
            DWORD status{};
            std::string body;
            unsigned server_wait{};
            const auto res = post_request(origin, L"/v1/code/poll", host_token, {}, max_sdp, 20000, status, body, life, &server_wait);
            if (stop.stop_requested() || res == Result::cancelled) return Result::cancelled;
            const auto completed = GetTickCount64();
            if (completed >= deadline) return Result::expired;
            if (res == Result::rate_limited) {
                const auto delay = retry.throttle(static_cast<unsigned>(deadline - completed), server_wait,
                                                  completed ^ GetCurrentProcessId());
                if (!delay) return Result::rate_limited;
                while (!stop.stop_requested() && GetTickCount64() < completed + delay)
                    std::this_thread::sleep_for(20ms);
                continue;
            }
            if (res == Result::ok && status == 200) {
                if (!valid_sdp_shape(body)) return Result::invalid;
                answer_sdp = std::move(body);
                return Result::ok;
            }
            if (res == Result::ok && status == 204) {
                retry.delivered();
                consecutive_errors = 0;
                continue;
            }
            if (res == Result::expired || res == Result::not_found) return Result::expired;
            if (res == Result::denied || res == Result::invalid) return res;
            if (++consecutive_errors >= 3) return Result::network;
            const Tick backoff = std::min(deadline, GetTickCount64() + 600u * consecutive_errors);
            while (!stop.stop_requested() && GetTickCount64() < backoff) std::this_thread::sleep_for(25ms);
        }
        return Result::cancelled;
    } catch (...) {
        return Result::network;
    }
}

void close_room(const Origin& origin, std::string_view host_token) noexcept {
    if (!valid_token(host_token)) return;
    try {
        const Lifetime life{{}, GetTickCount64() + 1500};
        DWORD status{};
        std::string unused;
        (void)post_request(origin, L"/v1/code/close", host_token, {}, 64, 1500, status, unused, life);
    } catch (...) {}
}

Result join_room(const Origin& origin, std::wstring_view code, Joined& out, std::stop_token stop) {
    out = {};
    if (!valid_digits_w(code)) return Result::invalid;
    std::string digits;
    if (!narrow_ascii(code, digits)) return Result::invalid;
    try {
        const Lifetime life{stop, GetTickCount64() + 10000};
        DWORD status{};
        std::string body;
        const auto res = post_request(origin, L"/v1/code/join", {}, digits, max_sdp + 64, 8000, status, body, life);
        if (res != Result::ok) return res;
        if (status != 200) return Result::invalid;
        const auto nl = body.find('\n');
        if (nl == body.npos) {
            erase(body);
            return Result::invalid;
        }
        const std::string_view token = std::string_view(body).substr(0, nl);
        const std::string_view offer = std::string_view(body).substr(nl + 1);
        if (!valid_token(token) || !valid_sdp_shape(offer)) {
            erase(body);
            return Result::invalid;
        }
        out.guest_token.assign(token);
        out.offer.assign(offer);
        erase(body);
        return Result::ok;
    } catch (...) {
        return Result::network;
    }
}

Result submit_answer(const Origin& origin, std::string_view guest_token, std::string_view answer_sdp,
                     std::stop_token stop) {
    if (!valid_token(guest_token) || !valid_sdp_shape(answer_sdp)) return Result::invalid;
    try {
        const Lifetime life{stop, GetTickCount64() + 10000};
        DWORD status{};
        std::string unused;
        const auto res = post_request(origin, L"/v1/code/answer", guest_token, answer_sdp, 64, 8000, status, unused, life);
        if (res != Result::ok) return res;
        return status == 204 ? Result::ok : Result::invalid;
    } catch (...) {
        return Result::network;
    }
}

} // namespace sher::wan_code
