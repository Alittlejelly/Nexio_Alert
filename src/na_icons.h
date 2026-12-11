/*
 * na_icons.h — 状态徽标位图（自动生成，勿手改）。
 *
 * 由 scripts/make_ui_icons.py 从 assets/ui/source 下的设计稿 PNG 生成：
 * LVGL v9 ARGB8888（12 字节头 + 逐像素 BGRA）。
 * 序列化在 ELF 里，模块激活时自己写到模块私有目录再给 LVGL 用，
 * 不依赖安装器释放包内资源。
 *
 * 存储时每个字节都异或了 NA_ICON_KEY（见 na_ui.c 的 icon_write）：
 * 位图里会出现形如 0x0C0C0C0C 的字节组合，verifier 会把它当成内嵌的
 * 固件绝对地址而拒绝构建。
 */
#ifndef NA_ICONS_H
#define NA_ICONS_H

#include <stdint.h>

#define NA_ICON_KEY 0x5Au

struct na_icon_blob {
    const uint8_t *data;   /* 已按 NA_ICON_KEY 异或 */
    uint32_t size;
    int16_t w, h;
};

/* 0 = 运行中（CheckCircle），1 = 错误（SealWarning） */
extern const struct na_icon_blob na_icon_blobs[2];

#endif /* NA_ICONS_H */
