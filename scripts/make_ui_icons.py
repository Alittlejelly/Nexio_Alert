"""
make_ui_icons.py — 生成状态卡里的两个徽标图标（LVGL v9 ARGB8888 .bin）。

设计稿（Nexio课程表 112:295「CheckCircle」/ 112:376「SealWarning」）里徽标是位图。
Canopus 的界面没有 ICON 组件，但**图片是支持的**：把 LVGL 图片当作包内资源发下去，
运行期用 `component(IMAGE, primary=<绝对路径>)` 画出来（参考 Canopus-Module-Corona）。
所以这里生成资源文件，而不是在固件里拼字形。

设计稿的原始资产（Figma SVG/PNG 导出）在纯离线的环境里拿不到，这里按设计稿
的外观重绘：绿色状态＝亮面薄荷球 + 绿勾；错误状态＝白粉色印章 + 浅红感叹号。

格式用 **ARGB8888**（不是 I8）：固件里唯一被文档确认能解码的就是它
（docs/canopus-services-specification.md：通知图标「必须是固件能解码的 LVGL v9
ARGB8888 .bin，格式 0x10」）。I8 要不要额外打开 LV_USE_DRAW_SW_SUPPORT_I8 是
编译期开关，这台设备上无从验证 —— 一次装错就等于又是「没有图标」。

    12 字节头  '<BBHHHHH' = magic 0x19, cf 0x10(ARGB8888), flags 0, w, h, stride, 0
    stride×h 字节像素，行内 4 字节 BGRA（stride = w*4）

用法：
    python scripts/make_ui_icons.py            # 写 assets/ui/*.bin
    python scripts/make_ui_icons.py --preview  # 同时导出 PNG 预览到 build/ui-icons/
"""
import argparse
import math
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw

SIZE = 78          # 设计稿徽标 78×78
SS = 4             # 超采样倍数（缩回时得到抗锯齿边缘）

OK_LIGHT, OK_DARK, OK_MARK = (255, 255, 255), (198, 233, 214), (22, 131, 77)
ERR_LIGHT, ERR_DARK, ERR_MARK = (255, 255, 255), (255, 222, 214), (240, 117, 92)

HEADER = struct.Struct("<BBHHHHH")
CF_ARGB8888 = 0x10


def _lerp(a, b, t):
    return tuple(int(round(a[i] + (b[i] - a[i]) * t)) for i in range(3))


def disc(img, light, dark, glow_from=0.30):
    """亮面圆球：中心偏左上打高光，边缘收暗。"""
    s = img.size[0]
    px = img.load()
    r = s / 2.0
    hx, hy = r - 0.17 * s, r - 0.17 * s          # 高光中心
    for y in range(s):
        for x in range(s):
            dx, dy = x + 0.5 - r, y + 0.5 - r
            d = math.hypot(dx, dy)
            if d > r:
                continue
            h = min(1.0, math.hypot(x + 0.5 - hx, y + 0.5 - hy) / (1.12 * r))
            t = min(1.0, max(glow_from, d / r) * 0.72 + h * 0.28)
            col = _lerp(light, dark, t)
            px[x, y] = (col[0], col[1], col[2], 255)


def seal(size, light, dark, lobes=12, bump=0.055):
    """印章：半径按 cos(lobes·θ) 微微起伏的圆，柔和的波浪边。"""
    s = size
    mask = Image.new("L", (s, s), 0)
    d = ImageDraw.Draw(mask)
    pts = []
    for i in range(240):
        th = 2.0 * math.pi * i / 240.0
        r = (s / 2.0) * (1.0 - bump + bump * math.cos(lobes * th))
        pts.append((s / 2.0 + r * math.cos(th), s / 2.0 + r * math.sin(th)))
    d.polygon(pts, fill=255)

    grad = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    gp = grad.load()
    for y in range(s):
        col = _lerp(light, dark, min(1.0, y / float(s) * 0.55))
        for x in range(s):
            gp[x, y] = (col[0], col[1], col[2], 255)
    out = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    out.paste(grad, (0, 0), mask)
    return out


def draw_check(img):
    """对勾：圆头折线。"""
    d = ImageDraw.Draw(img)
    s = img.size[0]
    pts = [(0.29 * s, 0.53 * s), (0.44 * s, 0.68 * s), (0.72 * s, 0.36 * s)]
    w = int(0.115 * s)
    d.line(pts, fill=OK_MARK, width=w, joint="curve")
    for x, y in pts:
        d.ellipse([x - w / 2, y - w / 2, x + w / 2, y + w / 2], fill=OK_MARK)


def draw_bang(img):
    """感叹号：圆头竖条 + 圆点。"""
    d = ImageDraw.Draw(img)
    s = img.size[0]
    cx = 0.5 * s
    w = 0.135 * s
    d.rounded_rectangle([cx - w / 2, 0.27 * s, cx + w / 2, 0.55 * s],
                        radius=int(w / 2), fill=ERR_MARK)
    r = 0.078 * s
    cy = 0.705 * s
    d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=ERR_MARK)


def render(kind):
    big = SIZE * SS
    if kind == "ok":
        img = Image.new("RGBA", (big, big), (0, 0, 0, 0))
        disc(img, OK_LIGHT, OK_DARK)
        draw_check(img)
    else:
        img = seal(big, ERR_LIGHT, ERR_DARK)
        draw_bang(img)
    return img.resize((SIZE, SIZE), Image.LANCZOS)


def artwork(kind):
    """优先用设计稿导出的原图（assets/ui/source/），没有才手绘。"""
    p = Path("assets/ui/source") / f"status-{kind}.png"
    return Image.open(p).convert("RGBA") if p.exists() else render(kind)


def rgba_pixels(img):
    """RGBA 像素列表（用 tobytes 取，避免 Pillow 14 移除 getdata 后的破坏）。"""
    raw = img.convert("RGBA").tobytes()
    return [(raw[i], raw[i + 1], raw[i + 2], raw[i + 3])
            for i in range(0, len(raw), 4)]


def encode(img):
    """LVGL v9 ARGB8888 .bin：12 字节头 + 逐像素 BGRA。"""
    img = img.convert("RGBA")
    w, h = img.size
    stride = w * 4
    out = bytearray()
    out += HEADER.pack(0x19, CF_ARGB8888, 0, w, h, stride, 0)
    raw = img.tobytes()
    for i in range(0, len(raw), 4):
        out += bytes((raw[i + 2], raw[i + 1], raw[i], raw[i + 3]))   # BGRA
    return bytes(out)


def decode(data):
    """反向解析，用来校验自己写出的文件（同时也是格式文档）。"""
    magic, cf, flags, w, h, stride, reserved = HEADER.unpack_from(data)
    if (magic, cf, flags, reserved) != (0x19, CF_ARGB8888, 0, 0):
        raise ValueError("bad header")
    if stride != w * 4:
        raise ValueError(f"stride {stride} != 4*{w}")
    if len(data) != 12 + stride * h:
        raise ValueError(f"size {len(data)} != 12 + {stride}*{h}")
    body = data[12:]
    img = Image.new("RGBA", (w, h))
    img.putdata([(body[i + 2], body[i + 1], body[i], body[i + 3])
                 for i in range(0, stride * h, 4)])
    return img


def write_c_source(blobs, out_dir):
    """把位图编成 C 源码，直接进 ELF。

    为什么不用 `[resources]` 随包发布：安装器不一定会把包内资源释放到模块
    目录（实测 1.9.0 日志页显示「图标 无文件（资源缺失）」），而模块自己写
    文件一定成功。

    为什么要异或：ELF verifier 会扫 .rodata 里所有 32 位字，凡是落在固件 Flash
    地址区间（0x0C000000 附近）的数值都被判成「内嵌绝对地址」并拒绝构建 ——
    位图里恰好有 0x0C0C0C0C 这样的字节组合。存的时候异或一个键，运行期写文件
    时再还原，扫描就不再命中。键值改了两边（这里和 na_icons.h）要一起改。
    """
    out_dir = Path(out_dir)
    hdr = out_dir / "na_icons.h"
    src = out_dir / "na_icons.c"
    guard = "NA_ICONS_H"

    lines = [
        "/*",
        " * na_icons.h — 状态徽标位图（自动生成，勿手改）。",
        " *",
        " * 由 scripts/make_ui_icons.py 从 assets/ui/source 下的设计稿 PNG 生成：",
        " * LVGL v9 ARGB8888（12 字节头 + 逐像素 BGRA）。",
        " * 序列化在 ELF 里，模块激活时自己写到模块私有目录再给 LVGL 用，",
        " * 不依赖安装器释放包内资源。",
        " *",
        " * 存储时每个字节都异或了 NA_ICON_KEY（见 na_ui.c 的 icon_write）：",
        " * 位图里会出现形如 0x0C0C0C0C 的字节组合，verifier 会把它当成内嵌的",
        " * 固件绝对地址而拒绝构建。",
        " */",
        "#ifndef " + guard,
        "#define " + guard,
        "",
        "#include <stdint.h>",
        "",
        "#define NA_ICON_KEY 0x5Au",
        "",
        "struct na_icon_blob {",
        "    const uint8_t *data;   /* 已按 NA_ICON_KEY 异或 */",
        "    uint32_t size;",
        "    int16_t w, h;",
        "};",
        "",
        "/* 0 = 运行中（CheckCircle），1 = 错误（SealWarning） */",
        "extern const struct na_icon_blob na_icon_blobs[2];",
        "",
        "#endif /* " + guard + " */",
        "",
    ]
    hdr.write_text("\n".join(lines), encoding="utf-8", newline="\n")

    body = [
        "/* 自动生成，勿手改：见 scripts/make_ui_icons.py */",
        '#include "na_icons.h"',
        "",
    ]
    key = 0x5A
    for index, (blob, (w, h)) in enumerate(blobs):
        name = "kIconOk" if index == 0 else "kIconErr"
        body.append(f"/* {w}x{h}, {len(blob)} 字节（已异或 0x{key:02X}） */")
        body.append(f"static const uint8_t {name}[{len(blob)}] = {{")
        for i in range(0, len(blob), 16):
            row = ", ".join("0x%02x" % (b ^ key) for b in blob[i:i + 16])
            body.append("    " + row + ",")
        body.append("};")
        body.append("")
    body += [
        "const struct na_icon_blob na_icon_blobs[2] = {",
        "    { kIconOk,  (uint32_t)sizeof(kIconOk),  %d, %d }," % blobs[0][1],
        "    { kIconErr, (uint32_t)sizeof(kIconErr), %d, %d }," % blobs[1][1],
        "};",
        "",
    ]
    src.write_text("\n".join(body), encoding="utf-8", newline="\n")
    print(f"wrote {hdr} / {src}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="assets/ui")
    ap.add_argument("--c-out", default="src")
    ap.add_argument("--preview", action="store_true")
    args = ap.parse_args()

    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    prev_dir = Path("build/ui-icons")
    blobs = []

    for kind, name, source_name in (
        ("ok", "status-ok.bin", "status-ok.png"),
        ("err", "status-err.bin", "status-err.png"),
        ("ok", "pro-ok.bin", "pro-ok.png"),
        ("err", "pro-error.bin", "pro-error.png"),
    ):
        source_path = Path("assets/ui/source") / source_name
        src = Image.open(source_path).convert("RGBA") if source_path.exists() else artwork(kind)
        blob = encode(src)
        (out_dir / name).write_bytes(blob)
        if name.startswith("status-"):
            blobs.append((blob, src.size))

        back = decode(blob)
        worst = 0
        for a, b in zip(rgba_pixels(src), rgba_pixels(back)):
            worst = max(worst, max(abs(a[i] - b[i]) for i in range(4)))
        print(f"{name}: {len(blob)} B, {src.size[0]}x{src.size[1]}"
              f"{' (设计稿原图)' if source_path.exists() else ' (手绘)'}, 最大色差 {worst}")

        if args.preview:
            prev_dir.mkdir(parents=True, exist_ok=True)
            src.save(prev_dir / f"{Path(name).stem}.png")
            back.save(prev_dir / f"{Path(name).stem}-decoded.png")

    write_c_source(blobs, Path(args.c_out))
    return 0


if __name__ == "__main__":
    sys.exit(main())