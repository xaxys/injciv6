package netx

import (
	"errors"
	"fmt"
	"net/netip"
	"strings"
)

// 分享码格式：ICV6-XXXX-XXXX-...（Crockford Base32，不区分大小写，自动忽略 I/L/O 等易混字符）
// 载荷：ver(1)=1 | family(1)=4/6 | addr(4/16) | crc8(1)

const crockford = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"

const shareCodeVersion = 1

// EncodeShareCode 将房主 IP 编码为分享码
func EncodeShareCode(ap netip.Addr) (string, error) {
	if !ap.IsValid() {
		return "", errors.New("地址无效")
	}
	ap = ap.WithZone("")
	var payload []byte
	if ap.Is4() || ap.Is4In6() {
		a := ap.Unmap().As4()
		payload = append([]byte{shareCodeVersion, 4}, a[:]...)
	} else {
		a := ap.As16()
		payload = append([]byte{shareCodeVersion, 6}, a[:]...)
	}
	payload = append(payload, crc8(payload))
	enc := base32Encode(payload)
	var sb strings.Builder
	sb.WriteString("IBG3")
	for i := 0; i < len(enc); i += 4 {
		end := i + 4
		if end > len(enc) {
			end = len(enc)
		}
		sb.WriteByte('-')
		sb.WriteString(enc[i:end])
	}
	return sb.String(), nil
}

// DecodeShareCode 解析分享码
func DecodeShareCode(code string) (netip.Addr, error) {
	s := strings.ToUpper(strings.TrimSpace(code))
	switch {
	case strings.HasPrefix(s, "IBG3-"):
		s = s[5:]
	case strings.HasPrefix(s, "ICV6-"):
		s = s[5:]
	default:
		return netip.Addr{}, errors.New("不是有效的分享码（应以 IBG3- 开头）")
	}
	s = strings.ReplaceAll(s, "-", "")
	s = strings.NewReplacer("O", "0", "I", "1", "L", "1", "U", "V").Replace(s)
	data, err := base32Decode(s)
	if err != nil {
		return netip.Addr{}, fmt.Errorf("分享码有误：%v", err)
	}
	if len(data) < 3 {
		return netip.Addr{}, errors.New("分享码太短，可能没有复制完整")
	}
	if data[0] != shareCodeVersion {
		return netip.Addr{}, errors.New("分享码版本不兼容，请让房主升级/降级到同一版本联机助手")
	}
	var need int
	switch data[1] {
	case 4:
		need = 2 + 4 + 1
	case 6:
		need = 2 + 16 + 1
	default:
		return netip.Addr{}, errors.New("分享码内容损坏")
	}
	if len(data) < need {
		return netip.Addr{}, errors.New("分享码不完整，请重新复制")
	}
	data = data[:need]
	if crc8(data[:need-1]) != data[need-1] {
		return netip.Addr{}, errors.New("分享码校验失败，可能抄错了某个字符，请直接复制粘贴")
	}
	if data[1] == 4 {
		var a [4]byte
		copy(a[:], data[2:6])
		return netip.AddrFrom4(a), nil
	}
	var a [16]byte
	copy(a[:], data[2:18])
	return netip.AddrFrom16(a), nil
}

func base32Encode(data []byte) string {
	var sb strings.Builder
	var buf uint32
	bits := 0
	for _, b := range data {
		buf = buf<<8 | uint32(b)
		bits += 8
		for bits >= 5 {
			bits -= 5
			sb.WriteByte(crockford[(buf>>uint(bits))&0x1F])
		}
	}
	if bits > 0 {
		sb.WriteByte(crockford[(buf<<uint(5-bits))&0x1F])
	}
	return sb.String()
}

func base32Decode(s string) ([]byte, error) {
	var out []byte
	var buf uint32
	bits := 0
	for _, c := range s {
		idx := strings.IndexRune(crockford, c)
		if idx < 0 {
			return nil, fmt.Errorf("包含非法字符 %q", c)
		}
		buf = buf<<5 | uint32(idx)
		bits += 5
		if bits >= 8 {
			bits -= 8
			out = append(out, byte(buf>>uint(bits)))
		}
	}
	return out, nil
}

// crc8 (poly 0x07)
func crc8(data []byte) byte {
	var crc byte
	for _, b := range data {
		crc ^= b
		for i := 0; i < 8; i++ {
			if crc&0x80 != 0 {
				crc = crc<<1 ^ 0x07
			} else {
				crc <<= 1
			}
		}
	}
	return crc
}

// InviteText 生成一段可直接发给朋友的邀请文字
func InviteText(addr string, code string) string {
	var sb strings.Builder
	sb.WriteString("【博德之门3联机邀请】\r\n")
	sb.WriteString("房主地址：" + addr + "\r\n")
	if code != "" {
		sb.WriteString("分享码：" + code + "\r\n")
	}
	sb.WriteString("加入方法：打开 injbg3-gui →「客户端」→ 粘贴本段文字 → 测试连接 → 注入 → 游戏里多人局域网刷新即可看到房间。")
	return sb.String()
}
