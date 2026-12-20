// Package ipc 实现与 hookdll64.dll 的契约：injciv6-config.json 读写 + 热重载事件 +
// 共享内存实时状态（字节布局与 inc/injciv6_ipc.h 严格一致）。
package ipc

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"

	"golang.org/x/sys/windows"
)

const (
	ConfigFileName       = "injbg3-config.json"
	LegacyConfigFileName = "injbg3-config.txt"
	LogFileName          = "injbg3-log.txt"
)

// Config injciv6-config.json（未知键由 DLL 忽略；GUI 读取时保留未识别字段）
type Config struct {
	Version             int    `json:"version"`
	Role                string `json:"role"`         // "host" | "client"
	Mode                string `json:"mode"`         // "auto" | "ipv6" | "ipv4" | "vlan_broadcast"
	HostAddress         string `json:"host_address"` // 客机：房主地址
	HostPort            int    `json:"host_port"`
	GamePort            int    `json:"game_port"`
	DiscoveryPortBase   int    `json:"discovery_port_base"`
	EnableP2P           bool   `json:"enable_p2p"`
	EnableEnginePatch   bool   `json:"enable_engine_patch"`
	VlanBroadcastFanout bool   `json:"vlan_broadcast_fanout"`
	MtuClamp1200        bool   `json:"mtu_clamp_1200"`
	LogLevel            string `json:"log_level"`
	ConfigSeq           uint32 `json:"config_seq"`

	extra map[string]json.RawMessage
}

// DefaultConfig 默认配置（博德之门3）
func DefaultConfig() *Config {
	return &Config{
		Version:             2,
		Role:                "client",
		Mode:                "auto",
		HostPort:            23243,
		GamePort:            23243,
		DiscoveryPortBase:   23253,
		EnableP2P:           true,
		EnableEnginePatch:   false,
		VlanBroadcastFanout: false,
		LogLevel:            "info",
	}
}

var knownKeys = map[string]bool{
	"version": true, "role": true, "mode": true, "host_address": true, "host_port": true,
	"game_port": true, "discovery_port_base": true, "enable_p2p": true, "enable_engine_patch": true,
	"vlan_broadcast_fanout": true, "mtu_clamp_1200": true, "log_level": true, "config_seq": true,
}

// ConfigPath 游戏目录下的配置文件路径
func ConfigPath(gameDir string) string { return filepath.Join(gameDir, ConfigFileName) }

// LogPath 游戏目录下的日志路径
func LogPath(gameDir string) string { return filepath.Join(gameDir, LogFileName) }

// ReadConfig 读取配置；JSON 不存在时尝试旧版 txt（仅取地址）
func ReadConfig(gameDir string) (*Config, error) {
	cfg := DefaultConfig()
	data, err := os.ReadFile(ConfigPath(gameDir))
	if err == nil {
		data = trimBOM(data)
		if err := json.Unmarshal(data, cfg); err != nil {
			return DefaultConfig(), fmt.Errorf("配置文件格式错误：%v", err)
		}
		raw := map[string]json.RawMessage{}
		if json.Unmarshal(data, &raw) == nil {
			for k, v := range raw {
				if !knownKeys[k] {
					if cfg.extra == nil {
						cfg.extra = map[string]json.RawMessage{}
					}
					cfg.extra[k] = v
				}
			}
		}
		return cfg, nil
	}
	if !errors.Is(err, os.ErrNotExist) {
		return cfg, err
	}
	legacy, lerr := os.ReadFile(filepath.Join(gameDir, LegacyConfigFileName))
	if lerr != nil {
		return cfg, os.ErrNotExist
	}
	addr := strings.TrimSpace(string(trimBOM(legacy)))
	switch addr {
	case "255.255.255.255":
		cfg.Role, cfg.Mode = "client", "vlan_broadcast"
		cfg.VlanBroadcastFanout = true
	case "::", "::0", "0.0.0.0", "":
		cfg.Role = "host"
	default:
		cfg.Role, cfg.HostAddress = "client", addr
	}
	return cfg, nil
}

func trimBOM(b []byte) []byte {
	if len(b) >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF {
		return b[3:]
	}
	return b
}

// MarshalJSON 输出时合并未知字段（如测试用 debug_* 键）
func (c *Config) MarshalJSON() ([]byte, error) {
	type plain Config
	base, err := json.Marshal((*plain)(c))
	if err != nil || len(c.extra) == 0 {
		return base, err
	}
	m := map[string]json.RawMessage{}
	if err := json.Unmarshal(base, &m); err != nil {
		return nil, err
	}
	for k, v := range c.extra {
		if _, ok := m[k]; !ok {
			m[k] = v
		}
	}
	return json.Marshal(m)
}

// WriteConfig 原子写入配置（临时文件 + MoveFileEx 替换），config_seq 自动递增。
func WriteConfig(gameDir string, cfg *Config) error {
	if gameDir == "" {
		return errors.New("未找到游戏目录")
	}
	if old, err := ReadConfig(gameDir); err == nil && old.ConfigSeq >= cfg.ConfigSeq {
		cfg.ConfigSeq = old.ConfigSeq + 1
	} else if cfg.ConfigSeq == 0 {
		cfg.ConfigSeq = 1
	}
	cfg.Version = 2
	data, err := json.MarshalIndent(cfg, "", "  ")
	if err != nil {
		return err
	}
	data = append(data, '\r', '\n')
	path := ConfigPath(gameDir)
	tmp := path + ".tmp"
	if err := os.WriteFile(tmp, data, 0644); err != nil {
		return wrapWriteErr(err)
	}
	from, _ := windows.UTF16PtrFromString(tmp)
	to, _ := windows.UTF16PtrFromString(path)
	if err := windows.MoveFileEx(from, to, windows.MOVEFILE_REPLACE_EXISTING|windows.MOVEFILE_WRITE_THROUGH); err != nil {
		_ = os.Remove(tmp)
		return wrapWriteErr(err)
	}
	return nil
}

func wrapWriteErr(err error) error {
	if errors.Is(err, os.ErrPermission) || errors.Is(err, windows.ERROR_ACCESS_DENIED) {
		return fmt.Errorf("没有权限写入游戏目录的配置文件，请以管理员身份运行助手（%v）", err)
	}
	return fmt.Errorf("写入配置文件失败：%v", err)
}

// SignalReload 通知 DLL 立即热重载配置（DLL 也会每 500ms 检查文件修改时间兜底）
func SignalReload(pid uint32) error {
	name, _ := windows.UTF16PtrFromString(fmt.Sprintf(`Local\InjBg3Reload_%d`, pid))
	h, err := windows.OpenEvent(windows.EVENT_MODIFY_STATE, false, name)
	if err != nil {
		return err
	}
	defer windows.CloseHandle(h)
	return windows.SetEvent(h)
}
