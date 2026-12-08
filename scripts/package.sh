#!/usr/bin/env bash
# Copyright 2026 Snowrevery Team. All rights reserved.
# One-click packaging script for Snowrevery Desktop Search Engine.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

UNAME_M="$(uname -m)"
case "${UNAME_M}" in
    aarch64|arm64)
        DEFAULT_PLATFORM="linux-arm64"
        ;;
    x86_64|amd64|AMD64)
        DEFAULT_PLATFORM="linux-x86_64"
        ;;
    *)
        echo "Unsupported Linux architecture: ${UNAME_M}" >&2
        exit 1
        ;;
esac

RAW_TAG="$(git -C "${PROJECT_ROOT}" describe --tags --match 'v*' --abbrev=0 2>/dev/null || true)"
VERSION="${1:-${VERSION:-${RAW_TAG#v}}}"
VERSION="${VERSION:-0.5.1}"
PLATFORM="${TARGET_PLATFORM:-${TARGET_ARCH:-${DEFAULT_PLATFORM}}}"
case "${PLATFORM}" in
    linux-arm64)
        QT_MULTIARCH_TRIPLE="aarch64-linux-gnu"
        ;;
    linux-x86_64)
        QT_MULTIARCH_TRIPLE="x86_64-linux-gnu"
        ;;
    *)
        echo "Unsupported target platform: ${PLATFORM}" >&2
        exit 1
        ;;
esac
DIST_NAME="snowrevery-v${VERSION}-${PLATFORM}"
BUILD_DIR="${PROJECT_ROOT}/build_package"
DIST_DIR="${PROJECT_ROOT}/dist"
STAGE_DIR="${DIST_DIR}/${DIST_NAME}"
ZIP_FILE="${DIST_DIR}/${DIST_NAME}.zip"

# 检测并自动优先使用高效的 Ninja 构建系统
CMAKE_GEN_ARGS=()
DESIRED_GENERATOR="Unix Makefiles"
if command -v ninja >/dev/null 2>&1; then
    CMAKE_GEN_ARGS=(-G "Ninja")
    DESIRED_GENERATOR="Ninja"
fi

# 若已有缓存的生成器与当前期望生成器不一致，自动清理重建避免 CMake 报错
if [ -f "${BUILD_DIR}/CMakeCache.txt" ]; then
    CACHED_GENERATOR="$(grep -m1 '^CMAKE_GENERATOR:INTERNAL=' "${BUILD_DIR}/CMakeCache.txt" | cut -d= -f2- || true)"
    if [ -n "${CACHED_GENERATOR}" ] && [ "${CACHED_GENERATOR}" != "${DESIRED_GENERATOR}" ]; then
        echo "[CMake] 检测到生成器变更 (${CACHED_GENERATOR} -> ${DESIRED_GENERATOR})，自动清理 ${BUILD_DIR}..."
        rm -rf "${BUILD_DIR}"
    fi
fi

echo "========================================================"
echo "   Snowrevery 桌面搜索引擎一键打包系统"
echo "   版本: ${VERSION}  |  平台: ${PLATFORM}"
echo "========================================================"

# 0. 检查并同步 Git Submodule
if [ ! -f "${PROJECT_ROOT}/third_party/zstd/build/cmake/CMakeLists.txt" ] || [ ! -f "${PROJECT_ROOT}/third_party/efsw/CMakeLists.txt" ]; then
    echo "[Submodule] 检测到子模组未初始化，正在拉取 Git Submodule..."
    git -C "${PROJECT_ROOT}" submodule update --init --recursive
fi

# 1. 编译 Release 版本二进制 (不编译或运行测试用例，与开发测试 build 隔离增量缓存)
echo "[1/6] 编译最新 Release 版本二进制..."
cmake -B "${BUILD_DIR}" -S "${PROJECT_ROOT}" "${CMAKE_GEN_ARGS[@]}" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=OFF
cmake --build "${BUILD_DIR}" --target snowrevery-gui snowrevery-worker snowrevery-cli build_dat_dict -j$(nproc 2>/dev/null || echo 8)

# 2. 准备打包目录结构
echo "[2/6] 清理并构建分发目录结构..."
rm -rf "${STAGE_DIR}" "${ZIP_FILE}"
mkdir -p "${STAGE_DIR}/bin"
mkdir -p "${STAGE_DIR}/lib"
mkdir -p "${STAGE_DIR}/plugins/platforms"
mkdir -p "${STAGE_DIR}/dict"

# 3. 收集主可执行程序、命令行工具与工作沙箱程序
echo "[3/6] 收集可执行程序..."
cp -p "${BUILD_DIR}/snowrevery-gui" "${STAGE_DIR}/bin/"
cp -p "${BUILD_DIR}/snowrevery-worker" "${STAGE_DIR}/bin/"
cp -p "${BUILD_DIR}/snowrevery-cli" "${STAGE_DIR}/bin/"
chmod +x "${STAGE_DIR}/bin/"*

# 4. 收集核心运行时依赖库 (仅收集 .so 动态库与符号链接，剔除 .a 静态库)
echo "[4/6] 收集动态链接库与 Qt 平台插件..."
CAPNP_LIB="${PROJECT_ROOT}/third_party/capnproto/${PLATFORM}/lib"
UCHARDET_LIB="${PROJECT_ROOT}/third_party/uchardet/${PLATFORM}/lib"
if ! ls "${CAPNP_LIB}"/libcapnp*.so* >/dev/null 2>&1 || ! ls "${CAPNP_LIB}"/libkj*.so* >/dev/null 2>&1; then
  echo "Error: Missing required CapnProto/KJ runtime libraries for ${PLATFORM} in ${CAPNP_LIB}" >&2
  exit 1
fi
if ! ls "${UCHARDET_LIB}"/libuchardet*.so* >/dev/null 2>&1; then
  echo "Error: Missing required uchardet runtime libraries for ${PLATFORM} in ${UCHARDET_LIB}" >&2
  exit 1
fi
cp -d "${CAPNP_LIB}"/libcapnp*.so* "${STAGE_DIR}/lib/"
cp -d "${CAPNP_LIB}"/libkj*.so* "${STAGE_DIR}/lib/"
cp -d "${UCHARDET_LIB}"/libuchardet*.so* "${STAGE_DIR}/lib/"

# 收集 DocToText 及其依赖运行库
DT_LIB="${PROJECT_ROOT}/third_party/doctotext/lib"
if ! ls "${DT_LIB}"/libdoctotext*.so* >/dev/null 2>&1; then
  echo "Error: Missing libdoctotext*.so* in ${DT_LIB}" >&2
  exit 1
fi
cp -d "${DT_LIB}"/libdoctotext*.so* "${STAGE_DIR}/lib/"
cp -d "${DT_LIB}"/libwv2*.so* "${STAGE_DIR}/lib/" 2>/dev/null || true
cp -d "${DT_LIB}"/libhtmlcxx*.so* "${STAGE_DIR}/lib/" 2>/dev/null || true
cp -d "${DT_LIB}"/libmimetic*.so* "${STAGE_DIR}/lib/" 2>/dev/null || true
cp -d "${DT_LIB}"/libcharsetdetect*.so* "${STAGE_DIR}/lib/" 2>/dev/null || true

# 收集 ONNX Runtime 运行库 (按平台严格定位目录，禁止回退)
ORT_LIB="${PROJECT_ROOT}/third_party/onnxruntime/lib/${PLATFORM}"
if ! ls "${ORT_LIB}"/libonnxruntime*.so* >/dev/null 2>&1; then
  echo "Error: Missing ONNX Runtime shared libraries for ${PLATFORM} in ${ORT_LIB}" >&2
  exit 1
fi
cp -d "${ORT_LIB}"/libonnxruntime*.so* "${STAGE_DIR}/lib/"

# 收集 Qt5 xcb 平台插件与 imageformats 图标解析插件
mkdir -p "${STAGE_DIR}/plugins/imageformats"
QT_PLUGIN_ROOT=""
for _qt_cand in "/usr/lib/${QT_MULTIARCH_TRIPLE}/qt5/plugins" "/usr/lib64/qt5/plugins"; do
  if [ -f "${_qt_cand}/platforms/libqxcb.so" ]; then
    QT_PLUGIN_ROOT="${_qt_cand}"
    break
  fi
done
if [ -n "${QT_PLUGIN_ROOT}" ]; then
  cp -p "${QT_PLUGIN_ROOT}/platforms/libqxcb.so" "${STAGE_DIR}/plugins/platforms/"
  cp -p "${QT_PLUGIN_ROOT}/imageformats/libqico.so" "${STAGE_DIR}/plugins/imageformats/" 2>/dev/null || true
  cp -p "${QT_PLUGIN_ROOT}/imageformats/libqjpeg.so" "${STAGE_DIR}/plugins/imageformats/" 2>/dev/null || true
fi

# 5. 收集词典与 OCR 模型文件
echo "[5/6] 收集结巴词典、PP-OCRv6 模型与启动引导脚本..."
if [ ! -f "${PROJECT_ROOT}/third_party/cppjieba/dict/jieba_dat.bin" ]; then
  if [ ! -f "${BUILD_DIR}/build_dat_dict" ]; then
    echo "[Dict] 正在编译 build_dat_dict 词典构建工具..."
    cmake --build "${BUILD_DIR}" --target build_dat_dict -j$(nproc 2>/dev/null || echo 4)
  fi
  echo "[Dict] 正在将结巴词典预编译为双数组字典树 (DAT)..."
  "${BUILD_DIR}/build_dat_dict" "${PROJECT_ROOT}/third_party/cppjieba/dict/jieba.dict.utf8" "${PROJECT_ROOT}/third_party/cppjieba/dict/jieba_dat.bin"
fi
# 仅打包运行时必需的 jieba_dat.bin (7.2MB)、hmm_model.utf8 (47KB) 与 user.dict.utf8
# 剔除无用的 jieba.dict.utf8 (5.2MB) 与 idf.utf8 (3.4MB)，包体积直接瘦身 8.6MB!
cp -p "${PROJECT_ROOT}/third_party/cppjieba/dict/jieba_dat.bin" "${STAGE_DIR}/dict/"
cp -p "${PROJECT_ROOT}/third_party/cppjieba/dict/hmm_model.utf8" "${STAGE_DIR}/dict/"
cp -p "${PROJECT_ROOT}/third_party/cppjieba/dict/user.dict.utf8" "${STAGE_DIR}/dict/" 2>/dev/null || touch "${STAGE_DIR}/dict/user.dict.utf8"
cp -p "${PROJECT_ROOT}/third_party/hyphen/hyph_en_US.dic" "${STAGE_DIR}/dict/"
mkdir -p "${STAGE_DIR}/fonts"
cp -p "${PROJECT_ROOT}/resources/fonts/"*.otf "${STAGE_DIR}/fonts/" 2>/dev/null || true
cp -p "${PROJECT_ROOT}/resources/fonts/"*.ttf "${STAGE_DIR}/fonts/" 2>/dev/null || true
cp -p "${PROJECT_ROOT}/resources/fonts/"*.txt "${STAGE_DIR}/fonts/" 2>/dev/null || true
cp -p "${PROJECT_ROOT}/resources/fonts/"*.md "${STAGE_DIR}/fonts/" 2>/dev/null || true
mkdir -p "${STAGE_DIR}/models"
cp -rp "${PROJECT_ROOT}/models/ppocr_v6" "${STAGE_DIR}/models/"
cp -p "${PROJECT_ROOT}/README.md" "${STAGE_DIR}/"
mkdir -p "${STAGE_DIR}/icons"
cp -rp "${PROJECT_ROOT}/resources/icons/"* "${STAGE_DIR}/icons/" 2>/dev/null || true

# 创建启动引导脚本 run.sh
cat << 'EOF' > "${STAGE_DIR}/run.sh"
#!/usr/bin/env bash
# Snowrevery 独立启动引导脚本
APP_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

export LD_LIBRARY_PATH="${APP_DIR}/lib:${APP_DIR}/bin:${LD_LIBRARY_PATH:-}"
if [ ! -f "/usr/lib/x86_64-linux-gnu/qt5/plugins/platforms/libqxcb.so" ] && \
   [ ! -f "/usr/lib/aarch64-linux-gnu/qt5/plugins/platforms/libqxcb.so" ] && \
   [ ! -f "/usr/lib64/qt5/plugins/platforms/libqxcb.so" ] && \
   [ -d "${APP_DIR}/plugins" ]; then
  export QT_PLUGIN_PATH="${APP_DIR}/plugins:${QT_PLUGIN_PATH:-}"
  export QT_QPA_PLATFORM_PLUGIN_PATH="${APP_DIR}/plugins/platforms:${QT_QPA_PLATFORM_PLUGIN_PATH:-}"
fi

exec "${APP_DIR}/bin/snowrevery-gui" --dict "${APP_DIR}/dict" --worker "${APP_DIR}/bin/snowrevery-worker" "$@"
EOF
chmod +x "${STAGE_DIR}/run.sh"

# 创建根目录可执行软链接与桌面启动项 (支持在解压目录双击或安装桌面菜单)
ln -sf bin/snowrevery-gui "${STAGE_DIR}/snowrevery-gui"
ln -sf bin/snowrevery-gui "${STAGE_DIR}/snowrevery"
ln -sf bin/snowrevery-cli "${STAGE_DIR}/snowrevery-cli"

cat << 'EOF' > "${STAGE_DIR}/Snowrevery.desktop"
[Desktop Entry]
Version=1.0
Type=Application
Name=Snowrevery
GenericName=Desktop Full-Text Search
Comment=Snowrevery Desktop Search Engine - 让电脑没有难搜的文件
Exec=sh -c "exec \"\\$(dirname \"\\$1\")/run.sh\"" _ %k
Icon=snowrevery
Terminal=false
Categories=Utility;
StartupNotify=true
StartupWMClass=snowrevery-gui
EOF
chmod +x "${STAGE_DIR}/Snowrevery.desktop"

# 提供便携包一键安装/卸载用户桌面菜单快捷方式脚本 (使用绝对路径写入 ~/.local/share/applications)
cat << 'EOF' > "${STAGE_DIR}/install-desktop.sh"
#!/usr/bin/env bash
set -euo pipefail
APP_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
APP_MENU_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
mkdir -p "${APP_MENU_DIR}"
cat << DESKTOP > "${APP_MENU_DIR}/snowrevery.desktop"
[Desktop Entry]
Version=1.0
Type=Application
Name=Snowrevery
GenericName=Desktop Full-Text Search
Comment=Snowrevery Desktop Search Engine - 让电脑没有难搜的文件
Exec=${APP_DIR}/run.sh %F
Icon=${APP_DIR}/icons/snowrevery.png
Terminal=false
Categories=Utility;
StartupNotify=true
StartupWMClass=snowrevery-gui
DESKTOP
chmod 0644 "${APP_MENU_DIR}/snowrevery.desktop"
command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database -q "${APP_MENU_DIR}" || true
echo "Installed desktop shortcut to ${APP_MENU_DIR}/snowrevery.desktop"
EOF
chmod +x "${STAGE_DIR}/install-desktop.sh"

# 创建命令行版本快速查询引导脚本 snowrevery-cli.sh 与 snowrevery-worker.sh
cat << 'EOF' > "${STAGE_DIR}/snowrevery-cli.sh"
#!/usr/bin/env bash
APP_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export LD_LIBRARY_PATH="${APP_DIR}/lib:${LD_LIBRARY_PATH:-}"
exec "${APP_DIR}/bin/snowrevery-cli" --dict "${APP_DIR}/dict" "$@"
EOF
chmod +x "${STAGE_DIR}/snowrevery-cli.sh"

cat << 'EOF' > "${STAGE_DIR}/snowrevery-worker.sh"
#!/usr/bin/env bash
APP_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export LD_LIBRARY_PATH="${APP_DIR}/lib:${LD_LIBRARY_PATH:-}"
exec "${APP_DIR}/bin/snowrevery-worker" "$@"
EOF
chmod +x "${STAGE_DIR}/snowrevery-worker.sh"

# 6. 打包生成独立 zip 归档 (保留符号链接，避免重复拷贝可执行文件并确保 /proc/self/exe 指向 bin/)
echo "[6/6] 生成独立 ZIP 压缩分发包..."
cd "${DIST_DIR}"
zip -r -y -q "${ZIP_FILE}" "${DIST_NAME}"
cd "${PROJECT_ROOT}"

ZIP_SIZE=$(du -h "${ZIP_FILE}" | cut -f1)
SHA256=$(sha256sum "${ZIP_FILE}" | cut -d' ' -f1)

echo "========================================================"
echo "🎉 打包完成!"
echo "📦 输出文件: ${ZIP_FILE}"
echo "📊 文件大小: ${ZIP_SIZE}"
echo "🔒 SHA256:  ${SHA256}"
echo "========================================================"
