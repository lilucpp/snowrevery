# Snowrevery

> Make every file searchable on your desktop.

[English](README.md) | [简体中文](README_zh.md)

---

Snowrevery is an offline desktop full-text search tool focused on office documents (Word, Excel, PowerPoint, WPS, Yozo, ODF, OFD, UOF, XPS, CEBX, iWork, PDF, MHTML, and scanned images) and compressed archives, while also supporting plain text and source code. It builds a local encrypted index and provides both a desktop GUI and a command-line interface.

<p align="center">
  <img src="docs/screenshot_en.png" alt="Snowrevery Desktop Search Interface" width="880">
</p>

---

## Core Design

Detailed design rationale and source module locations are documented in [Technical Design Notes](docs/tech/README.md).

---

## Architecture

```mermaid
flowchart TD
    subgraph Client ["Presentation"]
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

## Supported Formats

| Category | Typical Extensions | Extraction Path |
| :--- | :--- | :--- |
| **Office, E-Docs & Mail** | `.docx`/`.docm`/templates, `.xlsx`/`.xlsm`/`.xlsb`, `.pptx`/`.pptm`, `.doc`/`.xls`/`.ppt`, `.wps`/`.et`/`.dps`, `.eid`/`.eis`/`.eip`, `.ofd`, `.uof`/`.uot`/`.uos`/`.uop`, `.xps`/`.oxps`, `.cebx`, `.odt`/`.ods`/`.odp`/`.odg`/`.fod*`, `.pages`/`.numbers`/`.key`, `.xml` (Office XML), `.rtf`, `.eml`, `.mhtml`/`.mht`, `.pdf` | L2 DocToText (`v5.1.8`) (inline OCR, UOF 1.x-3.x / SM4 encryption detection, & embedded-archive callback) |
| **Images & Vector** *(opt-in)* | `.png`, `.jpg`, `.jpeg`, `.webp`, `.bmp`, `.dib`, `.tiff`, `.tif`, `.jfif`, `.gif`, `.fit`, `.fits`, `.pix`, `.pnm`, `.svg` | L3 PP-OCRv6 (default 360° auto-rotate) + SVG text extraction |
| **Archives** *(opt-in)* | `.zip`, `.tar`, `.rar` (RAR4/RAR5), `.7z`, `.iso`, `.gz`/`.tgz`, `.bz2`/`.tbz2`/`.bz`, `.xz`/`.txz`, `.lzma`/`.lz`/`.z`; opt developer packages: `.jar`, `.war`, `.ear`, `.a`, `.ar` | LibArchive in-memory streaming (up to 10 nested levels) + L1/L2/L3 routing |
| **Plain Text & Code** | `.txt`, `.md`, `.log`, `.csv`, `.json`, `.xml`, `.html`/`.htm`, `.c`, `.cpp`, `.py`, `.go`, `.rs`, `.ts`, `.sh`, etc. | L1 stream reader + uchardet encoding detection |

---

## Search Modes & FTS5 Syntax

Three query modes are supported:
- **hybrid** (GUI default): Combines exact/prefix/substring filename matches with FTS5 full-text matches.
- **fts** (CLI default): Queries the FTS5 inverted index ranked by BM25.
- **filename**: Searches the in-memory NameIndex only (case-insensitive exact, prefix, and substring match).

| Syntax | Example | Behavior |
| :--- | :--- | :--- |
| Terms & CJK | quarterly report, 分布式检索 | Space acts as implicit AND; CJK uses Jieba + single-char colocation |
| Boolean | budget AND (q3 OR q4) NOT draft | Operators AND, OR, NOT must be uppercase |
| Prefix / Phrase | spec*, "financial summary" | Prefix wildcard or consecutive token match |
| Column Filter | file_name: "report.docx", body: audit | Restricts match to file_name or body |
| Proximity | NEAR(contract clause, 5) | Within N segmented tokens (ASCII comma required) |

Notes: lowercase and/or/not are treated as normal terms; queries causing FTS5 syntax errors (such as C++) automatically fall back to literal phrase matching.

---

## Command Line Usage

Search results and JSON output write to stdout; progress and diagnostics go to stderr. Desktop and CLI share the default index and directory configuration (passing a custom --db path isolates its configuration unless --config is also specified).

```bash
# Full-text search
snowrevery-cli search "contract" --limit 10

# Hybrid search with JSON output and text snippets
snowrevery-cli search "quarterly" --mode hybrid --json --snippet | jq '.results[0]'

# Path prefix filter and pagination
snowrevery-cli search "summary" --path "/path/to/documents" --offset 10 --limit 20

# Show index statistics
snowrevery-cli stats --json

# Add a directory to indexed folders and scan it
snowrevery-cli index /path/to/documents -v
```

---

## Installation

Prebuilt packages for Linux (`x86_64` / `arm64`) and Windows 10/11 (`x64`) are published on [GitHub Releases](https://github.com/lilucpp/snowrevery/releases), with release notes in [Changelog](CHANGELOG.md):

- **Linux (`x86_64` / `arm64`)**: Download the [Debian package (`.deb`) or portable `.zip` archive](https://github.com/lilucpp/snowrevery/releases/latest).
- **Windows 10 / 11 (`x64`)**: Download the [setup installer or portable archive](https://github.com/lilucpp/snowrevery/releases/latest) (Windows 7/8/8.1 are unsupported due to ONNX Runtime v1.20.0 requirements).

---

## Building from Source

### Prerequisites
- Clone with submodules (`git clone --recursive`)
- C++17 compiler (GCC 8+, Clang 9+, or MSYS2 MinGW-w64) and CMake 3.16+
- Dependencies: Cap'n Proto, uchardet, zlib, libxml2, libiconv, liblzma, OpenCV, libarchive (or prebuilt static archives), Boost (nowide), and Qt5 (Core, Gui, Widgets, Network; required only when BUILD_GUI=ON)

### CMake Options

| Option | Default | Description |
| :--- | :--- | :--- |
| BUILD_GUI | ON | Build desktop GUI, typesetting libs, and Qt tests (OFF for Qt-free CLI and core) |
| BUILD_TESTS | ON | Build CTest / GoogleTest suite |
| BUILD_TOOLS | OFF | Build screenshot helper tools (requires BUILD_GUI=ON) |
| ENABLE_SANITY | OFF | Enable ASan and UBSan |

### Linux

```bash
# Desktop + CLI build
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure

# Headless CLI-only build (no Qt5 required)
cmake -B build_headless -DCMAKE_BUILD_TYPE=Release -DBUILD_GUI=OFF
cmake --build build_headless -j$(nproc)
```

### Windows (MSYS2 MINGW64)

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

## FAQ

- **Why are compressed archives (.zip / .7z / .rar / .jar) not indexed by default?**
  Archive formats (including optional `.jar`/`.war`/`.ear`/`.a`/`.ar` developer packages) are unchecked in the default preset to avoid heavy unpacking on initial scan. Enable the desired archive extensions in Settings and trigger a rescan (supports up to 10 nested archive levels and in-memory document-embedded archives).
- **Why do some images or scanned PDFs yield no text?**
  Check that image formats and embedded-image OCR are enabled in Settings. Icons smaller than 120px, extreme aspect-ratio strips, blank/solid images, and files exceeding `max_file_size` (default `64 MB`) or pixel limits are automatically filtered out; upside-down or 90°/270° rotated scans are auto-corrected by default.
- **Why does copying the database file to another computer fail to open?**
  Index encryption keys are bound to the host machine identifier. Rebuild the index on the target machine or supply the original key explicitly via the CLI --key option.
- **Why do code, config, and Markdown files render in monospace with syntax highlighting instead of Knuth-Plass typesetting?**
  Prose line-breaking is disabled automatically for code, structured config, and Markdown files so indentation and line breaks remain intact, while rendering them in monospace view with built-in syntax highlighting (oversized files or ultra-long single lines automatically fall back to plain text to keep scrolling responsive).

---

## Open Source Acknowledgments & License

Snowrevery builds on the following open-source projects and assets:

- **UI & Typesetting**: [Qt](https://www.qt.io/), [libunibreak](https://github.com/adah1972/libunibreak), [Hyphen](https://github.com/hunspell/hyphen), [chenshuo/typeset](https://github.com/chenshuo/typeset), [WenYuanFonts](https://github.com/takushun-wu/WenYuanFonts), [LXGW WenKai Lite](https://github.com/lxgw/LxgwWenKai-Lite)
- **Storage & Tokenization**: [SQLite3MultipleCiphers](https://github.com/utelle/SQLite3MultipleCiphers), [SQLiteCpp](https://github.com/SRombauts/SQLiteCpp), [Zstandard](https://github.com/facebook/zstd), [CppJieba](https://github.com/yanyiwu/cppjieba), [Darts-clone](https://github.com/s-yata/darts-clone)
- **Parsing, OCR & Archives**: [DocToText](https://github.com/lilucpp/doctotext), [libarchive](https://github.com/libarchive/libarchive), [uchardet](https://gitlab.freedesktop.org/uchardet/uchardet), [miniz](https://github.com/richgel999/miniz), [ONNX Runtime](https://github.com/microsoft/onnxruntime), [OpenCV](https://github.com/opencv/opencv), [PaddleOCR](https://github.com/PaddlePaddle/PaddleOCR), [stb](https://github.com/nothings/stb)
- **IPC, Watching & Utilities**: [Cap'n Proto](https://github.com/capnproto/capnproto), [efsw](https://github.com/SpartanJ/efsw), [subprocess.h](https://github.com/sheredom/subprocess.h), [spdlog](https://github.com/gabime/spdlog), [nlohmann/json](https://github.com/nlohmann/json), [utfcpp](https://github.com/nemtrif/utfcpp), [Boost.Nowide](https://github.com/boostorg/nowide), [GoogleTest](https://github.com/google/googletest)

Distributed under the Apache-2.0 License.
