// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include "common/app_paths.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <boost/nowide/cstdlib.hpp>
#include <vector>

#include "common/encoding_utils.h"

namespace snowrevery::common {

namespace fs = std::filesystem;

namespace {

const char *ReadEnvVar(const char *name) noexcept {
  // Startup-only read-only environment lookup before worker threads spawn.
  return boost::nowide::getenv(name);  // NOLINT(concurrency-mt-unsafe)
}

bool ExistsNoThrow(const fs::path &p) {
  std::error_code ec;
  const bool found = fs::exists(p, ec);
  return !ec && found;
}

std::string CanonicalOrOriginalUtf8(const fs::path &p) {
  std::error_code ec;
  fs::path resolved = fs::weakly_canonical(p, ec);
  return EncodingUtils::PathToUtf8(ec ? p : resolved);
}

}  // namespace

std::string AppPaths::ResolveAppDataDir() {
#ifdef _WIN32
  fs::path base_dir;
  if (const char *appdata = ReadEnvVar("APPDATA"); appdata != nullptr && *appdata != '\0') {
    base_dir = EncodingUtils::PathFromUtf8(appdata);
  } else if (const char *profile = ReadEnvVar("USERPROFILE"); profile != nullptr && *profile != '\0') {
    base_dir = EncodingUtils::PathFromUtf8(profile) / "AppData" / "Roaming";
  } else {
    return ".snowrevery";
  }
  const fs::path gui_dir = base_dir / "Snowrevery";
  fs::path legacy_cli_dir;
  if (const char *local_appdata = ReadEnvVar("LOCALAPPDATA"); local_appdata != nullptr && *local_appdata != '\0') {
    legacy_cli_dir = EncodingUtils::PathFromUtf8(local_appdata) / "snowrevery";
  }
  if (!ExistsNoThrow(gui_dir / "snowrevery_index.db") && !ExistsNoThrow(gui_dir / "config.json") &&
      !legacy_cli_dir.empty() && ExistsNoThrow(legacy_cli_dir / "snowrevery_index.db")) {
    return EncodingUtils::PathToUtf8(legacy_cli_dir);
  }
  return EncodingUtils::PathToUtf8(gui_dir);
#else
  fs::path data_root;
  const char *xdg = ReadEnvVar("XDG_DATA_HOME");
  if (xdg != nullptr && *xdg != '\0') {
    data_root = fs::path(xdg);
  } else if (const char *home = ReadEnvVar("HOME"); home != nullptr && *home != '\0') {
    data_root = fs::path(home) / ".local" / "share";
  } else {
    return ".snowrevery";
  }
  const fs::path gui_dir = data_root / "Snowrevery";
  const fs::path legacy_cli_dir = data_root / "snowrevery";
  if (!ExistsNoThrow(gui_dir / "snowrevery_index.db") && !ExistsNoThrow(gui_dir / "config.json") &&
      ExistsNoThrow(legacy_cli_dir / "snowrevery_index.db")) {
    return legacy_cli_dir.string();
  }
  return gui_dir.string();
#endif
}

std::string AppPaths::ResolveConfigPath(const std::string &app_data_dir) {
  return EncodingUtils::PathToUtf8(EncodingUtils::PathFromUtf8(app_data_dir) / "config.json");
}

std::string AppPaths::ResolveDatabasePath(const std::string &app_data_dir) {
  return EncodingUtils::PathToUtf8(EncodingUtils::PathFromUtf8(app_data_dir) / "snowrevery_index.db");
}

fs::path AppPaths::ResolveExecutableDir() {
  std::error_code ec;
#ifdef _WIN32
  std::vector<wchar_t> exe_buf(MAX_PATH);
  while (exe_buf.size() <= 32768) {
    const DWORD len = GetModuleFileNameW(nullptr, exe_buf.data(), static_cast<DWORD>(exe_buf.size()));
    if (len == 0) {
      break;
    }
    if (len < exe_buf.size()) {
      return fs::path(exe_buf.data()).parent_path();
    }
    exe_buf.resize(exe_buf.size() * 2);
  }
#elif defined(__linux__)
  fs::path exe_path = fs::read_symlink("/proc/self/exe", ec);
  if (!ec && !exe_path.empty()) {
    return exe_path.parent_path();
  }
#endif
  return {};
}

bool AppPaths::IsValidDictDir(const std::string &dir_path) {
  if (dir_path.empty()) {
    return false;
  }
  const fs::path p = EncodingUtils::PathFromUtf8(dir_path);
  return ExistsNoThrow(p / "jieba_dat.bin") || ExistsNoThrow(p / "jieba.dict.utf8");
}

std::string AppPaths::FindDefaultDictDir() {
  std::vector<fs::path> candidates;
  const fs::path exe_dir = ResolveExecutableDir();
  if (!exe_dir.empty()) {
    candidates.push_back(exe_dir / "dict");
    candidates.push_back(exe_dir / ".." / "dict");
    candidates.push_back(exe_dir / ".." / "third_party" / "cppjieba" / "dict");
    candidates.push_back(exe_dir / ".." / ".." / "third_party" / "cppjieba" / "dict");
  }

  candidates.emplace_back("/usr/local/share/snowrevery/dict");
  candidates.emplace_back("/usr/share/snowrevery/dict");
  candidates.emplace_back("dict");
  candidates.emplace_back("../dict");
  candidates.emplace_back("third_party/cppjieba/dict");
  candidates.emplace_back("../third_party/cppjieba/dict");

  for (const auto &c : candidates) {
    if (ExistsNoThrow(c / "jieba_dat.bin") || ExistsNoThrow(c / "jieba.dict.utf8")) {
      return CanonicalOrOriginalUtf8(c);
    }
  }
  return "dict";
}

std::string AppPaths::FindDefaultWorkerBinary() {
#ifdef _WIN32
  std::string worker_name = "snowrevery-worker.exe";
#else
  std::string worker_name = "snowrevery-worker";
#endif
  std::vector<fs::path> candidates;
  const fs::path exe_dir = ResolveExecutableDir();
  if (!exe_dir.empty()) {
    candidates.push_back(exe_dir / worker_name);
    candidates.push_back(exe_dir / ".." / "bin" / worker_name);
  }
  candidates.emplace_back(worker_name);
#ifndef _WIN32
  candidates.emplace_back("/opt/snowrevery/bin/" + worker_name);
#endif

  for (const auto &c : candidates) {
    if (ExistsNoThrow(c)) {
      return CanonicalOrOriginalUtf8(c);
    }
  }
  return worker_name;
}

}  // namespace snowrevery::common
