#!/usr/bin/env bash
# bump.sh — 一次改好模块版本号的所有位置。
#
#   ./bump.sh 1.0.2 3
#
# 只改这三处：
#   Canopus.toml        的 version / version_code
#   src/nexio_alert.c   的 NA_MODULE_VERSION / NA_BUILD_ID
#
# versionCode 必须单调递增，安装器靠它判断是不是新版本；
# 不递增的话同版本会被判为 STAGE_DUPLICATE，必须卸载再重启才能装。
set -euo pipefail

if [ $# -ne 2 ]; then
    echo "usage: $0 <version> <version_code>" >&2
    echo "   e.g. $0 1.0.2 3" >&2
    exit 2
fi

VER="$1"
CODE="$2"

echo "$VER" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$' || {
    echo "error: version must look like 1.2.3" >&2
    exit 2
}
echo "$CODE" | grep -Eq '^[0-9]+$' || {
    echo "error: version_code must be a positive integer" >&2
    exit 2
}

# 描述符里的 module_version 是 16 字节定长字段，超了会被拒绝
if [ "${#VER}" -ge 16 ]; then
    echo "error: version string must be < 16 bytes" >&2
    exit 2
fi

cd "$(dirname "$0")"

sed -i "s/^version = \".*\"$/version = \"$VER\"/" Canopus.toml
sed -i "s/^version_code = .*$/version_code = $CODE/" Canopus.toml
sed -i "s/#define NA_MODULE_VERSION \".*\"/#define NA_MODULE_VERSION \"$VER\"/" src/nexio_alert.c
sed -i "s/#define NA_BUILD_ID \".*\"/#define NA_BUILD_ID \"nexio-alert-$VER\"/" src/nexio_alert.c

echo "bumped to $VER (versionCode $CODE)"
grep -n '^version' Canopus.toml
grep -n 'NA_MODULE_VERSION\|NA_BUILD_ID' src/nexio_alert.c
