#!/usr/bin/env python3
"""Generate LVGL v9.2.2 CJK bitmap fonts (4bpp, fmt_txt) for A7-PenOS.

Reads HarmonyOS_Sans_SC_Regular.ttf and generates:
  - src/fonts/font_cn_14.c (const lv_font_t a7_font_cn_14, fallback lv_font_montserrat_14)
  - src/fonts/font_cn_18.c (const lv_font_t a7_font_cn_18, fallback lv_font_montserrat_18)

Each generated font uses:
  - Cmap 0: LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY for printable ASCII 0x20..0x7E
  - Cmap 1+: LV_FONT_FMT_TXT_CMAP_SPARSE_TINY for symbols, punctuation, and CJK
  - Fallback to Montserrat (14/18) so LV_SYMBOL_* icons render automatically.
"""

from __future__ import annotations

import argparse
import bisect
import math
import os
import struct
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Sequence, Set, Tuple

from PIL import Image, ImageDraw, ImageFont


SYMBOLS_AND_PUNCT = (
    "°·—…×✓✕←→↑↓•"
    "，。：；？！（）【】"
    "、℃《》“”‘’～"
    # IPA phonetic symbols (for offline dict & vocab cards) + core math symbols
    "ˈˌːæəɪʊɒʌɜɔʃʒθðŋɡɚɝ"
    "∀∃∇∉∓∗⊂⊃⊆⊇✖"
)

# Full A7-PenOS UI lexicon (status bar, home cards, SysMon, Wi-Fi, Quick Controls,
# System / Dual-Boot switch, power menu, dialogs, plus high-frequency SSID/app chars).
UI_LEXICON = (
    "系统监控快捷控制切换原厂槽试用重启关机确认锁定正常网络无线热点扫描刷新连接断开"
    "密码显示隐藏取消返回亮度音量息屏超时永不电量充电电压温度内存可用已用交换状态进程"
    "在线离线应用启动失败成功请稍候正在搜索输入确定操作是否桌面警告提示双调试地址主机"
    "端口版本硬件信息秒分时无已连未连信号加密开放满电中低强弱开关闭自动保存退出强制"
    "回退本地外部程序"
    # High-frequency Simplified Chinese (Pinyin A-Z) for Wi-Fi SSIDs, app names & OS UI
    "零一二三四五六七八九十百千万亿年月日星期周上午下午今天明天昨天"
    "我你他她们的了在是有和与或这那个人们大小上下左右前后内外高低快慢新旧好坏多少长短轻重"
    "手机电脑平板电视客厅卧室书房厨房阳台办公公司学校宿舍教室实验室家酒店咖啡厅广场中心大厦"
    "华为小米苹果荣耀红米联想戴尔三星索尼微软谷歌百度腾讯阿里网易京东美团抖音微信支付宝淘宝"
    "词典笔扫描翻译阅读学习英语语文数学物理化学历史地理生物音乐视频图片相册文件管理终端设置"
    "工具测试游戏浏览器日历时钟天气计算器备忘录录音记事本主题语言字体颜色深浅屏幕旋转触控按"
    "键背光休眠省电性能模式静音震动通知蓝牙存储空间数据更新下载上传安装卸载删除编辑复制粘贴"
    "全选清空重命名详情关于帮助反馈网速延迟流量路由名称安全协议频段信道忘记手动添加静态代理"
    "域名服务验证错误重试列表局域互访问受当前默认备份恢复出厂分区引导内核驱动日志串口命令行"
    "脚本运行停止暂停继续完成进度百分比毫伏摄氏兆字节千赫兹核心负载频率剩余总计占用缓存磁盘"
    "挂载根目录用户组密钥证书防火墙未已待按点击长滑动拖拽选择排序过滤查找替换展开收起首页菜"
    "单栏弹窗卡片图标文字标题副内容页码第共条项个次台张首篇部款版号型码率值量度级档位源目"
    "标路径类型权限只读写执行异常未知空闲忙碌等待就绪准备完毕开始结束通过拒绝允许禁止启用禁"
    "用激活注销登录注册账号户名昵称头像声音画面画质清晰流畅极速标准高清哔哩站播弹幕番剧键"
)

# Synthesized geometric glyphs for symbols absent from HarmonyOS_Sans_SC_Regular.ttf
SYNTHESIZED_CODEPOINTS = {0x2713, 0x2715}


@dataclass
class GlyphRecord:
    codepoint: int
    bitmap_index: int
    adv_w: int  # 8.4 fixed point (real_px * 16)
    box_w: int
    box_h: int
    ofs_x: int
    ofs_y: int
    packed: bytes


@dataclass
class CmapRecord:
    range_start: int
    range_length: int
    glyph_id_start: int
    cmap_type: str
    unicode_list: List[int]  # relative offsets for SPARSE_TINY


def read_ttf_cmap(ttf_path: Path) -> Set[int]:
    """Parse TrueType/OpenType 'cmap' table (format 4 & 12) to list supported codepoints."""
    data = ttf_path.read_bytes()
    if len(data) < 12:
        raise ValueError(f"Invalid TTF file: {ttf_path}")
    num_tables = struct.unpack(">H", data[4:6])[0]
    cmap_off = None
    for i in range(num_tables):
        tag, _csum, off, _length = struct.unpack(">4sIII", data[12 + i * 16 : 28 + i * 16])
        if tag == b"cmap":
            cmap_off = off
            break
    if cmap_off is None:
        raise ValueError(f"No cmap table in {ttf_path}")

    cps: Set[int] = set()
    num_sub = struct.unpack(">H", data[cmap_off + 2 : cmap_off + 4])[0]
    for i in range(num_sub):
        _pid, _eid, sub_off = struct.unpack(
            ">HHI", data[cmap_off + 4 + i * 8 : cmap_off + 12 + i * 8]
        )
        st = cmap_off + sub_off
        fmt = struct.unpack(">H", data[st : st + 2])[0]
        if fmt == 4:
            seg_cnt = struct.unpack(">H", data[st + 6 : st + 8])[0] // 2
            end_codes = struct.unpack(f">{seg_cnt}H", data[st + 14 : st + 14 + 2 * seg_cnt])
            start_codes = struct.unpack(
                f">{seg_cnt}H", data[st + 16 + 2 * seg_cnt : st + 16 + 4 * seg_cnt]
            )
            id_deltas = struct.unpack(
                f">{seg_cnt}h", data[st + 16 + 4 * seg_cnt : st + 16 + 6 * seg_cnt]
            )
            id_range_offs = struct.unpack(
                f">{seg_cnt}H", data[st + 16 + 6 * seg_cnt : st + 16 + 8 * seg_cnt]
            )
            for idx, (s, e, d, r) in enumerate(
                zip(start_codes, end_codes, id_deltas, id_range_offs)
            ):
                if s == 0xFFFF:
                    continue
                if r == 0:
                    for c in range(s, e + 1):
                        if ((c + d) & 0xFFFF) != 0:
                            cps.add(c)
                else:
                    base_pos = st + 16 + 6 * seg_cnt + 2 * idx + r
                    for c in range(s, e + 1):
                        gid = struct.unpack(
                            ">H", data[base_pos + 2 * (c - s) : base_pos + 2 * (c - s) + 2]
                        )[0]
                        if gid != 0:
                            cps.add(c)
        elif fmt == 12:
            n_groups = struct.unpack(">I", data[st + 12 : st + 16])[0]
            for g in range(n_groups):
                s, e, _gid = struct.unpack(
                    ">III", data[st + 16 + g * 12 : st + 28 + g * 12]
                )
                for c in range(s, min(e, 0xFFFF) + 1):
                    cps.add(c)
    return cps


def build_charset(
    ttf_cps: Set[int],
    gb2312_hi_end: int = 0xBC,
    repo_root: Path | None = None,
    fallback_cps: Set[int] | None = None,
    exclude_names: Set[str] | None = None,
) -> List[int]:
    """Build sorted, deduplicated list of Unicode codepoints to include."""
    chars: Set[int] = set()
    avail_cps = ttf_cps | (fallback_cps or set())

    # 1. Printable ASCII 0x20..0x7E
    for cp in range(0x20, 0x7F):
        chars.add(cp)

    # 2. Symbols and Chinese punctuation
    for ch in SYMBOLS_AND_PUNCT:
        cp = ord(ch)
        if cp in avail_cps or cp in SYNTHESIZED_CODEPOINTS:
            chars.add(cp)

    # 3. A7-PenOS UI lexicon + high-frequency Simplified Chinese
    for ch in UI_LEXICON:
        cp = ord(ch)
        if cp in avail_cps:
            chars.add(cp)

    # 3b. Auto-scan all C/H source files in src/, tools/, apps/, and include/ so zero UI glyphs are ever missing
    if repo_root is not None:
        for sub in ("src", "tools", "apps", "include"):
            base = repo_root / sub
            if not base.is_dir():
                continue
            for p in base.rglob("*"):
                if p.suffix not in (".c", ".h", ".cpp", ".json") or "fonts" in p.parts:
                    continue
                if exclude_names and p.name in exclude_names:
                    continue
                try:
                    txt = p.read_text(encoding="utf-8", errors="ignore")
                except OSError:
                    continue
                for ch in txt:
                    cp = ord(ch)
                    if cp > 0x7E and (cp in avail_cps or cp in SYNTHESIZED_CODEPOINTS):
                        chars.add(cp)

    # 4. GB2312 Level-1 rows 0xB0..gb2312_hi_end
    for hi in range(0xB0, gb2312_hi_end + 1):
        for lo in range(0xA1, 0xFF):
            try:
                ch = bytes([hi, lo]).decode("gb2312")
            except UnicodeDecodeError:
                continue
            cp = ord(ch)
            if cp in ttf_cps:
                chars.add(cp)

    return sorted(chars)


def synthesize_symbol_bitmap(cp: int, size_px: int) -> Tuple[List[List[int]], int, int, float]:
    """Render crisp 8x-supersampled geometric bitmap for ✓ (U+2713) or ✕ (U+2715).

    Returns (grid_4bit, ofs_x, ofs_y, adv_px) where ofs_y is relative to baseline
    (positive = above baseline).
    """
    ss = 8
    box = max(8, round(size_px * 0.78))
    w_hi = box * ss
    h_hi = box * ss
    img = Image.new("L", (w_hi, h_hi), 0)
    draw = ImageDraw.Draw(img)
    stroke = max(ss, round(size_px * 0.115 * ss))

    if cp == 0x2713:  # Checkmark ✓
        p0 = (round(w_hi * 0.12), round(h_hi * 0.56))
        p1 = (round(w_hi * 0.40), round(h_hi * 0.84))
        p2 = (round(w_hi * 0.88), round(h_hi * 0.18))
        draw.line([p0, p1, p2], fill=255, width=stroke, joint="curve")
        # Round caps for clean joints
        r = stroke // 2
        for px, py in (p0, p1, p2):
            draw.ellipse((px - r, py - r, px + r, py + r), fill=255)
    elif cp == 0x2715:  # Cross ✕
        m = round(w_hi * 0.16)
        p0, p1 = (m, m), (w_hi - 1 - m, h_hi - 1 - m)
        p2, p3 = (w_hi - 1 - m, m), (m, h_hi - 1 - m)
        draw.line([p0, p1], fill=255, width=stroke)
        draw.line([p2, p3], fill=255, width=stroke)
        r = stroke // 2
        for px, py in (p0, p1, p2, p3):
            draw.ellipse((px - r, py - r, px + r, py + r), fill=255)
    else:
        raise ValueError(f"Unsupported synthesized codepoint: U+{cp:04X}")

    down = img.resize((box, box), Image.Resampling.LANCZOS)
    grid = [
        [(down.getpixel((x, y)) + 8) // 17 for x in range(box)]
        for y in range(box)
    ]
    # Trim empty borders
    trimmed, dx, dy_bottom = trim_grid(grid)
    if not trimmed:
        return [], 0, 0, float(size_px)
    # Place glyph slightly above baseline (cap-centered)
    adv_px = float(box + 2)
    ofs_x = 1 + dx
    ofs_y = dy_bottom  # sits nicely on baseline (same as 'A'/'0')
    return trimmed, ofs_x, ofs_y, adv_px


def trim_grid(grid: List[List[int]]) -> Tuple[List[List[int]], int, int]:
    """Tightly trim zero-valued rows/columns from a 4-bit pixel grid.

    Returns (trimmed_grid, x_min, rows_trimmed_from_bottom).
    """
    h = len(grid)
    if h == 0:
        return [], 0, 0
    w = len(grid[0])
    if w == 0:
        return [], 0, 0

    y_min, y_max = h, -1
    x_min, x_max = w, -1
    for y in range(h):
        row = grid[y]
        for x in range(w):
            if row[x] != 0:
                if y < y_min:
                    y_min = y
                if y > y_max:
                    y_max = y
                if x < x_min:
                    x_min = x
                if x > x_max:
                    x_max = x

    if y_max < y_min or x_max < x_min:
        return [], 0, 0

    trimmed = [grid[y][x_min : x_max + 1] for y in range(y_min, y_max + 1)]
    rows_trimmed_from_bottom = (h - 1) - y_max
    return trimmed, x_min, rows_trimmed_from_bottom


def pack_4bpp(grid: List[List[int]]) -> bytes:
    """Pack 4-bit pixels into continuous MSB-first nibbles (LVGL fmt_txt bpp=4)."""
    if not grid:
        return b""
    out = bytearray()
    nibble_hi = True
    cur = 0
    for row in grid:
        for val in row:
            v = val & 0x0F
            if nibble_hi:
                cur = v << 4
                nibble_hi = False
            else:
                cur |= v
                out.append(cur)
                cur = 0
                nibble_hi = True
    if not nibble_hi:
        out.append(cur)
    return bytes(out)


def rasterize_glyph(
    font: ImageFont.FreeTypeFont,
    cp: int,
    size_px: int,
    ttf_cps: Set[int],
    fb_font: ImageFont.FreeTypeFont | None = None,
    fb_cps: Set[int] | None = None,
) -> Tuple[int, int, int, int, int, bytes]:
    """Rasterize one codepoint -> (adv_w_fp, box_w, box_h, ofs_x, ofs_y, packed_bytes)."""
    if cp in SYNTHESIZED_CODEPOINTS and cp not in ttf_cps:
        grid, ofs_x, ofs_y, adv_px = synthesize_symbol_bitmap(cp, size_px)
        adv_w_fp = int(round(adv_px * 16.0))
        if not grid:
            return adv_w_fp, 0, 0, 0, 0, b""
        return adv_w_fp, len(grid[0]), len(grid), ofs_x, ofs_y, pack_4bpp(grid)

    use_font = font
    if cp not in ttf_cps and fb_font is not None and fb_cps is not None and cp in fb_cps:
        use_font = fb_font

    ch = chr(cp)
    adv_px = use_font.getlength(ch)
    adv_w_fp = int(round(adv_px * 16.0))

    mask, offset = use_font.getmask2(ch, mode="L", anchor="ls")
    mw, mh = mask.size
    if mw == 0 or mh == 0:
        return adv_w_fp, 0, 0, 0, 0, b""

    raw = bytes(mask)
    grid = [
        [(raw[y * mw + x] + 8) // 17 for x in range(mw)]
        for y in range(mh)
    ]
    trimmed, x_min, rows_trimmed_bottom = trim_grid(grid)
    if not trimmed:
        return adv_w_fp, 0, 0, 0, 0, b""

    box_h = len(trimmed)
    box_w = len(trimmed[0])
    ofs_x = offset[0] + x_min
    # In Pillow anchor='ls', baseline is y=0, y grows downward.
    # Untrimmed bottom exclusive is offset[1] + mh.
    # Trimmed bottom exclusive is offset[1] + mh - rows_trimmed_bottom.
    # LVGL: y1 = y_baseline - box_h - ofs_y  =>  ofs_y = -(trimmed_bottom_excl).
    trimmed_bottom_excl = offset[1] + mh - rows_trimmed_bottom
    ofs_y = -trimmed_bottom_excl

    return adv_w_fp, box_w, box_h, ofs_x, ofs_y, pack_4bpp(trimmed)


def build_cmaps(codepoints: Sequence[int]) -> List[CmapRecord]:
    """Build non-overlapping LVGL fmt_txt cmaps.

    - Cmap 0: FORMAT0_TINY for contiguous printable ASCII 0x20..0x7E (glyph_id_start = 1).
    - Cmap 1+: SPARSE_TINY chunks where every chunk satisfies (max - min) < 65535.
    """
    ascii_cps = [cp for cp in codepoints if 0x20 <= cp <= 0x7E]
    expected_ascii = list(range(0x20, 0x7F))
    if ascii_cps != expected_ascii:
        raise RuntimeError("Printable ASCII 0x20..0x7E must be contiguous and complete")

    cmaps: List[CmapRecord] = [
        CmapRecord(
            range_start=0x20,
            range_length=len(ascii_cps),
            glyph_id_start=1,
            cmap_type="LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY",
            unicode_list=[],
        )
    ]

    non_ascii = [cp for cp in codepoints if cp > 0x7E]
    glyph_id = 1 + len(ascii_cps)

    i = 0
    n = len(non_ascii)
    while i < n:
        r_start = non_ascii[i]
        chunk: List[int] = []
        while i < n and (non_ascii[i] - r_start) < 65535:
            chunk.append(non_ascii[i] - r_start)
            i += 1
        r_len = chunk[-1] + 1
        assert 1 <= r_len <= 65535
        cmaps.append(
            CmapRecord(
                range_start=r_start,
                range_length=r_len,
                glyph_id_start=glyph_id,
                cmap_type="LV_FONT_FMT_TXT_CMAP_SPARSE_TINY",
                unicode_list=chunk,
            )
        )
        glyph_id += len(chunk)

    return cmaps


def simulate_lvgl_lookup(cmaps: Sequence[CmapRecord], letter: int) -> int:
    """Exact Python mirror of LVGL v9.2.2 get_glyph_dsc_id()."""
    if letter == 0:
        return 0
    for cm in cmaps:
        if letter < cm.range_start:
            continue
        rcp = letter - cm.range_start
        if rcp >= cm.range_length:
            continue
        if cm.cmap_type == "LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY":
            return cm.glyph_id_start + rcp
        if cm.cmap_type == "LV_FONT_FMT_TXT_CMAP_SPARSE_TINY":
            idx = bisect.bisect_left(cm.unicode_list, rcp)
            if idx < len(cm.unicode_list) and cm.unicode_list[idx] == rcp:
                return cm.glyph_id_start + idx
            return 0
    return 0


def verify_font_integrity(
    symbol_name: str,
    codepoints: Sequence[int],
    glyphs: Sequence[GlyphRecord],
    cmaps: Sequence[CmapRecord],
    bitmap_bytes: bytes,
) -> None:
    """Run strict integrity assertions matching LVGL v9.2.2 runtime constraints."""
    assert len(codepoints) == len(glyphs), "Glyph count mismatch"
    assert codepoints == sorted(set(codepoints)), "Codepoints not strictly ascending/unique"

    # Check non-overlapping cmaps & uint16 bounds
    prev_end = -1
    for cm in cmaps:
        assert cm.range_start > prev_end, f"Overlapping cmaps at {cm.range_start:#x}"
        assert 1 <= cm.range_length <= 65535, f"Invalid range_length {cm.range_length}"
        if cm.cmap_type == "LV_FONT_FMT_TXT_CMAP_SPARSE_TINY":
            assert cm.unicode_list == sorted(set(cm.unicode_list)), "unicode_list unsorted"
            assert cm.unicode_list[-1] < cm.range_length
            assert cm.unicode_list[-1] <= 0xFFFF
        prev_end = cm.range_start + cm.range_length - 1

    # Check every glyph descriptor field fits LV_FONT_FMT_TXT_LARGE == 0
    for idx, g in enumerate(glyphs, start=1):
        assert 0 <= g.bitmap_index < (1 << 20), f"bitmap_index overflow: {g.bitmap_index}"
        assert 0 <= g.adv_w < (1 << 12), f"adv_w overflow: {g.adv_w}"
        assert 0 <= g.box_w <= 255
        assert 0 <= g.box_h <= 255
        assert -128 <= g.ofs_x <= 127
        assert -128 <= g.ofs_y <= 127
        expected_len = (g.box_w * g.box_h + 1) // 2
        assert len(g.packed) == expected_len
        assert g.bitmap_index + expected_len <= len(bitmap_bytes)

        # Verify simulated LVGL lookup resolves back to exact glyph ID
        found_gid = simulate_lvgl_lookup(cmaps, g.codepoint)
        assert found_gid == idx, (
            f"{symbol_name}: lookup U+{g.codepoint:04X} returned gid {found_gid}, expected {idx}"
        )

    # Verify required sanity-check glyphs are non-empty
    glyph_by_cp: Dict[int, GlyphRecord] = {g.codepoint: g for g in glyphs}
    for ch in ("A", "0", "系", "统", "槽", "✓", "✕", "°", "—", "…"):
        cp = ord(ch)
        assert cp in glyph_by_cp, f"{symbol_name}: missing required glyph {ch!r}"
        g = glyph_by_cp[cp]
        assert g.box_w > 0 and g.box_h > 0 and any(g.packed), (
            f"{symbol_name}: empty bitmap for {ch!r} (U+{cp:04X})"
        )

    # Verify LV_SYMBOL_* (FontAwesome PUA 0xF000..0xF8FF) are NOT captured so fallback works
    for sym_cp in (0xF011, 0xF013, 0xF021, 0xF1EB, 0xF240):
        assert simulate_lvgl_lookup(cmaps, sym_cp) == 0, (
            f"{symbol_name}: PUA U+{sym_cp:04X} must not be matched so Montserrat fallback works"
        )


def format_c_byte_array(data: bytes, per_line: int = 16) -> str:
    lines: List[str] = []
    for i in range(0, len(data), per_line):
        chunk = data[i : i + per_line]
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in chunk) + ",")
    return "\n".join(lines)


def format_c_u16_array(values: Sequence[int], per_line: int = 12) -> str:
    lines: List[str] = []
    for i in range(0, len(values), per_line):
        chunk = values[i : i + per_line]
        lines.append("    " + ", ".join(f"0x{v:04x}" for v in chunk) + ",")
    return "\n".join(lines)


def generate_font_c(
    ttf_path: Path,
    ttf_cps: Set[int],
    codepoints: Sequence[int],
    size_px: int,
    symbol_name: str,
    fallback_name: str,
    out_path: Path,
    fb_ttf_path: Path | None = None,
    fb_cps: Set[int] | None = None,
) -> Tuple[int, int, int, int]:
    """Generate one LVGL v9.2.2 C font file.

    Returns (glyph_count, bitmap_bytes_len, line_height, base_line).
    """
    font = ImageFont.truetype(str(ttf_path), size_px)
    fb_font = ImageFont.truetype(str(fb_ttf_path), size_px) if (fb_ttf_path and fb_ttf_path.is_file()) else None
    ascent_m, descent_m = font.getmetrics()

    # Match Montserrat baseline alignment cleanly while ensuring all glyphs fit
    # Montserrat 14: line_height=16, base_line=3 (ascent=13)
    # Montserrat 18: line_height=21, base_line=4 (ascent=17)
    max_ascent = ascent_m
    max_descent = descent_m

    glyphs: List[GlyphRecord] = []
    bitmap_buf = bytearray()

    for cp in codepoints:
        adv_w_fp, box_w, box_h, ofs_x, ofs_y, packed = rasterize_glyph(
            font, cp, size_px, ttf_cps, fb_font=fb_font, fb_cps=fb_cps
        )
        bm_idx = len(bitmap_buf)
        bitmap_buf.extend(packed)

        if box_h > 0:
            glyph_top = box_h + ofs_y  # pixels above baseline
            glyph_bot = -ofs_y         # pixels below baseline
            if glyph_top > max_ascent:
                max_ascent = glyph_top
            if glyph_bot > max_descent:
                max_descent = glyph_bot

        glyphs.append(
            GlyphRecord(
                codepoint=cp,
                bitmap_index=bm_idx,
                adv_w=adv_w_fp,
                box_w=box_w,
                box_h=box_h,
                ofs_x=ofs_x,
                ofs_y=ofs_y,
                packed=packed,
            )
        )

    line_height = max_ascent + max_descent
    base_line = max_descent
    cmaps = build_cmaps(codepoints)

    verify_font_integrity(symbol_name, codepoints, glyphs, cmaps, bytes(bitmap_buf))

    # Render C source file (Unix LF)
    parts: List[str] = []
    parts.append(
        f"/* Auto-generated by scripts/gen_fonts.py — DO NOT EDIT BY HAND.\n"
        f" * Source: {ttf_path.name} | Size: {size_px} px | Bpp: 4\n"
        f" * Glyphs: {len(glyphs)} | Bitmap: {len(bitmap_buf)} bytes | Fallback: {fallback_name}\n"
        f" */\n\n"
        f"#include \"lvgl/lvgl.h\"\n"
        f"#include \"fonts/a7_fonts.h\"\n\n"
        f"/*-----------------\n"
        f" *    BITMAPS\n"
        f" *----------------*/\n\n"
        f"static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {{\n"
        f"{format_c_byte_array(bytes(bitmap_buf))}\n"
        f"}};\n\n"
        f"/*---------------------\n"
        f" *  GLYPH DESCRIPTION\n"
        f" *--------------------*/\n\n"
        f"static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {{\n"
        f"    {{.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0}},\n"
    )

    dsc_lines = [
        f"    {{.bitmap_index = {g.bitmap_index}, .adv_w = {g.adv_w}, "
        f".box_w = {g.box_w}, .box_h = {g.box_h}, "
        f".ofs_x = {g.ofs_x}, .ofs_y = {g.ofs_y}}},"
        for g in glyphs
    ]
    parts.append("\n".join(dsc_lines) + "\n};\n\n")

    parts.append(
        "/*---------------------\n"
        " *  CHARACTER MAPPING\n"
        " *--------------------*/\n\n"
    )

    for idx, cm in enumerate(cmaps):
        if cm.cmap_type == "LV_FONT_FMT_TXT_CMAP_SPARSE_TINY":
            parts.append(
                f"static const uint16_t unicode_list_{idx}[] = {{\n"
                f"{format_c_u16_array(cm.unicode_list)}\n"
                f"}};\n\n"
            )

    parts.append("static const lv_font_fmt_txt_cmap_t cmaps[] = {\n")
    for idx, cm in enumerate(cmaps):
        ul_name = f"unicode_list_{idx}" if cm.unicode_list else "NULL"
        parts.append(
            f"    {{\n"
            f"        .range_start = {cm.range_start}, .range_length = {cm.range_length}, "
            f".glyph_id_start = {cm.glyph_id_start},\n"
            f"        .unicode_list = {ul_name}, .glyph_id_ofs_list = NULL, "
            f".list_length = {len(cm.unicode_list)}, .type = {cm.cmap_type}\n"
            f"    }},\n"
        )
    parts.append("};\n\n")

    parts.append(
        "/*--------------------\n"
        " *  ALL CUSTOM DATA\n"
        " *--------------------*/\n\n"
        "static const lv_font_fmt_txt_dsc_t font_dsc = {\n"
        "    .glyph_bitmap = glyph_bitmap,\n"
        "    .glyph_dsc = glyph_dsc,\n"
        "    .cmaps = cmaps,\n"
        "    .kern_dsc = NULL,\n"
        "    .kern_scale = 0,\n"
        f"    .cmap_num = {len(cmaps)},\n"
        "    .bpp = 4,\n"
        "    .kern_classes = 0,\n"
        "    .bitmap_format = LV_FONT_FMT_TXT_PLAIN,\n"
        "};\n\n"
        "/*-----------------\n"
        " *  PUBLIC FONT\n"
        " *----------------*/\n\n"
        f"const lv_font_t {symbol_name} = {{\n"
        "    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,\n"
        "    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,\n"
        "    .release_glyph = NULL,\n"
        f"    .line_height = {line_height},\n"
        f"    .base_line = {base_line},\n"
        "    .subpx = LV_FONT_SUBPX_NONE,\n"
        "    .kerning = LV_FONT_KERNING_NORMAL,\n"
        "    .underline_position = -1,\n"
        "    .underline_thickness = 1,\n"
        "    .dsc = &font_dsc,\n"
        f"    .fallback = &{fallback_name},\n"
        "    .user_data = NULL,\n"
        "};\n"
    )

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with out_path.open("w", encoding="utf-8", newline="\n") as fp:
        fp.write("".join(parts))

    return len(glyphs), len(bitmap_buf), line_height, base_line


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description="Generate LVGL v9.2.2 CJK fonts for A7-PenOS.")
    parser.add_argument(
        "--ttf",
        type=Path,
        default=repo_root / "third_party" / "fonts" / "HarmonyOS_Sans_SC_Regular.ttf",
        help="Path to HarmonyOS_Sans_SC_Regular.ttf",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=repo_root / "src" / "fonts",
        help="Output directory for generated font_cn_*.c files",
    )
    parser.add_argument(
        "--gb2312-hi-end",
        type=lambda s: int(s, 0),
        default=0xBC,
        help="Last GB2312 high byte (0xB0..0xD7) for common CJK subset (default: 0xBC)",
    )
    parser.add_argument(
        "--with-full-ocr-18",
        action="store_true",
        help="Also generate src/fonts/font_cn_full_18.c with full GB2312 (6763 CJK) for App SDK OCR/ASR display",
    )
    parser.add_argument(
        "--fallback-ttf",
        type=Path,
        default=Path("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"),
        help="Optional fallback TTF for IPA phonetic and math glyphs missing from primary TTF",
    )
    args = parser.parse_args()

    if not args.ttf.is_file():
        print(f"ERROR: TTF not found: {args.ttf}", file=sys.stderr)
        return 1

    ttf_cps = read_ttf_cmap(args.ttf)
    fb_path: Path | None = args.fallback_ttf if (args.fallback_ttf and args.fallback_ttf.is_file()) else None
    fb_cps: Set[int] = read_ttf_cmap(fb_path) if fb_path else set()
    if fb_path:
        print(f"Fallback TTF loaded: {fb_path} ({len(fb_cps)} codepoints)")
    # Lean shell subset excludes dict_local.c and ime_pinyin.c bulk lexicons
    # (still gets full UI chars + IPA via SYMBOLS_AND_PUNCT);
    # font_cn_full_18.c scans everything for complete App OCR/dict/IME rendering.
    codepoints = build_charset(
        ttf_cps,
        gb2312_hi_end=args.gb2312_hi_end,
        repo_root=repo_root,
        fallback_cps=fb_cps,
        exclude_names={"dict_local.c", "ime_pinyin.c"},
    )
    print(f"Charset built: {len(codepoints)} unique codepoints (TTF has {len(ttf_cps)} total)")

    specs = [
        (14, "a7_font_cn_14", "lv_font_montserrat_14", args.out_dir / "font_cn_14.c"),
        (18, "a7_font_cn_18", "lv_font_montserrat_18", args.out_dir / "font_cn_18.c"),
    ]

    total_est = 0
    for size_px, sym, fallback, out_path in specs:
        n_glyphs, bm_len, lh, bl = generate_font_c(
            args.ttf, ttf_cps, codepoints, size_px, sym, fallback, out_path,
            fb_ttf_path=fb_path, fb_cps=fb_cps
        )
        est_rodata = bm_len + (n_glyphs + 1) * 8 + n_glyphs * 2 + 128
        total_est += est_rodata
        print(
            f"Generated {out_path.relative_to(repo_root)}: "
            f"{n_glyphs} glyphs, bitmap={bm_len} B, est .rodata~={est_rodata} B, "
            f"line_height={lh}, base_line={bl}, fallback={fallback}"
        )

    print(f"Estimated combined .rodata: {total_est} B ({total_est / 1024:.1f} KiB) [budget <= 500 KB]")
    if total_est > 500 * 1024:
        print("ERROR: Estimated combined .rodata exceeds 500 KB budget!", file=sys.stderr)
        return 1

    if args.with_full_ocr_18:
        full_cps = build_charset(
            ttf_cps, gb2312_hi_end=0xF7, repo_root=repo_root, fallback_cps=fb_cps
        )
        full_path = args.out_dir / "font_cn_full_18.c"
        n_g, bm_l, lh, bl = generate_font_c(
            args.ttf, ttf_cps, full_cps, 18, "a7_font_cn_full_18", "lv_font_montserrat_18", full_path,
            fb_ttf_path=fb_path, fb_cps=fb_cps
        )
        est_full = bm_l + (n_g + 1) * 8 + n_g * 2 + 128
        print(
            f"Generated {full_path.relative_to(repo_root)}: "
            f"{n_g} glyphs, bitmap={bm_l} B, est .rodata~={est_full / 1024:.1f} KiB, "
            f"line_height={lh}, base_line={bl}"
        )

    print("All glyph lookup and integrity checks PASSED.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
