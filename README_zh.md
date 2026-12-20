# Snowrevery

> 让电脑没有难搜的文件。

[English](README.md) | [简体中文](README_zh.md)

---

Snowrevery 是一个离线本地桌面文档全文检索工具，主打办公文档（Word、Excel、PowerPoint、WPS、永中、ODF、OFD、UOF、XPS、CEBX、iWork、PDF、MHTML 与扫描图片）及压缩归档文件的全文搜索与预览，同时支持纯文本与源代码检索，提供桌面端与命令行两种使用方式。

<p align="center">
  <img src="docs/screenshot.png" alt="Snowrevery 桌面检索界面" width="880">
</p>

---

## 核心设计

各核心模块的设计原因、取舍思路与源码位置见 [技术设计简述](docs/tech/README.md)。

---

## 系统架构

```mermaid
flowchart TD
    subgraph Client ["交互层"]
        GUI["snowrevery-gui"]
        CLI["snowrevery-cli"]
    end

    subgraph Service ["snowrevery-service"]
        Pipeline["IndexPipeline"]
        Search["SearchCoordinator & NameIndex"]
        Orch["IndexOrchestrator & ArchiveIndexRunner"]
        Watch["WatchEngine (efsw)"]
        Guard["WorkerGuard"]
        Queue["AsyncWriteQueue"]

        Pipeline --> Search
        Pipeline --> Orch
        Orch --> Watch
        Orch --> Guard
        Orch --> Queue
    end

    subgraph Worker ["snowrevery-worker"]
        Parser["ParserRouter (L1 / L2 / L3 OCR)"]
        Archive["ArchiveReader (LibArchive)"]
    end

    subgraph Storage ["snowrevery-storage & common"]
        IStore["IStorageEngine"]
        Engine["StorageEngine (SQLite3MC + Zstd)"]
        Infra["ReaderConnectionPool | DAT+mmap | MachineKeyProvider"]
        IStore -.-> Engine
        Engine --> Infra
    end

    GUI --> Pipeline
    GUI --> Search
    CLI --> Pipeline
    CLI --> Search
    CLI --> Engine
    Search --> IStore
    Queue --> IStore
    Guard <-->|"Cap'n Proto IPC"| Worker
```

---

## 支持格式

| 类别 | 常见扩展名 | 提取方式 |
| :--- | :--- | :--- |
| **办公、电子公文与邮件** | `.docx`/`.docm`/模板、`.xlsx`/`.xlsm`/`.xlsb`、`.pptx`/`.pptm`、`.doc`/`.xls`/`.ppt`、`.wps`/`.et`/`.dps`、`.eid`/`.eis`/`.eip`、`.ofd`、`.uof`/`.uot`/`.uos`/`.uop`、`.xps`/`.oxps`、`.cebx`、`.odt`/`.ods`/`.odp`/`.odg`/`.fod*`、`.pages`/`.numbers`/`.key`、`.xml`（Office XML）、`.rtf`、`.eml`、`.mhtml`/`.mht`、`.pdf` | L2 DocToText (`v5.1.8`)（含扫描 OCR、UOF 加密检测与内嵌压缩包内存回调） |
| **图像与矢量图** *（按需勾选）* | `.png`、`.jpg`、`.jpeg`、`.webp`、`.bmp`、`.dib`、`.tiff`、`.tif`、`.jfif`、`.gif`、`.fit`、`.fits`、`.pix`、`.pnm`、`.svg` | L3 PP-OCRv6（默认开启 360° 方向与倒置纠偏）+ SVG 文本提取 |
| **压缩归档** *（默认关闭）* | `.zip`、`.tar`、`.rar`（RAR4/RAR5）、`.7z`、`.iso`、`.gz`/`.tgz`、`.bz2`/`.tbz2`/`.bz`、`.xz`/`.txz`、`.lzma`/`.lz`/`.z`；另提供可选开发包归档：`.jar`、`.war`、`.ear`、`.a`、`.ar` | LibArchive 内存流式遍历（最高支持 10 层嵌套）+ L1/L2/L3 路由 |
| **纯文本与源代码** | `.txt`、`.md`、`.log`、`.csv`、`.json`、`.xml`、`.html`/`.htm`、`.c`、`.cpp`、`.py`、`.go`、`.rs`、`.ts`、`.sh` 等 | L1 流式读取 + uchardet 编码识别 |

---

## 检索模式与 FTS5 语法

支持三种检索模式：
- **hybrid**（桌面端默认）：融合文件名匹配（精确/前缀/子串）与 FTS5 全文检索结果。
- **fts**（命令行默认）：检索 FTS5 倒排索引并按 BM25 排序。
- **filename**：仅检索内存文件名索引（不区分大小写的精确、前缀与子串匹配）。

| 语法 | 示例 | 说明 |
| :--- | :--- | :--- |
| 词项与中文 | 季度 报告、分布式检索 | 空格为隐式 AND；中文经结巴分词并写入单字同位词 |
| 布尔运算 | 预算 AND (Q3 OR Q4) NOT 草稿 | AND、OR、NOT 必须大写 |
| 前缀 / 短语 | spec*、"财务摘要" | 前缀通配或连续词序精确匹配 |
| 列过滤 | file_name: "报告.docx"、body: 审计 | 限定仅匹配文件名或正文 |
| 邻近检索 | NEAR(合同 条款, 5) | 两词相距不超过 N 个分词 Token（须用英文逗号） |

说明：小写 and/or/not 按普通词处理；含特殊符号（如 C++）触发 FTS5 语法错误时自动回退为字面短语检索。

---

## 命令行使用

检索结果与 JSON 输出到标准输出，进度与诊断信息输出到标准错误。默认与桌面端共用索引配置；若单独通过 --db 指定自定义数据库路径，则会隔离使用独立配置。

```bash
# 全文检索
snowrevery-cli search "合同评审" --limit 10

# 指定 hybrid 模式并输出带摘要的 JSON
snowrevery-cli search "季度报告" --mode hybrid --json --snippet | jq '.results[0]'

# 路径前缀过滤与分页
snowrevery-cli search "摘要" --path "/path/to/documents" --offset 10 --limit 20

# 查看索引统计
snowrevery-cli stats --json

# 添加目录并建立索引
snowrevery-cli index /path/to/documents -v
```

---

## 下载安装

可前往 [GitHub Releases](https://github.com/lilucpp/snowrevery/releases) 获取对应平台安装包，版本变更见 [更新日志](CHANGELOG.md)：

- **Linux（`x86_64` / `arm64`）**：支持 `.deb` 安装包与便携 `.zip` 压缩包，详见 [最新版本下载](https://github.com/lilucpp/snowrevery/releases/latest)。
- **Windows 10 / 11（`x64`）**：支持安装程序与便携压缩包，详见 [最新版本下载](https://github.com/lilucpp/snowrevery/releases/latest)（因依赖 ONNX Runtime v1.20.0，暂不支持 Windows 7/8/8.1）。

---

## 源码编译

### 环境要求
- 克隆仓库与子模块（`git clone --recursive`）
- 支持 C++17 的编译器（GCC 8+、Clang 9+ 或 MSYS2 MinGW-w64）及 CMake 3.16+
- 依赖：Cap'n Proto、uchardet、zlib、libxml2、libiconv、liblzma、OpenCV、libarchive（或使用预编译静态包）、Boost (nowide)，以及 Qt5（Core、Gui、Widgets、Network，仅 BUILD_GUI=ON 时需要）

### CMake 选项

| 选项 | 默认值 | 说明 |
| :--- | :--- | :--- |
| BUILD_GUI | ON | 构建桌面客户端、排版库与 Qt 测试；设为 OFF 可构建无 Qt 依赖的命令行与核心库 |
| BUILD_TESTS | ON | 构建 CTest / GoogleTest 测试集 |
| BUILD_TOOLS | OFF | 构建截图辅助工具（依赖 BUILD_GUI=ON） |
| ENABLE_SANITY | OFF | 开启 ASan 与 UBSan |

### Linux

```bash
# 完整桌面端 + 命令行构建
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure

# 纯命令行无头构建（无需 Qt5）
cmake -B build_headless -DCMAKE_BUILD_TYPE=Release -DBUILD_GUI=OFF
cmake --build build_headless -j$(nproc)
```

### Windows（MSYS2 MINGW64）

```bash
pacman -S --noconfirm \
  git base-devel mingw-w64-x86_64-toolchain mingw-w64-x86_64-cmake \
  mingw-w64-x86_64-ninja mingw-w64-x86_64-qt5-base mingw-w64-x86_64-capnproto \
  mingw-w64-x86_64-opencv mingw-w64-x86_64-libxml2 mingw-w64-x86_64-libiconv \
  mingw-w64-x86_64-zlib mingw-w64-x86_64-uchardet mingw-w64-x86_64-boost

cmake -B build -G "Ninja" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure
```

---

## 常见问题 (FAQ)

- **为什么压缩包（.zip / .7z / .rar / .jar 等）默认搜索不到？**
  为避免首次全量索引时解包大型归档造成耗时过长，压缩格式（含可选 `.jar`/`.war`/`.ear`/`.a`/`.ar`）默认未勾选。可在桌面端设置页勾选对应归档扩展名后重新扫描（支持最高 10 层压缩嵌套及文档内嵌压缩包内存解析）。
- **为什么部分图片或扫描版 PDF 无法搜出文字？**
  请先在设置中确认已启用对应图片格式或文档内嵌图 OCR 选项；此外，短边低于 120px 的小图标、极端长宽比图片、纯色图以及超过像素或体积上限（默认单文件 `64 MB`）的图片会被预过滤跳过；旋转 `90°`/`180°`/`270°` 的扫描件默认已自动纠偏识别。
- **把索引数据库拷贝到另一台电脑为什么打不开？**
  数据库密钥绑定当前宿主机硬件标识，直接跨机拷贝无法解密。可在新电脑重新建立索引，或通过命令行 --key 参数显式指定密钥打开。
- **为什么代码、配置和 Markdown 文件没有用 Knuth-Plass 排版显示？**
  为防止重新断行破坏代码缩进、代码块和结构化配置格式，代码、配置与 Markdown 后缀默认在等宽文本视图中显示，并已支持语法高亮（超大文件或超长单行会自动降级为纯文本视图以保证流畅度）。

---

## 开源致谢与协议

Snowrevery 的实现得益于以下开源项目与字体资源：

- **界面与正文排版**：[Qt](https://www.qt.io/)、[libunibreak](https://github.com/adah1972/libunibreak)、[Hyphen](https://github.com/hunspell/hyphen)、[chenshuo/typeset](https://github.com/chenshuo/typeset)、[文渊字体](https://github.com/takushun-wu/WenYuanFonts)、[霞鹜文楷轻便版](https://github.com/lxgw/LxgwWenKai-Lite)
- **存储与分词**：[SQLite3MultipleCiphers](https://github.com/utelle/SQLite3MultipleCiphers)、[SQLiteCpp](https://github.com/SRombauts/SQLiteCpp)、[Zstandard](https://github.com/facebook/zstd)、[CppJieba](https://github.com/yanyiwu/cppjieba)、[Darts-clone](https://github.com/s-yata/darts-clone)
- **文档解析、OCR 与归档**：[DocToText](https://github.com/lilucpp/doctotext)、[libarchive](https://github.com/libarchive/libarchive)、[uchardet](https://gitlab.freedesktop.org/uchardet/uchardet)、[miniz](https://github.com/richgel999/miniz)、[ONNX Runtime](https://github.com/microsoft/onnxruntime)、[OpenCV](https://github.com/opencv/opencv)、[PaddleOCR](https://github.com/PaddlePaddle/PaddleOCR)、[stb](https://github.com/nothings/stb)
- **IPC、监听与基础库**：[Cap'n Proto](https://github.com/capnproto/capnproto)、[efsw](https://github.com/SpartanJ/efsw)、[subprocess.h](https://github.com/sheredom/subprocess.h)、[spdlog](https://github.com/gabime/spdlog)、[nlohmann/json](https://github.com/nlohmann/json)、[utfcpp](https://github.com/nemtrif/utfcpp)、[Boost.Nowide](https://github.com/boostorg/nowide)、[GoogleTest](https://github.com/google/googletest)

本项目基于 Apache-2.0 License 开源。
