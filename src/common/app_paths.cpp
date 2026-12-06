// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include "common/app_paths.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// clang-format off
#include <windows.h>
#include <knownfolders.h>
#include <objbase.h>
#include <shlobj.h>
// clang-format on
#include <boost/nowide/cstdlib.hpp>
#else
#include <cstdlib>
#endif

#include <cctype>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "common/encoding_utils.h"

namespace snowrevery::common {

namespace fs = std::filesystem;

namespace {

const char *ReadEnvVar(const char *name) noexcept {
  // Startup-only read-only environment lookup before worker threads spawn.
#ifdef _WIN32
  return boost::nowide::getenv(name);  // NOLINT(concurrency-mt-unsafe)
#else
  return std::getenv(name);  // NOLINT(concurrency-mt-unsafe)
#endif
}

bool ExistsNoThrow(const fs::path &p) {
  std::error_code ec;
  const bool found = fs::exists(p, ec);
  return !ec && found;
}

bool IsDirectoryNoThrow(const fs::path &p) {
  std::error_code ec;
  const bool is_dir = fs::is_directory(p, ec);
  return !ec && is_dir;
}

std::string CanonicalOrOriginalUtf8(const fs::path &p) {
  std::error_code ec;
  const fs::path resolved = fs::weakly_canonical(p, ec);
  return EncodingUtils::PathToUtf8(ec ? p : resolved);
}

std::string TrimAscii(std::string_view sv) {
  size_t begin = 0;
  while (begin < sv.size() && std::isspace(static_cast<unsigned char>(sv[begin])) != 0) {
    ++begin;
  }
  size_t end = sv.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(sv[end - 1])) != 0) {
    --end;
  }
  return std::string(sv.substr(begin, end - begin));
}

bool TryAddSafeDefaultDir(const fs::path &raw_candidate, const fs::path &home_path, std::vector<fs::path> *seen_paths,
                          std::vector<std::string> *out_dirs) {
  if (raw_candidate.empty() || !raw_candidate.is_absolute() || !IsDirectoryNoThrow(raw_candidate)) {
    return false;
  }

  std::error_code ec;
  const fs::path canonical = fs::weakly_canonical(raw_candidate, ec);
  const fs::path effective = ec ? raw_candidate.lexically_normal() : canonical;

  const fs::path root = effective.root_path();
  if (!root.empty()) {
    std::error_code root_ec;
    if (fs::equivalent(effective, root, root_ec) || (!root_ec && effective == root)) {
      return false;
    }
  }

  if (!home_path.empty()) {
    std::error_code home_ec;
    if (fs::equivalent(effective, home_path, home_ec)) {
      return false;
    }
    const fs::path home_canon = fs::weakly_canonical(home_path, home_ec);
    if (!home_ec && effective == home_canon) {
      return false;
    }
  }

  for (const auto &existing : *seen_paths) {
    std::error_code eq_ec;
    if (fs::equivalent(effective, existing, eq_ec) || effective == existing) {
      return true;  // Already present; treat as resolved without duplicating.
    }
  }

  seen_paths->push_back(effective);
  out_dirs->push_back(EncodingUtils::PathToUtf8(effective));
  return true;
}

std::string ExpandXdgUserDirValue(std::string raw_val, const std::string &home_dir) {
  raw_val = TrimAscii(raw_val);
  if (raw_val.size() >= 2 &&
      ((raw_val.front() == '"' && raw_val.back() == '"') || (raw_val.front() == '\'' && raw_val.back() == '\''))) {
    raw_val = raw_val.substr(1, raw_val.size() - 2);
  }
  if (raw_val.empty()) {
    return {};
  }

  auto replace_prefix = [&](std::string_view prefix) {
    if (home_dir.empty() || raw_val.compare(0, prefix.size(), prefix) != 0) {
      return false;
    }
    if (raw_val.size() == prefix.size()) {
      raw_val = home_dir;
      return true;
    }
    if (raw_val[prefix.size()] == '/') {
      const std::string suffix = raw_val.substr(prefix.size());
      if (!home_dir.empty() && home_dir.back() == '/') {
        raw_val = home_dir + suffix.substr(1);
      } else {
        raw_val = home_dir + suffix;
      }
      return true;
    }
    return false;
  };

  if (!replace_prefix("$HOME")) {
    replace_prefix("${HOME}");
  }
  return raw_val;
}

std::unordered_map<std::string, std::string> ParseXdgUserDirsFile(const fs::path &user_dirs_file,
                                                                  const std::string &home_dir) {
  std::unordered_map<std::string, std::string> result;
  auto ifs = EncodingUtils::OpenIfstream(EncodingUtils::PathToUtf8(user_dirs_file), std::ios::in);
  if (!ifs.is_open()) {
    return result;
  }

  std::string line;
  while (std::getline(ifs, line)) {
    const std::string trimmed = TrimAscii(line);
    if (trimmed.empty() || trimmed.front() == '#') {
      continue;
    }
    const size_t eq_pos = trimmed.find('=');
    if (eq_pos == std::string::npos) {
      continue;
    }
    const std::string key = TrimAscii(std::string_view(trimmed).substr(0, eq_pos));
    const std::string val = ExpandXdgUserDirValue(trimmed.substr(eq_pos + 1), home_dir);
    if (!key.empty() && !val.empty()) {
      result[key] = val;
    }
  }
  return result;
}

#ifdef _WIN32
std::string ResolveWindowsKnownFolderUtf8(REFKNOWNFOLDERID folder_id) {
  PWSTR raw_path = nullptr;
  const HRESULT hr = SHGetKnownFolderPath(folder_id, KF_FLAG_DEFAULT, nullptr, &raw_path);
  std::string utf8_path;
  if (SUCCEEDED(hr) && raw_path != nullptr) {
    utf8_path = EncodingUtils::WideToUtf8(raw_path);
  }
  if (raw_path != nullptr) {
    CoTaskMemFree(raw_path);
  }
  return utf8_path;
}
#endif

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
  const fs::path exe_path = fs::read_symlink("/proc/self/exe", ec);
  if (!ec && !exe_path.empty()) {
    return exe_path.parent_path();
  }
#endif
  return {};
}

std::vector<std::string> AppPaths::ResolvePosixDefaultIndexedDirectories(const std::string &home_dir,
                                                                         const std::string &xdg_config_home,
                                                                         const std::string &xdg_documents_env,
                                                                         const std::string &xdg_desktop_env,
                                                                         const std::string &xdg_download_env) {
  std::vector<std::string> dirs;
  std::vector<fs::path> seen;

  const fs::path home_path = home_dir.empty() ? fs::path{} : EncodingUtils::PathFromUtf8(home_dir);
  fs::path user_dirs_file;
  if (!xdg_config_home.empty()) {
    user_dirs_file = EncodingUtils::PathFromUtf8(xdg_config_home) / "user-dirs.dirs";
  } else if (!home_path.empty()) {
    user_dirs_file = home_path / ".config" / "user-dirs.dirs";
  }

  const auto xdg_map = user_dirs_file.empty() ? std::unordered_map<std::string, std::string>{}
                                              : ParseXdgUserDirsFile(user_dirs_file, home_dir);

  auto resolve_category = [&](const std::string &env_override, const char *xdg_key, const char *fallback_en,
                              const char *fallback_zh) {
    if (!env_override.empty() &&
        TryAddSafeDefaultDir(EncodingUtils::PathFromUtf8(env_override), home_path, &seen, &dirs)) {
      return;
    }
    if (auto it = xdg_map.find(xdg_key);
        it != xdg_map.end() && TryAddSafeDefaultDir(EncodingUtils::PathFromUtf8(it->second), home_path, &seen, &dirs)) {
      return;
    }
    if (!home_path.empty()) {
      if (TryAddSafeDefaultDir(home_path / fallback_en, home_path, &seen, &dirs)) {
        return;
      }
      TryAddSafeDefaultDir(home_path / EncodingUtils::PathFromUtf8(fallback_zh), home_path, &seen, &dirs);
    }
  };

  resolve_category(xdg_documents_env, "XDG_DOCUMENTS_DIR", "Documents", "文档");
  resolve_category(xdg_desktop_env, "XDG_DESKTOP_DIR", "Desktop", "桌面");
  resolve_category(xdg_download_env, "XDG_DOWNLOAD_DIR", "Downloads", "下载");
  return dirs;
}

std::vector<std::string> AppPaths::ResolveDefaultIndexedDirectories() {
#ifdef _WIN32
  std::vector<std::string> dirs;
  std::vector<fs::path> seen;

  std::string home_utf8;
  if (const char *profile = ReadEnvVar("USERPROFILE"); profile != nullptr && *profile != '\0') {
    home_utf8 = profile;
  } else {
    const char *drive = ReadEnvVar("HOMEDRIVE");
    const char *path = ReadEnvVar("HOMEPATH");
    if (drive != nullptr && path != nullptr) {
      home_utf8 = std::string(drive) + path;
    }
  }
  const fs::path home_path = home_utf8.empty() ? fs::path{} : EncodingUtils::PathFromUtf8(home_utf8);

  auto resolve_win_folder = [&](REFKNOWNFOLDERID folder_id, const char *fallback_name) {
    const std::string known = ResolveWindowsKnownFolderUtf8(folder_id);
    if (!known.empty() && TryAddSafeDefaultDir(EncodingUtils::PathFromUtf8(known), home_path, &seen, &dirs)) {
      return;
    }
    if (!home_path.empty()) {
      TryAddSafeDefaultDir(home_path / fallback_name, home_path, &seen, &dirs);
    }
  };

  resolve_win_folder(FOLDERID_Documents, "Documents");
  resolve_win_folder(FOLDERID_Desktop, "Desktop");
  resolve_win_folder(FOLDERID_Downloads, "Downloads");
  return dirs;
#else
  auto env_str = [](const char *name) -> std::string {
    const char *v = ReadEnvVar(name);
    return (v != nullptr) ? std::string(v) : std::string{};
  };
  return ResolvePosixDefaultIndexedDirectories(env_str("HOME"), env_str("XDG_CONFIG_HOME"),
                                               env_str("XDG_DOCUMENTS_DIR"), env_str("XDG_DESKTOP_DIR"),
                                               env_str("XDG_DOWNLOAD_DIR"));
#endif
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
