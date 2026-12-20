# Changelog

All notable changes to Snowrevery (formerly SoEasy) are documented in this file.

## [v0.5.2] - 2026-12-20

### Document Formats & DocToText v5.1.8 Integration
- **National Electronic Documents & Fixed Layouts**: Added full parsing, icon badges, i18n labels, and embedded image OCR for **OFD** (`.ofd`), **UOF** (`.uof`, `.uot`, `.uos`, `.uop` & templates, including UOF 1.x Base64 attachment/image extraction and SM3/SM4 encrypted-UOF detection via DocToText `v5.1.8`), **XPS / OpenXPS** (`.xps`, `.oxps`), and Founder Apabi **CEBX** (`.cebx`).
- **Expanded Office, Yozo, Office XML & MHTML**: Added 21 Office/WPS/ODF macro and template extensions (`.docm`, `.xlsm`, `.pptm`, `.dot`/`.dotx`/`.dotm`, `.xlt`/`.xltx`/`.xltm`, `.pot`/`.potx`/`.potm`, `.pps`/`.ppsx`/`.ppsm`, `.ott`/`.ots`/`.otp`, `.wpt`/`.ett`/`.dpt`), Yozo Office (`.eid`, `.eis`, `.eip`), **Office XML** (`.xml` routing + L1 XML fallback), and **MHTML / MHT** plus Word companion `.htm` (`.files/oledata.mso`) parsing backed by static, lock-free thread-safe `mimetic 0.9.8` (removing external `libmimetic.so` dependency).

### Deep Archives & Embedded Extraction
- **Document-Embedded Archive Callback**: Enabled reentrant in-memory extraction for archives embedded inside Office/PDF/OFD/UOF documents via DocToText's `archive_parser_callback` + LibArchive.
- **Extended Archive Formats & Depth=10**: Raised archive nesting limit from `5` to `10` (`max_depth=10`), added `.iso`, `.bz`/`.tbz`, `.lz`/`.tlz`, `.tzma`, `.z`, and added a standalone opt-in developer archive category (`.jar`, `.war`, `.ear`, `.a`, `.ar`).
- **Default Size Ceiling**: Raised `IndexConfig::kDefaultMaxFileSize` from `50 MB` to `64 MB` to align with `ImageFilter::StandaloneDefaults()`.

### OCR & Image Pipeline
- **New Raster Formats & PDF JP2**: Added multi-frame `GIF` keyframe deduplication, headerless `DIB`, `FITS` (`.fit`, `.fits`), and `Alias PIX` (`.pix`) decoders, alongside real JPEG 2000 (`JP2`/`J2K` via bundled OpenJPEG in minimal static OpenCV builds).
- **Default 360° Orientation & Upside-Down Recovery**: Enabled `90°`/`270°` vertical-box probing, `180°` Top-3 confidence flip recovery (caching upright probe results), and per-box `180°` low-confidence retry by default in `PPOCRv6Engine`.

### Cross-Platform & CI Fixes
- Fixed Windows `boost::nowide::ifstream` (`OpenIfstream`) type conversion in `PPOCRv6Engine`, removed CI dependency on private external image datasets in `test_image_ocr`, and enforced `clang-format-diff` cleanly.

## [v0.5.1] - 2026-12-08

### Cross-Platform & Packaging
- **Linux `arm64` & Ubuntu 20.04 Compatibility**: Added `linux-arm64` cross-platform build/packaging support, Ubuntu 20.04 container release builds, split `capnproto` and `uchardet` prebuilt sysroot packages, and CMake ONNX Runtime fetcher.
- **Windows App-Local VC++ Runtime Bundling**: Added `.github/workflows/build-vc-redist.yml` to verify and publish official Microsoft x64 CRT DLLs (`vcruntime140.dll`, `vcruntime140_1.dll`, `msvcp140.dll`, `msvcp140_1.dll`) to `third-party-v1`, wired them into Windows CI/packaging (`scripts/package_win64_stage.sh`, `scripts/collect_win64_deps.py`) and NSIS smoke tests so ONNX Runtime runs cleanly on fresh Windows 10/11 installations.

### Desktop & Config Improvements
- **Runtime User Home Directory Resolution**: Resolved default Desktop/Documents/Downloads watch paths dynamically per user runtime environment instead of baking build-host paths, and refactored GUI startup.
- **Default Indexing & Documentation**: Disabled default indexing for raw image/CSS/XML formats cleanly, and updated README FAQ to document syntax highlighting support in code/config/Markdown preview.

## [v0.5.0] - 2026-11-30 (Codename: "Wonderland")

### Rebranding & Release Naming
- **Project Rename (`SoEasy` -> `Snowrevery`)**: Performed a clean-break rename across CMake targets, executables (`snowrevery-gui`, `snowrevery-cli`, `snowrevery-worker`), Cap'n Proto IPC schema (`schema/snowrevery_ipc.capnp` / `snowrevery::ipc`), packaging scripts, NSIS/Debian installers, documentation, and C++ namespaces/macros.
- **Release Codename Series**: Adopted Bandari's official studio album sequence for release codenames, starting with `v0.5.0 "Wonderland"`.
- **Discoverability & Pages SEO**: Added `SoftwareApplication` JSON-LD, Open Graph metadata, canonical URL, `docs/robots.txt`, and `docs/sitemap.xml` to `docs/index.html`.

### CI & Static Analysis Hardening
- **Windows CI Prebuilt Env Fallback**: Updated `.github/workflows/build*.yml` to try `snowrevery-win64-msys2-env.tar.zst` first and fall back to `soeasy-win64-msys2-env.tar.zst` under `win-env-v1`.
- **Static Quality Cleanup**: Resolved all 80 `clang-tidy` `WarningsAsErrors` diagnostics across `src/` (narrowing conversions, multiplication widening, thread-safe errno formatting, `std::optional` checks, branch clones, Cap'n Proto macro semicolons, empty catch logging, and static-init guards) as well as `ast-grep` (`subprocess.h` in archive tests) and `gitleaks-privacy` test path findings.

## [v0.4.6] - 2026-11-26

### Packaging & Installers
- **Linux `.deb` Package (`ubuntu-24.04` / Debian amd64)**: Added `scripts/package_deb.sh` installing into `/opt/soeasy` with desktop integration (`/usr/share/applications/soeasy.desktop`, `/usr/bin/soeasy-gui`, `/usr/bin/soeasy-cli`) and `dpkg-shlibdeps` `split_soname()`-aligned `shlibs.local` rules to prevent private library leakage.
- **Windows x64 NSIS Installer & Portable Zip**: Added `packaging/windows/soeasy.nsi` (Windows 10+ 64-bit enforced, bilingual English / Simplified Chinese prompts, automatic running-instance check, optional per-user data cleanup on uninstall) and flattened staging layout via `scripts/package_win64_stage.sh`.
- **CI End-to-End Smoke Verification**: Added clean-container `ubuntu:24.04` `.deb` install/CLI/Xvfb GUI/purge smoke tests and headless Windows NSIS silent install/CLI/GUI/uninstall smoke tests in `.github/workflows/build.yml`.

### Build & Dependencies
- **Minimal Static OpenCV (`third-party-v1`)**: Added `.github/workflows/build-opencv.yml` to build minimal static OpenCV `4.10.0` (`core`, `imgproc`, `imgcodecs`, bundled JPEG/PNG/TIFF/WebP) for Linux x86_64 and Windows x64, eliminating heavyweight dynamic dependencies (`gdal`, `poppler`, `vtk`, etc.) from release packages while retaining automatic system OpenCV fallback.
- **Unified Version Tracking**: Set `project(soeasy VERSION 0.4.6)` in `CMakeLists.txt`, wired `SOEASY_VERSION` into `soeasy-gui` and `soeasy-cli --version`, and scoped `git describe --match 'v*'` across packaging scripts and CI workflows.

### CLI & OCR Refinements
- **Cross-Platform AppData Alignment**: Aligned `soeasy-cli` default database/config directory resolution with `soeasy-gui` (`~/.local/share/SoEasy` on Linux, `%APPDATA%\SoEasy` on Windows, with legacy path fallback).
- **Unified Supported Image Extensions**: Consolidated supported image OCR extensions in `src/common/format_categories.h` (`png`, `jpg`, `jpeg`, `jfif`, `bmp`, `webp`, `tiff`, `tif`, `svg`, `pnm`, `ppm`, `pgm`), shared across worker parsing, path filtering, timeout selection, GUI icons, and plain-text preview guards; excluded unsupported `gif`/`tga` and logged multi-frame GIF OCR (`stb_image`) as `FEAT-012` in `TODOLIST.md`.

## [v0.4.5] - 2026-11-25

- Normalized Windows `doc_id` and `failed_files` paths across index orchestration and file crawler.
- Hardened Windows CTest teardown across indexing, logging, and GUI smoke tests.
