#include "icv6_config.h"
#include "icv6_util.h"
#include "injciv6_ipc.h"

#include <ctype.h>
#include <stdlib.h>
#include <vector>

namespace icv6 {

/* ======================= minimal JSON reader ======================= */

namespace {

struct JsonReader {
    const std::string &s;
    size_t i = 0;
    std::string err;

    explicit JsonReader(const std::string &str) : s(str) {}

    bool fail(const char *m) {
        if (err.empty()) err = std::string(m) + " at offset " + std::to_string(i);
        return false;
    }

    void ws() {
        for (;;) {
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
            /* lenient: // and block comments */
            if (i + 1 < s.size() && s[i] == '/' && s[i + 1] == '/') {
                while (i < s.size() && s[i] != '\n') i++;
                continue;
            }
            if (i + 1 < s.size() && s[i] == '/' && s[i + 1] == '*') {
                size_t e = s.find("*/", i + 2);
                i = (e == std::string::npos) ? s.size() : e + 2;
                continue;
            }
            break;
        }
    }

    static void put_utf8(std::string &o, uint32_t cp) {
        if (cp < 0x80) o += (char)cp;
        else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) {
            o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F));
        } else {
            o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F));
            o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F));
        }
    }

    bool hex4(uint32_t &v) {
        if (i + 4 > s.size()) return fail("bad \\u escape");
        v = 0;
        for (int k = 0; k < 4; k++) {
            char c = s[i++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
            else return fail("bad hex digit");
        }
        return true;
    }

    bool str(std::string &out) {
        out.clear();
        if (i >= s.size() || s[i] != '"') return fail("expected string");
        i++;
        while (i < s.size()) {
            char c = s[i++];
            if (c == '"') return true;
            if (c == '\\') {
                if (i >= s.size()) break;
                char e = s[i++];
                switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    uint32_t cp = 0;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                        i += 2;
                        uint32_t lo = 0;
                        if (!hex4(lo)) return false;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    put_utf8(out, cp);
                    break;
                }
                default: return fail("bad escape");
                }
            } else {
                out += c;
            }
        }
        return fail("unterminated string");
    }

    /* value kinds */
    enum Kind { K_NULL, K_BOOL, K_NUM, K_STR, K_OTHER };

    bool value(Kind &k, std::string &sv, double &nv, bool &bv) {
        ws();
        if (i >= s.size()) return fail("unexpected end");
        char c = s[i];
        if (c == '"') { k = K_STR; return str(sv); }
        if (c == '{' || c == '[') { k = K_OTHER; return skip_container(); }
        if (s.compare(i, 4, "true") == 0) { i += 4; k = K_BOOL; bv = true; return true; }
        if (s.compare(i, 5, "false") == 0) { i += 5; k = K_BOOL; bv = false; return true; }
        if (s.compare(i, 4, "null") == 0) { i += 4; k = K_NULL; return true; }
        if (c == '-' || (c >= '0' && c <= '9')) {
            const char *start = s.c_str() + i;
            char *end = NULL;
            nv = strtod(start, &end);
            if (end == start) return fail("bad number");
            i += (size_t)(end - start);
            k = K_NUM;
            return true;
        }
        return fail("unexpected character");
    }

    bool skip_container() {
        int depth = 0;
        while (i < s.size()) {
            char c = s[i];
            if (c == '"') {
                std::string dummy;
                if (!str(dummy)) return false;
                continue;
            }
            if (c == '{' || c == '[') depth++;
            else if (c == '}' || c == ']') {
                depth--;
                if (depth == 0) { i++; return true; }
            }
            i++;
        }
        return fail("unterminated container");
    }
};

bool parse_role(const std::string &v, int &out) {
    if (v == "host" || v == "server") { out = ICV6_ROLE_HOST; return true; }
    if (v == "client") { out = ICV6_ROLE_CLIENT; return true; }
    return false;
}

bool parse_mode(const std::string &v, int &out) {
    if (v == "auto") { out = ICV6_MODE_AUTO; return true; }
    if (v == "ipv6") { out = ICV6_MODE_IPV6; return true; }
    if (v == "ipv4") { out = ICV6_MODE_IPV4; return true; }
    if (v == "vlan_broadcast" || v == "vlan") { out = ICV6_MODE_VLAN_BROADCAST; return true; }
    return false;
}

bool parse_level(const std::string &v, int &out) {
    if (v == "off") { out = 0; return true; }
    if (v == "error") { out = 1; return true; }
    if (v == "info") { out = 2; return true; }
    if (v == "debug") { out = 3; return true; }
    return false;
}

bool port_ok(double d) { return d >= 1 && d <= 65535 && d == (double)(int)d; }

} // namespace

bool parse_config_json(const std::string &text, Config &out, std::string &err) {
    JsonReader r(text);
    /* skip UTF-8 BOM */
    if (text.size() >= 3 && (uint8_t)text[0] == 0xEF && (uint8_t)text[1] == 0xBB && (uint8_t)text[2] == 0xBF) r.i = 3;
    r.ws();
    if (r.i >= text.size() || text[r.i] != '{') {
        err = "config is not a JSON object";
        return false;
    }
    r.i++;
    Config c = out;
    bool first = true;
    for (;;) {
        r.ws();
        if (r.i < text.size() && text[r.i] == '}') { r.i++; break; }
        if (!first) {
            if (r.i >= text.size() || text[r.i] != ',') {
                r.fail("expected ','");
                err = r.err;
                return false;
            }
            r.i++;
            r.ws();
            if (r.i < text.size() && text[r.i] == '}') { r.i++; break; } /* tolerate trailing comma */
        }
        first = false;
        std::string key;
        if (!r.str(key)) { err = r.err; return false; }
        r.ws();
        if (r.i >= text.size() || text[r.i] != ':') { r.fail("expected ':'"); err = r.err; return false; }
        r.i++;
        JsonReader::Kind k;
        std::string sv;
        double nv = 0;
        bool bv = false;
        if (!r.value(k, sv, nv, bv)) { err = r.err; return false; }

        auto want_bool = [&](bool &dst) {
            if (k == JsonReader::K_BOOL) dst = bv;
            else if (k == JsonReader::K_NUM) dst = nv != 0;
            else err = "key '" + key + "' expects a boolean";
        };
        auto want_port = [&](uint16_t &dst) {
            if (k == JsonReader::K_NUM && port_ok(nv)) dst = (uint16_t)nv;
            else if (k == JsonReader::K_STR && port_ok(atof(sv.c_str()))) dst = (uint16_t)atoi(sv.c_str());
            else err = "key '" + key + "' expects a port number 1-65535";
        };

        if (key == "version") { if (k == JsonReader::K_NUM) c.version = (int)nv; }
        else if (key == "role") {
            if (k != JsonReader::K_STR || !parse_role(sv, c.role)) err = "invalid role (host|client)";
        } else if (key == "mode") {
            if (k != JsonReader::K_STR || !parse_mode(sv, c.mode)) err = "invalid mode (auto|ipv6|ipv4|vlan_broadcast)";
        } else if (key == "host_address") {
            if (k == JsonReader::K_STR) c.host_address = sv;
            else if (k == JsonReader::K_NULL) c.host_address.clear();
            else err = "host_address expects a string";
        } else if (key == "host_port") want_port(c.host_port);
        else if (key == "game_port") want_port(c.game_port);
        else if (key == "discovery_port_base") {
            want_port(c.discovery_port_base);
            if (c.discovery_port_base > 65535 - 99) err = "discovery_port_base too large";
        } else if (key == "enable_p2p") want_bool(c.enable_p2p);
        else if (key == "enable_engine_patch") want_bool(c.enable_engine_patch);
        else if (key == "vlan_broadcast_fanout") want_bool(c.vlan_broadcast_fanout);
        else if (key == "mtu_clamp_1200") want_bool(c.mtu_clamp_1200);
        else if (key == "log_level") {
            if (k == JsonReader::K_STR) { if (!parse_level(sv, c.log_level)) err = "invalid log_level"; }
            else if (k == JsonReader::K_NUM && nv >= 0 && nv <= 3) c.log_level = (int)nv;
            else err = "invalid log_level";
        } else if (key == "config_seq") {
            if (k == JsonReader::K_NUM && nv >= 0) c.config_seq = (uint32_t)nv;
        } else if (key == "debug_drop_direct") want_bool(c.debug_drop_direct);
        else if (key == "debug_block_p2p") want_bool(c.debug_block_p2p);
        /* unknown keys ignored for forward compatibility */
        if (!err.empty()) return false;
    }
    out = c;
    return true;
}

bool parse_legacy_config(const std::string &text, Config &out) {
    /* first whitespace separated token */
    size_t b = text.find_first_not_of(" \t\r\n\xEF\xBB\xBF");
    if (b == std::string::npos) return false;
    size_t e = text.find_first_of(" \t\r\n", b);
    std::string tok = text.substr(b, e == std::string::npos ? std::string::npos : e - b);
    if (tok.empty()) return false;
    if (tok == "255.255.255.255") {
        out.role = ICV6_ROLE_CLIENT;
        out.mode = ICV6_MODE_VLAN_BROADCAST;
        out.host_address.clear();
    } else if (tok == "::" || tok == "::0" || tok == "0.0.0.0" || tok == "[::]") {
        out.role = ICV6_ROLE_HOST;
        out.mode = ICV6_MODE_AUTO;
        out.host_address.clear();
    } else {
        out.role = ICV6_ROLE_CLIENT;
        out.mode = ICV6_MODE_AUTO;
        out.host_address = tok;
    }
    return true;
}

/* ======================= file handling ======================= */

static std::wstring env_override() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"INJCIV6_CONFIG", buf, sizeof(buf) / sizeof(buf[0]));
    if (n == 0 || n >= sizeof(buf) / sizeof(buf[0])) return std::wstring();
    return std::wstring(buf, n);
}

std::wstring config_dir() {
    std::wstring ov = env_override();
    if (!ov.empty()) {
        size_t p = ov.find_last_of(L"\\/");
        return p == std::wstring::npos ? std::wstring(L".") : ov.substr(0, p);
    }
    std::vector<wchar_t> buf(MAX_PATH);
    for (;;) {
        DWORD n = GetModuleFileNameW(NULL, buf.data(), (DWORD)buf.size());
        if (n == 0) return L".";
        if (n < buf.size()) {
            std::wstring p(buf.data(), n);
            size_t pos = p.find_last_of(L"\\/");
            return pos == std::wstring::npos ? std::wstring(L".") : p.substr(0, pos);
        }
        if (buf.size() > 32768) return L".";
        buf.resize(buf.size() * 2);
    }
}

std::wstring config_json_path() {
    std::wstring ov = env_override();
    if (!ov.empty()) return ov;
    return config_dir() + L"\\" + ICV6_CONFIG_FILE;
}

static bool read_file_utf8(const std::wstring &path, std::string &out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart > 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    out.resize((size_t)sz.QuadPart);
    DWORD rd = 0;
    BOOL ok = sz.QuadPart == 0 ? TRUE : ReadFile(h, &out[0], (DWORD)sz.QuadPart, &rd, NULL);
    CloseHandle(h);
    if (!ok) return false;
    out.resize(rd);
    return true;
}

static uint64_t file_mtime(const std::wstring &path) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return 0;
    return ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) ^ fad.ftLastWriteTime.dwLowDateTime ^
           ((uint64_t)fad.nFileSizeLow << 1);
}

uint64_t config_mtime() {
    uint64_t m = file_mtime(config_json_path());
    if (m == 0 && env_override().empty()) m = file_mtime(config_dir() + L"\\" + ICV6_LEGACY_CONFIG);
    return m;
}

ConfigSource load_config(Config &out, std::string &err) {
    err.clear();
    std::string text;
    if (read_file_utf8(config_json_path(), text)) {
        Config c = out;
        if (parse_config_json(text, c, err)) {
            out = c;
            return CFG_JSON;
        }
        return CFG_JSON; /* err set, out untouched (last good config kept) */
    }
    if (env_override().empty() && read_file_utf8(config_dir() + L"\\" + ICV6_LEGACY_CONFIG, text)) {
        Config c;
        if (parse_legacy_config(text, c)) {
            out = c;
            return CFG_LEGACY;
        }
        err = "legacy config empty";
        return CFG_LEGACY;
    }
    out = Config();
    return CFG_DEFAULT;
}

const char *role_name(int role) { return role == ICV6_ROLE_HOST ? "host" : "client"; }

const char *mode_name(int mode) {
    switch (mode) {
    case ICV6_MODE_IPV6: return "ipv6";
    case ICV6_MODE_IPV4: return "ipv4";
    case ICV6_MODE_VLAN_BROADCAST: return "vlan_broadcast";
    default: return "auto";
    }
}

} // namespace icv6
