/*
 * injciv6 v2 - configuration (injciv6-config.json, legacy injciv6-config.txt)
 */
#pragma once

#include <stdint.h>
#include <string>

namespace icv6 {

struct Config {
    int version = 2;
    int role = 0;                 /* ICV6Role */
    int mode = 0;                 /* ICV6Mode */
    std::string host_address;     /* UTF-8 */
    uint16_t host_port = 62056;   /* host's game (session) port */
    uint16_t game_port = 62056;   /* local game port treated as session socket */
    uint16_t discovery_port_base = 62900;
    bool enable_p2p = true;
    bool enable_engine_patch = true;
    bool vlan_broadcast_fanout = true;
    bool mtu_clamp_1200 = false;  /* reserved */
    int log_level = 2;            /* LogLevel */
    uint32_t config_seq = 0;
    bool debug_drop_direct = false;
    bool debug_block_p2p = false;
};

enum ConfigSource { CFG_DEFAULT = 0, CFG_JSON = 1, CFG_LEGACY = 2 };

/* Pure parsers (unit tested). On error `err` is filled and false returned;
 * `out` keeps the fields parsed so far on top of its previous content. */
bool parse_config_json(const std::string &text, Config &out, std::string &err);
bool parse_legacy_config(const std::string &text, Config &out);

/* Directory containing the config / log (game exe dir) or the INJCIV6_CONFIG override. */
std::wstring config_json_path();
std::wstring config_dir();

/* Loads the config file. Returns source; err non-empty on parse error. */
ConfigSource load_config(Config &out, std::string &err);

/* Last write time of the active config file (0 if missing). */
uint64_t config_mtime();

const char *role_name(int role);
const char *mode_name(int mode);

} // namespace icv6
