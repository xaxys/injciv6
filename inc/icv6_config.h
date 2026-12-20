/*
 * injbg3 v2 - configuration (injbg3-config.json, legacy injbg3-config.txt)
 */
#pragma once

#include "injciv6_ipc.h"
#include <stdint.h>
#include <string>

namespace icv6 {

struct Config {
    int version = 2;
    int role = 0;                                     /* ICV6Role */
    int mode = 0;                                     /* ICV6Mode */
    std::string host_address;                         /* UTF-8 */
    uint16_t host_port = IBG3_DEFAULT_HOST_PORT;      /* 23243: host's game (session) port */
    uint16_t game_port = IBG3_DEFAULT_GAME_PORT;      /* 23243: local game port treated as session socket */
    uint16_t discovery_port_base = IBG3_DEFAULT_DISC_BASE; /* 23253..23262 */
    bool enable_p2p = true;
    bool enable_engine_patch = false;                 /* disabled for BG3 (no memory patches) */
    bool vlan_broadcast_fanout = true;
    bool mtu_clamp_1200 = false;                      /* reserved */
    int log_level = 2;                                /* LogLevel */
    uint32_t config_seq = 0;
    bool debug_drop_direct = false;
    bool debug_block_p2p = false;
};

enum ConfigSource { CFG_DEFAULT = 0, CFG_JSON = 1, CFG_LEGACY = 2 };

bool parse_config_json(const std::string &text, Config &out, std::string &err);
bool parse_legacy_config(const std::string &text, Config &out);

std::wstring config_json_path();
std::wstring config_dir();

ConfigSource load_config(Config &out, std::string &err);
uint64_t config_mtime();

const char *role_name(int role);
const char *mode_name(int mode);

} // namespace icv6
