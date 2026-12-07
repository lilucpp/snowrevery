#!/usr/bin/env bash
# Copyright 2026 Snowrevery Team. All rights reserved.
# Build a Debian/Ubuntu (.deb) installer package for Snowrevery Desktop Search Engine.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

VERSION=""
STAGE_DIR=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --stage-dir)
            if [[ $# -lt 2 ]]; then
                echo "Error: --stage-dir requires a directory argument" >&2
                exit 2
            fi
            STAGE_DIR="$2"
            shift 2
            ;;
        -h|--help)
            echo "Usage: $0 [VERSION] [--stage-dir <path>]"
            exit 0
            ;;
        *)
            if [[ -z "${VERSION}" ]]; then
                VERSION="$1"
            else
                echo "Unknown argument: $1" >&2
                exit 2
            fi
            shift
            ;;
    esac
done

RAW_TAG="$(git -C "${PROJECT_ROOT}" describe --tags --match 'v*' --abbrev=0 2>/dev/null || true)"
VERSION="${VERSION:-${RAW_TAG#v}}"
VERSION="${VERSION:-0.5.0}"
# Debian package versions must start with a digit and should not contain spaces
DEB_VERSION="$(echo "${VERSION}" | sed 's/^[^0-9]*//; s/-/~/g')"
if [[ -z "${DEB_VERSION}" ]]; then
    DEB_VERSION="0.5.0"
fi

case "$(uname -m)" in
    aarch64|arm64)
        DEFAULT_STAGE_PLATFORM="linux-arm64"
        FALLBACK_DEB_ARCH="arm64"
        ;;
    x86_64|amd64|AMD64)
        DEFAULT_STAGE_PLATFORM="linux-x86_64"
        FALLBACK_DEB_ARCH="amd64"
        ;;
    *)
        echo "Error: Unsupported Linux architecture: $(uname -m)" >&2
        exit 1
        ;;
esac
if command -v dpkg >/dev/null 2>&1; then
    ARCH="$(dpkg --print-architecture)"
else
    ARCH="${FALLBACK_DEB_ARCH}"
fi
DIST_DIR="${PROJECT_ROOT}/dist"
USER_STAGE_DIR="${STAGE_DIR}"
STAGE_DIR="${STAGE_DIR:-${DIST_DIR}/snowrevery-v${VERSION}-${DEFAULT_STAGE_PLATFORM}}"
DEB_ROOT="${DIST_DIR}/deb_root_${DEB_VERSION}_${ARCH}"
DEB_FILE="${DIST_DIR}/snowrevery_${DEB_VERSION}_${ARCH}.deb"

echo "========================================================"
echo "   Snowrevery Debian/Ubuntu (.deb) 打包系统"
echo "   版本: ${DEB_VERSION}  |  架构: ${ARCH}"
echo "========================================================"

if [[ ! -d "${STAGE_DIR}/bin" ]]; then
    if [[ -n "${USER_STAGE_DIR}" ]]; then
        echo "Error: 指定分发目录不存在或不完整: ${STAGE_DIR}" >&2
        exit 1
    fi
    echo "[1/5] 未检测到现成分发目录 ${STAGE_DIR}，先执行 scripts/package.sh..."
    bash "${SCRIPT_DIR}/package.sh" "${VERSION}"
else
    echo "[1/5] 复用已构建分发目录: ${STAGE_DIR}"
fi

echo "[2/5] 构建 FHS 规范目录树 (/opt/snowrevery + /usr/bin + /usr/share)..."
rm -rf "${DEB_ROOT}" "${DEB_FILE}"
mkdir -p "${DEB_ROOT}/DEBIAN"
mkdir -p "${DEB_ROOT}/opt/snowrevery"
mkdir -p "${DEB_ROOT}/usr/bin"
mkdir -p "${DEB_ROOT}/usr/share/snowrevery"
mkdir -p "${DEB_ROOT}/usr/share/applications"
mkdir -p "${DEB_ROOT}/usr/share/icons/hicolor/256x256/apps"
mkdir -p "${DEB_ROOT}/etc/sysctl.d"

# 拷贝核心运行目录到 /opt/snowrevery (仅保留运行时文件，剔除便携包专用脚本、静态库与宿主机 Qt 私有插件)
cp -a "${STAGE_DIR}/bin" "${DEB_ROOT}/opt/snowrevery/"
cp -a "${STAGE_DIR}/lib" "${DEB_ROOT}/opt/snowrevery/"
cp -a "${STAGE_DIR}/dict" "${DEB_ROOT}/opt/snowrevery/"
if [[ -d "${STAGE_DIR}/fonts" ]]; then
    cp -a "${STAGE_DIR}/fonts" "${DEB_ROOT}/opt/snowrevery/"
fi
cp -a "${STAGE_DIR}/models" "${DEB_ROOT}/opt/snowrevery/"
cp -a "${STAGE_DIR}/icons" "${DEB_ROOT}/opt/snowrevery/"
cp -p "${STAGE_DIR}/run.sh" "${DEB_ROOT}/opt/snowrevery/"
if [[ -f "${STAGE_DIR}/README.md" ]]; then
    cp -p "${STAGE_DIR}/README.md" "${DEB_ROOT}/opt/snowrevery/"
fi
find "${DEB_ROOT}/opt/snowrevery/lib" -maxdepth 1 -name '*.a' -delete 2>/dev/null || true
chmod 0755 "${DEB_ROOT}/opt/snowrevery/bin/"* "${DEB_ROOT}/opt/snowrevery/run.sh"

# 创建 /usr/bin 全局入口脚本
cat << 'EOF' > "${DEB_ROOT}/usr/bin/snowrevery-gui"
#!/usr/bin/env bash
exec /opt/snowrevery/run.sh "$@"
EOF
chmod 0755 "${DEB_ROOT}/usr/bin/snowrevery-gui"

cat << 'EOF' > "${DEB_ROOT}/usr/bin/snowrevery-cli"
#!/usr/bin/env bash
export LD_LIBRARY_PATH="/opt/snowrevery/lib:${LD_LIBRARY_PATH:-}"
exec /opt/snowrevery/bin/snowrevery-cli "$@"
EOF
chmod 0755 "${DEB_ROOT}/usr/bin/snowrevery-cli"

# 软链接词典与字体到标准共享路径，确保在任意工作目录下均可自动发现
ln -s /opt/snowrevery/dict "${DEB_ROOT}/usr/share/snowrevery/dict"
if [[ -d "${DEB_ROOT}/opt/snowrevery/fonts" ]]; then
    ln -s /opt/snowrevery/fonts "${DEB_ROOT}/usr/share/snowrevery/fonts"
fi

# 安装标准桌面菜单项与主题图标
if [[ -f "${PROJECT_ROOT}/resources/icons/snowrevery.png" ]]; then
    cp -p "${PROJECT_ROOT}/resources/icons/snowrevery.png" "${DEB_ROOT}/usr/share/icons/hicolor/256x256/apps/snowrevery.png"
    chmod 0644 "${DEB_ROOT}/usr/share/icons/hicolor/256x256/apps/snowrevery.png"
fi

cat << 'EOF' > "${DEB_ROOT}/usr/share/applications/snowrevery.desktop"
[Desktop Entry]
Version=1.0
Type=Application
Name=Snowrevery
GenericName=Desktop Full-Text Search
Comment=Snowrevery Desktop Search Engine - 让电脑没有难搜的文件
Exec=/usr/bin/snowrevery-gui %F
Icon=snowrevery
Terminal=false
Categories=Utility;
Keywords=search;file;fts;ocr;desktop;
StartupNotify=true
StartupWMClass=snowrevery-gui
EOF
chmod 0644 "${DEB_ROOT}/usr/share/applications/snowrevery.desktop"

# 安装期调优 inotify 监听配额 (60- 前缀保留宿主机管理员 99- 配置的最高优先级)
cat << 'EOF' > "${DEB_ROOT}/etc/sysctl.d/60-snowrevery-inotify.conf"
# Installed by Snowrevery so real-time file watching works across large directories as a normal user
fs.inotify.max_user_watches=524288
EOF
chmod 0644 "${DEB_ROOT}/etc/sysctl.d/60-snowrevery-inotify.conf"

echo "[3/5] 计算系统动态库依赖 (dpkg-shlibdeps)..."
DEPENDS_LINE="libc6, libstdc++6, libqt5widgets5, libqt5gui5, libqt5core5a, libqt5network5"
if command -v dpkg-shlibdeps >/dev/null 2>&1; then
    SHLIB_TMP="$(mktemp -d)"
    mkdir -p "${SHLIB_TMP}/debian"
    cat << 'EOF' > "${SHLIB_TMP}/debian/control"
Source: snowrevery
Section: utils
Priority: optional
Maintainer: Snowrevery Team <dev@snowrevery.local>

Package: snowrevery
Architecture: any
EOF
    # 为随包私有的 /opt/snowrevery/lib 动态库生成本地 shlibs 映射，避免 dpkg-shlibdeps 报错或误引入系统包依赖 (如 libcapnp-1.0.1)
    : > "${SHLIB_TMP}/debian/shlibs.local"
    for so_file in "${DEB_ROOT}/opt/snowrevery/lib/"*.so*; do
        [[ -e "${so_file}" ]] || continue
        soname="$(objdump -p "${so_file}" 2>/dev/null | awk '/SONAME/{print $2; exit}' || true)"
        if [[ -z "${soname}" ]]; then
            soname="$(basename "${so_file}")"
        fi
        # 与 /usr/bin/dpkg-shlibdeps split_soname() 严格对齐两种命名规则
        if [[ "${soname}" =~ ^(.+)\.so\.(.+)$ ]]; then
            lib_base="${BASH_REMATCH[1]}"
            so_ver="${BASH_REMATCH[2]}"
        elif [[ "${soname}" =~ ^(.+)-([0-9].*)\.so$ ]]; then
            lib_base="${BASH_REMATCH[1]}"
            so_ver="${BASH_REMATCH[2]}"
        else
            lib_base="${soname%.so*}"
            so_ver="0"
        fi
        echo "${lib_base} ${so_ver}" >> "${SHLIB_TMP}/debian/shlibs.local"
    done
    sort -u -o "${SHLIB_TMP}/debian/shlibs.local" "${SHLIB_TMP}/debian/shlibs.local"

    SHLIB_TARGETS=()
    for f in "${DEB_ROOT}/opt/snowrevery/bin/"* \
             "${DEB_ROOT}/opt/snowrevery/lib/"*.so*; do
        if [[ -f "${f}" && ! -L "${f}" ]]; then
            SHLIB_TARGETS+=("${f}")
        fi
    done

    if (cd "${SHLIB_TMP}" && dpkg-shlibdeps \
            -l"${DEB_ROOT}/opt/snowrevery/lib" \
            --ignore-missing-info \
            -O "${SHLIB_TARGETS[@]}" > "${SHLIB_TMP}/substvars"); then
        COMPUTED_DEPS="$(grep -m1 '^shlibs:Depends=' "${SHLIB_TMP}/substvars" | cut -d= -f2- || true)"
        if [[ -n "${COMPUTED_DEPS}" ]]; then
            DEPENDS_LINE="${COMPUTED_DEPS}"
        fi
    else
        echo "[Warn] dpkg-shlibdeps 执行失败，回退到基础依赖列表" >&2
    fi
    rm -rf "${SHLIB_TMP}"
fi
echo "  -> Depends: ${DEPENDS_LINE}"

echo "[4/5] 生成 DEBIAN 元数据与安装钩子 (postinst / postrm)..."
INSTALLED_SIZE="$(du -sk "${DEB_ROOT}/opt" "${DEB_ROOT}/usr" "${DEB_ROOT}/etc" | awk '{sum+=$1} END {print sum}')"

cat << EOF > "${DEB_ROOT}/DEBIAN/control"
Package: snowrevery
Version: ${DEB_VERSION}
Section: utils
Priority: optional
Architecture: ${ARCH}
Installed-Size: ${INSTALLED_SIZE}
Maintainer: Snowrevery Team <dev@snowrevery.local>
Homepage: https://github.com/lilucpp/snowrevery
Depends: ${DEPENDS_LINE}
Recommends: desktop-file-utils, shared-mime-info
Description: Native cross-platform desktop full-text search engine
 Snowrevery is a fast, local-first desktop full-text search engine built with
 modern C++17 and Qt5. It indexes source code, Office/PDF documents, and
 scanned images (PP-OCRv6) into an encrypted SQLite FTS5 store, providing
 both a native desktop UI (snowrevery-gui) and a headless CLI (snowrevery-cli).
EOF

cat << 'EOF' > "${DEB_ROOT}/DEBIAN/conffiles"
/etc/sysctl.d/60-snowrevery-inotify.conf
EOF

cat << 'EOF' > "${DEB_ROOT}/DEBIAN/postinst"
#!/bin/sh
set -e
if [ "$1" = "configure" ]; then
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database -q /usr/share/applications || true
    fi
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then
        gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
    fi
    if [ -w /proc/sys/fs/inotify/max_user_watches ]; then
        CUR_WATCHES="$(cat /proc/sys/fs/inotify/max_user_watches 2>/dev/null || echo 0)"
        if [ "${CUR_WATCHES:-0}" -lt 524288 ] 2>/dev/null && command -v sysctl >/dev/null 2>&1; then
            sysctl -p /etc/sysctl.d/60-snowrevery-inotify.conf >/dev/null 2>&1 || true
        fi
    fi
fi
exit 0
EOF

cat << 'EOF' > "${DEB_ROOT}/DEBIAN/postrm"
#!/bin/sh
set -e
if [ "$1" = "remove" ] || [ "$1" = "purge" ]; then
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database -q /usr/share/applications || true
    fi
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then
        gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
    fi
fi
if [ "$1" = "purge" ]; then
    echo "Snowrevery system files purged. Per-user index data (if any) is preserved under ~/.local/share/Snowrevery/."
fi
exit 0
EOF

chmod 0755 "${DEB_ROOT}/DEBIAN/postinst" "${DEB_ROOT}/DEBIAN/postrm"
chmod 0644 "${DEB_ROOT}/DEBIAN/control" "${DEB_ROOT}/DEBIAN/conffiles"

echo "[5/5] 打包生成 .deb 安装包..."
dpkg-deb --root-owner-group --build "${DEB_ROOT}" "${DEB_FILE}"
rm -rf "${DEB_ROOT}"

DEB_SIZE="$(du -h "${DEB_FILE}" | cut -f1)"
SHA256="$(sha256sum "${DEB_FILE}" | cut -d' ' -f1)"

echo "========================================================"
echo "🎉 Debian (.deb) 打包完成!"
echo "📦 输出文件: ${DEB_FILE}"
echo "📊 文件大小: ${DEB_SIZE}"
echo "🔒 SHA256:  ${SHA256}"
echo "💡 安装测试: sudo apt install ${DEB_FILE}"
echo "========================================================"
