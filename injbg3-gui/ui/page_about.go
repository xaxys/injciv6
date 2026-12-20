package ui

import (
	"injbg3-gui/core/winx"

	"github.com/lxn/walk"
	. "github.com/lxn/walk/declarative"
)

// AboutPage 关于页（还原原版极简风格）
type AboutPage struct {
	app  *App
	root *walk.Composite
}

func newAboutPage(app *App) (*AboutPage, Widget, func()) {
	p := &AboutPage{app: app}
	decl := Composite{
		AssignTo: &p.root,
		Layout:   VBox{MarginsZero: true, Spacing: 8, Alignment: AlignHNearVNear},
		Children: []Widget{
			Composite{
				Layout: HBox{MarginsZero: true},
				Children: []Widget{
					Label{Text: "injbg3-gui", Font: fontBig()},
					HSpacer{},
					Label{Text: "作者: xaxys", Font: fontNormal()},
				},
			},
			VSeparator{},
			Composite{
				Layout: VBox{MarginsZero: true, Spacing: 4},
				Children: []Widget{
					Label{Text: "版本: v" + Version + " (" + BuildTags + ")", Font: fontNormal()},
					Label{Text: "编译时间: " + BuildTime, Font: fontNormal()},
					Label{Text: "Commit: " + GitCommit, Font: fontNormal()},
					Label{Text: "Go 版本: " + GoVersion, Font: fontNormal()},
					LinkLabel{
						Text: `GitHub: <a href="https://github.com/xaxys/injciv6/tree/injbg3">github.com/xaxys/injciv6 (injbg3)</a>`,
						Font: fontNormal(),
						OnLinkActivated: func(link *walk.LinkLabelLink) {
							_ = winx.OpenPath(link.URL())
						},
					},
				},
			},
			VSeparator{},
			Label{
				Text:      "博德之门3 IPv6/IPv4/虚拟局域网联机，支持房主中继+P2P直连；杀软误报请加信任。",
				TextColor: ColorSubText,
				Font:      fontNormal(),
			},
			VSpacer{},
			HSpacer{},
		},
	}
	return p, decl, func() {}
}

// Root 根容器
func (p *AboutPage) Root() *walk.Composite { return p.root }

// OnShow 显示时
func (p *AboutPage) OnShow() {}

// OnState 状态刷新
func (p *AboutPage) OnState(*GameState) {}
