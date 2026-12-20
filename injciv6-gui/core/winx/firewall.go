package winx

import (
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"time"
)

// FirewallRuleName 规则名（ASCII，避免命令行编码问题）
const FirewallRuleName = "injciv6 Civ6 LAN UDP"

// FirewallRuleNameProgram 针对游戏程序的规则名
const FirewallRuleNameProgram = "injciv6 Civ6 Game"

func hiddenCmd(name string, args ...string) *exec.Cmd {
	cmd := exec.Command(name, args...)
	cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true, CreationFlags: 0x08000000} // CREATE_NO_WINDOW
	return cmd
}

func ruleExists(name string) bool {
	cmd := hiddenCmd("netsh", "advfirewall", "firewall", "show", "rule", "name="+name)
	return cmd.Run() == nil
}

// FirewallRuleExists 检查放行规则是否存在（无需管理员）
func FirewallRuleExists() bool {
	return ruleExists(FirewallRuleName) || ruleExists(FirewallRuleNameProgram)
}

func runElevatedBatch(lines []string, cancelMsg string) error {
	// 写一个临时批处理避免引号嵌套问题，并以管理员运行
	tmp := filepath.Join(os.TempDir(), "injciv6-firewall.cmd")
	content := "@echo off\r\nchcp 65001 >nul\r\n" + strings.Join(lines, "\r\n") + "\r\n"
	if err := os.WriteFile(tmp, []byte(content), 0644); err != nil {
		return err
	}
	defer os.Remove(tmp)
	if _, err := ShellRun("runas", "cmd.exe", `/c "`+tmp+`"`, false, 30*time.Second); err != nil {
		if ErrCancelled(err) {
			return fmt.Errorf("%s", cancelMsg)
		}
		return err
	}
	return nil
}

// AddFirewallRules 添加入站放行规则：UDP 62056、62900-62999（IPv4+IPv6，所有网络类型），
// 若提供 gameExe 则额外放行游戏程序。非管理员时自动弹出 UAC。
func AddFirewallRules(gameExe string) error {
	if IsAdmin() {
		_ = hiddenCmd("netsh", "advfirewall", "firewall", "delete", "rule", "name="+FirewallRuleName).Run()
		if out, err := hiddenCmd("netsh", "advfirewall", "firewall", "add", "rule",
			"name="+FirewallRuleName, "dir=in", "action=allow", "protocol=UDP",
			"localport=62056,62900-62999", "profile=any", "edge=yes").CombinedOutput(); err != nil {
			return fmt.Errorf("netsh 执行失败：%v %s", err, strings.TrimSpace(string(out)))
		}
		if gameExe != "" {
			_ = hiddenCmd("netsh", "advfirewall", "firewall", "delete", "rule", "name="+FirewallRuleNameProgram).Run()
			if out, err := hiddenCmd("netsh", "advfirewall", "firewall", "add", "rule",
				"name="+FirewallRuleNameProgram, "dir=in", "action=allow",
				"program="+gameExe, "profile=any", "edge=yes").CombinedOutput(); err != nil {
				return fmt.Errorf("netsh 放行游戏程序失败：%v %s", err, strings.TrimSpace(string(out)))
			}
		}
	} else {
		lines := []string{
			fmt.Sprintf(`netsh advfirewall firewall delete rule name="%s" >nul 2>&1`, FirewallRuleName),
			fmt.Sprintf(`netsh advfirewall firewall add rule name="%s" dir=in action=allow protocol=UDP localport=62056,62900-62999 profile=any edge=yes`, FirewallRuleName),
		}
		if gameExe != "" {
			lines = append(lines,
				fmt.Sprintf(`netsh advfirewall firewall delete rule name="%s" >nul 2>&1`, FirewallRuleNameProgram),
				fmt.Sprintf(`netsh advfirewall firewall add rule name="%s" dir=in action=allow program="%s" profile=any edge=yes`, FirewallRuleNameProgram, gameExe),
			)
		}
		if err := runElevatedBatch(lines, "已取消，未添加防火墙规则"); err != nil {
			return err
		}
	}
	for i := 0; i < 10; i++ {
		if ruleExists(FirewallRuleName) {
			return nil
		}
		time.Sleep(200 * time.Millisecond)
	}
	return fmt.Errorf("规则添加后未检测到，可能被安全软件阻止")
}

// RemoveFirewallRules 移除 injciv6 添加的入站放行规则。非管理员时自动弹出 UAC。
func RemoveFirewallRules() error {
	if IsAdmin() {
		_ = hiddenCmd("netsh", "advfirewall", "firewall", "delete", "rule", "name="+FirewallRuleName).Run()
		_ = hiddenCmd("netsh", "advfirewall", "firewall", "delete", "rule", "name="+FirewallRuleNameProgram).Run()
	} else {
		lines := []string{
			fmt.Sprintf(`netsh advfirewall firewall delete rule name="%s" >nul 2>&1`, FirewallRuleName),
			fmt.Sprintf(`netsh advfirewall firewall delete rule name="%s" >nul 2>&1`, FirewallRuleNameProgram),
			`exit /b 0`,
		}
		if err := runElevatedBatch(lines, "已取消，未恢复防火墙规则"); err != nil {
			return err
		}
	}
	for i := 0; i < 10; i++ {
		if !FirewallRuleExists() {
			return nil
		}
		time.Sleep(200 * time.Millisecond)
	}
	return fmt.Errorf("规则未能移除，可能被安全软件阻止")
}
