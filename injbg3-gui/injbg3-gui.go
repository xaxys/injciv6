package main

import (
	"flag"
	"fmt"
	"os"
	"runtime/debug"
	"time"

	"injbg3-gui/core/winx"
	"injbg3-gui/ui"

	"github.com/lxn/walk"
	"golang.org/x/sys/windows"
)

func dbg(format string, args ...interface{}) {
	if os.Getenv("INJBG3_GUI_DEBUG") != "" {
		fmt.Fprintf(os.Stderr, format+"\n", args...)
	}
}

func main() {
	page := flag.Int("page", -1, "启动时显示的页面 0=房主 1=客机 2=状态 3=工具 4=关于")
	restarted := flag.Bool("restarted", false, "内部使用：提权重启")
	flag.Parse()

	defer func() {
		if r := recover(); r != nil {
			msg := fmt.Sprintf("助手遇到意外错误，即将退出：\n\n%v\n\n%s", r, debug.Stack())
			fmt.Fprintln(os.Stderr, msg)
			walk.MsgBox(nil, "injbg3-gui 崩溃", msg, walk.MsgBoxIconError)
			os.Exit(1)
		}
	}()

	// 单实例：避免两个助手同时占用测通端口/重复注入（设置 INJBG3_GUI_MULTI=1 可跳过，供测试/多开使用）
	var mutex windows.Handle
	if os.Getenv("INJBG3_GUI_MULTI") == "" && os.Getenv("INJCIV6_GUI_MULTI") == "" {
		name, _ := windows.UTF16PtrFromString(`Local\injbg3-gui-single-instance`)
		for i := 0; ; i++ {
			h, err := windows.CreateMutex(nil, true, name)
			dbg("mutex h=%v err=%v", h, err)
			if err == nil {
				mutex = h
				break
			}
			if h != 0 {
				windows.CloseHandle(h)
			}
			if err == windows.ERROR_ALREADY_EXISTS && *restarted && i < 30 {
				time.Sleep(200 * time.Millisecond) // 等待旧实例退出
				continue
			}
			if err == windows.ERROR_ALREADY_EXISTS {
				walk.MsgBox(nil, "博德之门3联机助手", "助手已经在运行了，请在任务栏中找到它。", walk.MsgBoxIconInformation)
				return
			}
			break
		}
	}
	defer func() {
		if mutex != 0 {
			windows.ReleaseMutex(mutex)
			windows.CloseHandle(mutex)
		}
	}()

	if winx.IsAdmin() {
		winx.EnableSeDebug()
	}
	dbg("starting ui")
	if err := ui.Run(*page); err != nil {
		dbg("ui.Run error: %v", err)
		walk.MsgBox(nil, "启动失败", "界面创建失败："+err.Error(), walk.MsgBoxIconError)
		os.Exit(1)
	}
}
