/*
 * injciv6 v2 - DLL <-> GUI shared contract (ABI version 2)
 *
 * This header is plain C (usable from C, C++ and as a reference for Go
 * binary decoding). Everything is fixed width with explicit padding and
 * compile-time size checks.
 *
 * Shared memory : "Local\\InjCiv6State_<PID>"   (read-only for GUI)
 * Reload event  : "Local\\InjCiv6Reload_<PID>"  (GUI SetEvent() after
 *                 atomically rewriting injciv6-config.json)
 * Config file   : <game exe dir>\\injciv6-config.json (UTF-8, no BOM required)
 *                 legacy fallback: <game exe dir>\\injciv6-config.txt
 * Log file      : <game exe dir>\\injciv6-log.txt (UTF-8)
 *
 * Byte order in SHARED MEMORY: native little-endian (x86/x64), except the
 * raw IPv4 byte arrays (vip / real_addr) which hold the address bytes in
 * network order, e.g. {169,254,254,1}.
 * Byte order on the WIRE (UDP overlay protocol): big-endian, see
 * overlay_proto.h.
 *
 * Consistent snapshot (SeqLock):
 *   do { s1 = seq; if (s1 & 1) continue; copy(); s2 = seq; } while (s1 != s2);
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ICV6_IPC_MAGIC        0x36564349u /* bytes "ICV6" in memory */
#define ICV6_IPC_ABI_VERSION  2u
#define ICV6_MAX_PEERS        32
#define ICV6_LOG_LINES        32
#define ICV6_LOG_LINE_LEN     160

#define ICV6_SHM_NAME_FMT     L"Local\\InjCiv6State_%lu"
#define ICV6_RELOAD_EVENT_FMT L"Local\\InjCiv6Reload_%lu"
#define ICV6_CONFIG_FILE      L"injciv6-config.json"
#define ICV6_LEGACY_CONFIG    L"injciv6-config.txt"
#define ICV6_LOG_FILE         L"injciv6-log.txt"
#define ICV6_STATE_FILE       L"injciv6-state.bin"

/* Virtual IP plan: 169.254.254.0/24, host = .1, clients = .2-.254 */
#define ICV6_VIP_NET_B0 169
#define ICV6_VIP_NET_B1 254
#define ICV6_VIP_NET_B2 254
#define ICV6_VIP_HOST_B3 1
/* Discovery pseudo addresses (lobby only, never used for sessions): 169.254.253.0/24 */
#define ICV6_DISC_NET_B2 253

/* dll_state */
enum ICV6DllState {
    ICV6_DLL_INIT          = 0,
    ICV6_DLL_READY         = 1, /* hooks active, no game session */
    ICV6_DLL_HOST_ACTIVE   = 2, /* host lobby/game socket open */
    ICV6_DLL_CLIENT_ACTIVE = 3, /* client game socket open */
    ICV6_DLL_ERROR         = 4,
    ICV6_DLL_UNLOADING     = 5
};

/* role */
enum ICV6Role { ICV6_ROLE_CLIENT = 0, ICV6_ROLE_HOST = 1 };

/* mode */
enum ICV6Mode {
    ICV6_MODE_AUTO           = 0,
    ICV6_MODE_IPV6           = 1,
    ICV6_MODE_IPV4           = 2,
    ICV6_MODE_VLAN_BROADCAST = 3
};

/* game_kind */
enum ICV6GameKind {
    ICV6_GAME_UNKNOWN = 0,
    ICV6_GAME_DX11    = 1,
    ICV6_GAME_DX12    = 2,
    ICV6_GAME_OTHER   = 3
};

/* flags */
#define ICV6_FLAG_P2P_ENABLED        (1u << 0)
#define ICV6_FLAG_VLAN_FANOUT        (1u << 1)
#define ICV6_FLAG_HOST_CONNECTED     (1u << 2)  /* client: JOIN_ACK received and host alive */
#define ICV6_FLAG_IPV6_READY         (1u << 3)  /* IPv6 companion socket bound */
#define ICV6_FLAG_IPV4_READY         (1u << 4)
#define ICV6_FLAG_GAME_SOCKET_ACTIVE (1u << 5)  /* game UDP socket (62056) open, v4 or v6 */
#define ICV6_FLAG_LOBBY_ACTIVE       (1u << 6)  /* host lobby socket (62900-62999) open */
#define ICV6_FLAG_ENGINE_PATCH_CFG   (1u << 7)  /* enable_engine_patch = true in config */
#define ICV6_FLAG_HOOKS_ACTIVE       (1u << 8)
#define ICV6_FLAG_CONFIG_ERROR       (1u << 9)  /* config parse error, defaults/last good used */
#define ICV6_FLAG_RESOLVE_FAILED     (1u << 10) /* host_address could not be resolved */
#define ICV6_FLAG_SEARCHING          (1u << 11) /* client discovery in progress (last 5 s) */

/* patch_status */
#define ICV6_PATCH_NETINTRO_APPLIED    (1u << 0)
#define ICV6_PATCH_ENET_APPLIED        (1u << 1)
#define ICV6_PATCH_NETINTRO_NOMATCH    (1u << 2)  /* signature not found / not unique: skipped */
#define ICV6_PATCH_ENET_NOMATCH        (1u << 3)
#define ICV6_PATCH_DISABLED            (1u << 4)  /* disabled by config */
#define ICV6_PATCH_NOT_CIV6            (1u << 5)  /* host process is not Civilization VI */
#define ICV6_PATCH_ERROR               (1u << 6)  /* VirtualProtect / MinHook / verification failure */
#define ICV6_PATCH_RELAY_BCAST_APPLIED (1u << 7)  /* FNetRelayMgr::ResolveBroadcastTarget header reset hook */
#define ICV6_PATCH_RELAY_BCAST_NOMATCH (1u << 8)

/* peer link_type */
enum ICV6LinkType {
    ICV6_LINK_NONE        = 0,
    ICV6_LINK_P2P         = 1, /* client <-> client direct (hole punched) */
    ICV6_LINK_RELAY       = 2, /* client <-> client via host relay */
    ICV6_LINK_HOST_DIRECT = 3, /* client <-> host (always direct) */
    ICV6_LINK_NATIVE      = 4  /* un-injected native LAN peer (raw IPv4) */
};

/* peer state */
enum ICV6PeerState {
    ICV6_PEER_EMPTY      = 0,
    ICV6_PEER_CONNECTING = 1,
    ICV6_PEER_CONNECTED  = 2,
    ICV6_PEER_TIMEOUT    = 3
};

#pragma pack(push, 8)

typedef struct ICV6PeerInfo {          /* 128 bytes */
    uint8_t  vip[4];                   /*  0 */
    uint8_t  link_type;                /*  4 ICV6LinkType */
    uint8_t  state;                    /*  5 ICV6PeerState */
    uint8_t  is_host;                  /*  6 */
    uint8_t  addr_family;              /*  7 0=none 1=IPv4 2=IPv6 */
    uint16_t port;                     /*  8 real UDP port (host order) */
    uint16_t rtt_ms;                   /* 10 0xFFFF = unknown */
    uint32_t last_seen_ago_ms;         /* 12 */
    uint64_t tx_packets;               /* 16 */
    uint64_t rx_packets;               /* 24 */
    uint64_t tx_bytes;                 /* 32 */
    uint64_t rx_bytes;                 /* 40 */
    uint8_t  real_addr[16];            /* 48 IPv4 in [0..3] */
    char     real_addr_str[64];        /* 64 UTF-8, e.g. "[2001:db8::1]:62056" */
} ICV6PeerInfo;

typedef struct ICV6State {             /* 10304 bytes */
    uint32_t magic;                    /*    0 ICV6_IPC_MAGIC */
    uint32_t abi_version;              /*    4 ICV6_IPC_ABI_VERSION */
    uint32_t struct_size;              /*    8 sizeof(ICV6State) */
    volatile uint32_t seq;             /*   12 SeqLock, odd = writing */
    uint32_t pid;                      /*   16 */
    uint32_t dll_state;                /*   20 ICV6DllState */
    uint8_t  role;                     /*   24 ICV6Role */
    uint8_t  mode;                     /*   25 ICV6Mode */
    uint8_t  game_kind;                /*   26 ICV6GameKind */
    uint8_t  reserved0;                /*   27 */
    uint32_t flags;                    /*   28 ICV6_FLAG_* */
    uint8_t  local_vip[4];             /*   32 0.0.0.0 until assigned */
    uint8_t  host_vip[4];              /*   36 169.254.254.1 */
    uint32_t patch_status;             /*   40 ICV6_PATCH_* */
    uint32_t config_reload_count;      /*   44 */
    uint32_t config_seq;               /*   48 echo of config "config_seq" */
    uint32_t host_epoch;               /*   52 */
    int32_t  last_wsa_error;           /*   56 last unexpected Winsock error */
    uint32_t peer_count;               /*   60 valid entries in peers[] */
    uint64_t start_time_unix_ms;       /*   64 */
    uint64_t last_update_unix_ms;      /*   72 heartbeat of the DLL (~200 ms) */
    uint64_t tx_packets;               /*   80 game packets sent through overlay */
    uint64_t rx_packets;               /*   88 */
    uint64_t tx_bytes;                 /*   96 */
    uint64_t rx_bytes;                 /*  104 */
    uint64_t relayed_packets;          /*  112 host: forwarded, client: sent via relay */
    uint64_t direct_packets;           /*  120 client: sent via P2P */
    uint64_t broadcast_fanout_packets; /*  128 */
    uint64_t dropped_packets;          /*  136 unknown VIP / invalid */
    uint32_t dll_version;              /*  144 (major<<16)|(minor<<8)|patch */
    uint32_t log_head;                 /*  148 total lines ever written; ring = log_head % 32 */
    uint16_t host_rtt_ms;              /*  152 client: RTT to host, 0xFFFF unknown */
    uint16_t game_port;                /*  154 local game port (62056) or 0 */
    uint16_t lobby_port;               /*  156 local lobby port (62900..) or 0 */
    uint16_t reserved1;                /*  158 */
    char     host_address[128];        /*  160 UTF-8, configured host address */
    char     log_path[520];            /*  288 UTF-8 */
    char     last_error_msg[256];      /*  808 UTF-8 */
    uint8_t  reserved2[24];            /* 1064 */
    ICV6PeerInfo peers[ICV6_MAX_PEERS];/* 1088 */
    char     log_lines[ICV6_LOG_LINES][ICV6_LOG_LINE_LEN]; /* 5184, UTF-8 ring */
} ICV6State;

#pragma pack(pop)

#ifdef __cplusplus
static_assert(sizeof(ICV6PeerInfo) == 128, "ICV6PeerInfo size");
static_assert(sizeof(ICV6State) == 10304, "ICV6State size");
#else
_Static_assert(sizeof(ICV6PeerInfo) == 128, "ICV6PeerInfo size");
_Static_assert(sizeof(ICV6State) == 10304, "ICV6State size");
#endif

#ifdef __cplusplus
}
#endif
