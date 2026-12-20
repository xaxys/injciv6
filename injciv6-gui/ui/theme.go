package ui

import (
	"github.com/lxn/walk"
	. "github.com/lxn/walk/declarative"
)

// 统一主题（原生紧凑风格）
const FontFamily = "Microsoft YaHei UI"

var (
	ColorGreen   = walk.RGB(0x28, 0x8F, 0x28)
	ColorOrange  = walk.RGB(0xD9, 0x6B, 0x10)
	ColorRed     = walk.RGB(0xD9, 0x20, 0x20)
	ColorBlue    = walk.RGB(0x1F, 0x6F, 0xD1)
	ColorGray    = walk.RGB(0x6C, 0x6C, 0x6C)
	ColorText    = walk.RGB(0x1E, 0x1E, 0x1E)
	ColorSubText = walk.RGB(0x5A, 0x5A, 0x5A)
	ColorWhite   = walk.RGB(0xFF, 0xFF, 0xFF)
	ColorBg      = walk.RGB(0xF0, 0xF0, 0xF0)
)

// Level 状态级别
type Level int

const (
	LvUnknown Level = iota
	LvOK
	LvWarn
	LvBad
	LvBusy
)

func levelColor(l Level) walk.Color {
	switch l {
	case LvOK:
		return ColorGreen
	case LvWarn:
		return ColorOrange
	case LvBad:
		return ColorRed
	case LvBusy:
		return ColorBlue
	}
	return ColorGray
}

func fontNormal() Font { return Font{Family: FontFamily, PointSize: 9} }
func fontBold() Font   { return Font{Family: FontFamily, PointSize: 9, Bold: true} }
func fontSmall() Font  { return Font{Family: FontFamily, PointSize: 8} }
func fontBig() Font    { return Font{Family: FontFamily, PointSize: 10, Bold: true} }

// StatusField 原版风格「标签: 彩色加粗状态」
type StatusField struct {
	val *walk.Label
}

// Widget 声明（不含前缀后缀空白）
func (f *StatusField) Widget(prefix, initial string) Widget {
	return Composite{
		Layout:    HBox{MarginsZero: true, Spacing: 2},
		Alignment: AlignHNearVCenter,
		Children: []Widget{
			Label{Text: prefix, Font: fontNormal(), TextColor: ColorText},
			Label{AssignTo: &f.val, Text: initial, Font: fontBold(), TextColor: ColorGray},
		},
	}
}

// Set 更新文本和颜色
func (f *StatusField) Set(lv Level, text string) {
	if f.val == nil {
		return
	}
	f.val.SetTextColor(levelColor(lv))
	if f.val.Text() != text {
		f.val.SetText(text)
	}
	f.val.Invalidate()
}

// SetTip 更新提示
func (f *StatusField) SetTip(tip string) {
	if f.val != nil {
		f.val.SetToolTipText(tip)
	}
}

// InfoBar 底部单行提示条（严格单行 + 限高，防止任何长文本/堆栈撑爆窗口）
type InfoBar struct {
	label *walk.Label
}

// Widget 声明
func (b *InfoBar) Widget() Widget {
	return Label{
		AssignTo:     &b.label,
		Text:         "　",
		MinSize:      Size{Height: 18},
		MaxSize:      Size{Height: 20},
		EllipsisMode: EllipsisEnd,
		Font:         fontNormal(),
		TextColor:    ColorSubText,
	}
}

// Info 普通提示
func (b *InfoBar) Info(msg string) { b.set(ColorSubText, msg) }

// OK 成功提示
func (b *InfoBar) OK(msg string) { b.set(ColorGreen, msg) }

// Warn 警告
func (b *InfoBar) Warn(msg string) { b.set(ColorOrange, msg) }

// Error 错误
func (b *InfoBar) Error(msg string) { b.set(ColorRed, msg) }

// singleLine 将任意错误信息清洗为干净单行（绝不泄露 walk/Go 堆栈，绝不撑高窗口）
func singleLine(msg string) string {
	s := msg
	if i := indexString(s, "\nStack:"); i >= 0 {
		s = s[:i]
	}
	if i := indexString(s, "\r\nStack:"); i >= 0 {
		s = s[:i]
	}
	out := make([]rune, 0, len(s))
	for _, r := range s {
		if r == '\r' || r == '\n' {
			if len(out) > 0 {
				break
			}
			continue
		}
		out = append(out, r)
	}
	if len(out) == 0 {
		return "　"
	}
	if len(out) > 80 {
		return string(out[:79]) + "…"
	}
	return string(out)
}

func indexString(s, sub string) int {
	for i := 0; i+len(sub) <= len(s); i++ {
		if s[i:i+len(sub)] == sub {
			return i
		}
	}
	return -1
}

func (b *InfoBar) set(c walk.Color, msg string) {
	if b.label == nil {
		return
	}
	clean := singleLine(msg)
	b.label.SetTextColor(c)
	b.label.SetText(clean)
	b.label.SetToolTipText(clean)
	b.label.Invalidate()
}
