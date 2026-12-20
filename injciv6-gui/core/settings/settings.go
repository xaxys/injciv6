// Package settings 保存助手自身的偏好（%APPDATA%\injciv6\gui-settings.json）
package settings

import (
	"encoding/json"
	"os"
	"path/filepath"
	"sync"
)

// Settings GUI 偏好
type Settings struct {
	LastPage          int      `json:"last_page"`
	ClientHostInput   string   `json:"client_host_input"`
	ClientVLANSearch  bool     `json:"client_vlan_search"`
	EnableP2P         bool     `json:"enable_p2p"`
	EnableEnginePatch bool     `json:"enable_engine_patch"`
	AutoInject        bool     `json:"auto_inject"`
	AutoInjectRole    string   `json:"auto_inject_role"` // host / client
	CustomProcesses   []string `json:"custom_processes"`
	MtuClamp1200      bool     `json:"mtu_clamp_1200"`
	LogLevel          string   `json:"log_level"`
	RecentHosts       []string `json:"recent_hosts"`
}

var (
	mu      sync.Mutex
	current = defaults()
)

func defaults() Settings {
	return Settings{EnableP2P: true, EnableEnginePatch: true, LogLevel: "info", AutoInjectRole: "host"}
}

func path() string {
	dir, err := os.UserConfigDir()
	if err != nil {
		dir = os.TempDir()
	}
	return filepath.Join(dir, "injciv6", "gui-settings.json")
}

// Load 读取设置（失败用默认值）
func Load() {
	mu.Lock()
	defer mu.Unlock()
	data, err := os.ReadFile(path())
	if err != nil {
		return
	}
	s := defaults()
	if json.Unmarshal(data, &s) == nil {
		current = s
	}
}

// Get 拷贝当前设置
func Get() Settings {
	mu.Lock()
	defer mu.Unlock()
	s := current
	s.CustomProcesses = append([]string(nil), current.CustomProcesses...)
	s.RecentHosts = append([]string(nil), current.RecentHosts...)
	return s
}

// Update 修改并保存
func Update(fn func(s *Settings)) {
	mu.Lock()
	fn(&current)
	s := current
	mu.Unlock()
	data, err := json.MarshalIndent(&s, "", "  ")
	if err != nil {
		return
	}
	p := path()
	_ = os.MkdirAll(filepath.Dir(p), 0755)
	tmp := p + ".tmp"
	if os.WriteFile(tmp, data, 0644) == nil {
		_ = os.Rename(tmp, p)
	}
}

// AddRecentHost 记录最近使用的房主地址（最多 8 条）
func AddRecentHost(h string) {
	if h == "" {
		return
	}
	Update(func(s *Settings) {
		out := []string{h}
		for _, x := range s.RecentHosts {
			if x != h && len(out) < 8 {
				out = append(out, x)
			}
		}
		s.RecentHosts = out
	})
}
