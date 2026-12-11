"""
preview_ui.py — 把 na_ui.c 里的设计稿常量画成示意图（宿主机，不需要设备）。

不是真机截图：字体、行高、原生 prefab 的内边距都由 Windows 字体近似，
但**坐标、尺寸、圆角、取色和 na_ui.c 里的常量完全一致**，用来在改版面时
快速看效果。改了 src/na_ui.c 里的 DS_* / NA_C_* 就同步改这里。

两套版面（与 na_ui.c 的 DS_B11_* / DS_PRO_* 一一对应）：
    Band 11     212×520，内容原点 72，卡片 197 宽
    Band 10 Pro 336×480，内容原点 56，卡片 328 宽（设计稿 y 要减 56）

    python scripts/preview_ui.py build/preview-ui.png
"""
import sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent

# ---- 与 src/na_ui.c 保持一致 ------------------------------------------------

B11 = dict(
    name="Band 11", W=212, H=520, content_top=72, screen_radius=106,
    card_x=7, card_w=197, card_radius=22,
    status_y=25, status_h=112, remind_y=148, remind_h=90, log_y=249, log_h=48,
    pad_x=14, name_y=10, time_y=56, clock_y=80,
    badge_x=110, badge_y=7, badge_d=78, badge_ring=7,
    sub_y=43,
    f_name=27, f_time=23, f_clock=17, f_card=25,
    remind_two_line=True, log_label_y=7,
    row_x=7, row_w=197, row_h=53, row_gap=8, row_y0=13, row_radius=24,
    row_pad_x=18, row_text_y=10, f_row=25,
    icon_prefix="status",
    log_pad=10, log_f_title=14, log_f_value=15,
    header=dict(clock=("09:28", 24, 4, "center"), title=("Nexio_alert", 28, 34, "center")),
)

# Pro 的数值 = 即时设计导出图（2 倍导出量完 ÷2）减卡片原点；y 再减内容原点 56，
# 文字 y 另外减 4px（na_ui.c 的 PRO_INK_TRIM：墨迹框 → 文字盒顶）
PRO = dict(
    name="Band 10 Pro", W=336, H=480, content_top=56, screen_radius=48,
    card_x=4, card_w=328, card_radius=22,
    status_y=6, status_h=138, remind_y=152, remind_h=68, log_y=228, log_h=68,
    pad_x=16, name_y=12, time_y=66, clock_y=99,
    badge_x=230, badge_y=8, badge_d=80, badge_ring=7,
    remind_label_x=19, remind_pad_r=28, remind_text_y=16,
    f_name=30, f_time=28, f_clock=22, f_card=27,
    remind_two_line=False, log_label_y=17,
    row_x=4, row_w=328, row_h=68, row_gap=8, row_y0=12, row_radius=22,
    row_pad_x=24, row_text_y=22, f_row=30,
    icon_prefix="pro",
    log_pad=12, log_f_title=18, log_f_value=20,
    header=dict(clock=("9:28", 30, 12, "right"), title=("Nexio_alert", 34, 12, "left")),
)

SKINS = {"b11": B11, "pro": PRO}

OPTIONS = [5, 10, 15, 20, 30]

CARD_BG = "#222222"
OK_BG, OK_DISC = "#278561", "#E9F7EE"
ERR_BG, ERR_DISC = "#C75037", "#FFE0D8"
TIME_INK = "#FFFFFF"               # 2026-12-09 改版：时间改成白字
CLOCK_OK, CLOCK_ERR = "#C9E0D7", "#F1D3CD"
SEL_BG = "#3773FF"

FONT_REG = r"C:\Windows\Fonts\msyh.ttc"


def font(px):
    return ImageFont.truetype(FONT_REG, px)


def text_w(s, px):
    """与 na_ui.c 的 text_w() 同款度量：ASCII 半角、其余全角。"""
    w = 0
    for ch in s:
        w += px // 2 if ord(ch) < 0x80 else px
    return w


def center_x(box, s, px):
    return max(0, (box - text_w(s, px)) // 2)


def card(d, k, y, h, bg):
    x0 = k["card_x"]
    top = k["content_top"] + y
    d.rounded_rectangle([x0, top, x0 + k["card_w"], top + h],
                        radius=k["card_radius"], fill=bg)


def label(d, x, y, s, px, ink, bold=False):
    d.text((x, y), s, font=font(px), fill=ink)
    if bold:                       # 与 na_ui.c 的 put_text_bold 一致：x+1 再画一层
        d.text((x + 1, y), s, font=font(px), fill=ink)


def badge_art(kind, skin):
    p = ROOT / "assets/ui/source" / f"{skin['icon_prefix']}-{kind}.png"
    if not p.exists():
        p = ROOT / "assets/ui/source" / f"status-{kind}.png"
    return Image.open(p).convert("RGBA")


def draw_header(d, k):
    for key in ("title", "clock"):
        if key not in k["header"]:
            continue
        text, px, y, align = k["header"][key]
        if align == "center":
            x = (k["W"] - text_w(text, px)) // 2
        elif align == "right":
            x = k["W"] - 16 - text_w(text, px)
        else:
            x = 16
        d.text((x, y), text, font=font(px), fill="#FFFFFF")


def round_screen(img, radius):
    w, h = img.size
    mask = Image.new("L", (w, h), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, w - 1, h - 1],
                                           radius=radius, fill=255)
    out = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    out.paste(img, (0, 0), mask)
    return out


def render(skin_key, state):
    """:param state: "ok" 运行中 / "err" 错误（时钟正常，只是没有课表数据）"""
    k = SKINS[skin_key]
    img = Image.new("RGBA", (k["W"], k["H"]), "#000000")
    d = ImageDraw.Draw(img)
    ok = state == "ok"
    top = k["content_top"]

    draw_header(d, k)

    # 状态卡
    card(d, k, k["status_y"], k["status_h"], OK_BG if ok else ERR_BG)
    base_y = top + k["status_y"]
    label(d, k["card_x"] + k["pad_x"], base_y + k["name_y"],
          "运行中" if ok else "错误", k["f_name"], "#FFFFFF", bold=True)

    art = badge_art("ok" if ok else "err", k)
    img.paste(art, (k["card_x"] + k["badge_x"], base_y + k["badge_y"]),
              art)

    label(d, k["card_x"] + k["pad_x"], base_y + k["time_y"],
          "14:45", k["f_time"], TIME_INK, bold=True)
    label(d, k["card_x"] + k["pad_x"], base_y + k["clock_y"],
          "系统时间校准", k["f_clock"], CLOCK_OK if ok else CLOCK_ERR, bold=True)

    # 提醒卡
    card(d, k, k["remind_y"], k["remind_h"], CARD_BG)
    base_y = top + k["remind_y"]
    if k["remind_two_line"]:
        for s, y in (("提醒", 7), ("提前15分钟", k["sub_y"])):
            label(d, k["card_x"] + center_x(k["card_w"], s, k["f_card"]),
                  base_y + y, s, k["f_card"], "#FFFFFF")
    else:
        label(d, k["card_x"] + k["remind_label_x"], base_y + k["remind_text_y"],
              "提醒", k["f_card"], "#FFFFFF")
        s = "提前15分钟"
        vx = k["card_w"] - k["remind_pad_r"] - text_w(s, k["f_card"])
        label(d, k["card_x"] + max(0, vx), base_y + k["remind_text_y"],
              s, k["f_card"], "#FFFFFF")

    # 运行日志卡
    card(d, k, k["log_y"], k["log_h"], CARD_BG)
    s = "查看运行日志"
    label(d, k["card_x"] + center_x(k["card_w"], s, k["f_card"]),
          top + k["log_y"] + k["log_label_y"], s, k["f_card"], "#FFFFFF")

    return round_screen(img, k["screen_radius"])


def render_minutes(skin_key, selected=10):
    """设置分钟页：5 行、选中行整行蓝底。"""
    k = SKINS[skin_key]
    img = Image.new("RGBA", (k["W"], k["H"]), "#000000")
    d = ImageDraw.Draw(img)
    draw_header(d, k)

    for i, minutes in enumerate(OPTIONS):
        y = k["content_top"] + k["row_y0"] + i * (k["row_h"] + k["row_gap"])
        d.rounded_rectangle([k["row_x"], y, k["row_x"] + k["row_w"], y + k["row_h"]],
                            radius=k["row_radius"],
                            fill=SEL_BG if minutes == selected else CARD_BG)
        label(d, k["row_x"] + k["row_pad_x"], y + k["row_text_y"],
              f"{minutes}分钟", k["f_row"], "#FFFFFF")

    return round_screen(img, k["screen_radius"])


def render_log(skin_key):
    """运行日志页：折行的「标题 + 内容」四段（高度与 na_ui.c 一致）。"""
    k = SKINS[skin_key]
    img = Image.new("RGBA", (k["W"], k["H"]), "#000000")
    d = ImageDraw.Draw(img)
    draw_header(d, k)
    pad = k["log_pad"]
    h_title = k["log_f_title"] + 8
    h_value = (k["log_f_value"] + 8) * 2
    entries = [
        ("摘要", "1 节 · 提前 15 分"),
        ("源", "nexio_alert_summary.json"),
        ("时钟", "系统时钟 · tick 3 弹 0 败 0"),
        ("探针", "a17 v40 s..n. 图标 图片 rc=0"),
    ]
    card_h = 4 * (h_title + h_value + 6) + pad * 2
    x = k["card_x"]
    y = k["content_top"]
    d.rounded_rectangle([x, y, x + k["card_w"], y + card_h],
                        radius=k["card_radius"], fill=CARD_BG)
    cy = y + pad
    inner_w = k["card_w"] - pad * 2
    for title, value in entries:
        d.text((x + pad, cy), title, font=font(k["log_f_title"]), fill="#AAAAAA")
        cy += h_title
        line = ""
        for ch in value:
            if text_w(line + ch, k["log_f_value"]) > inner_w:
                d.text((x + pad, cy), line, font=font(k["log_f_value"]), fill="#FFFFFF")
                cy += k["log_f_value"] + 8
                line = ch
            else:
                line += ch
        if line:
            d.text((x + pad, cy), line, font=font(k["log_f_value"]), fill="#FFFFFF")
        cy += h_value + 6
    return round_screen(img, k["screen_radius"])


def main():
    dst = sys.argv[1] if len(sys.argv) > 1 else "build/preview-ui.png"
    gap, pad = 24, 20
    panels = ([render("b11", "ok"), render("b11", "err"), render_minutes("b11")] +
              [render("pro", "ok"), render("pro", "err"), render_minutes("pro")] +
              [render_log("b11"), render_log("pro")])
    sheet_w = sum(p.size[0] for p in panels) + gap * (len(panels) - 1) + pad * 2
    sheet_h = max(p.size[1] for p in panels) + pad * 2
    sheet = Image.new("RGB", (sheet_w, sheet_h), "#0A0A0A")
    x = pad
    for panel in panels:
        sheet.paste(panel, (x, pad), panel)
        x += panel.size[0] + gap
    sheet.save(dst)
    print("wrote", dst)


if __name__ == "__main__":
    main()
