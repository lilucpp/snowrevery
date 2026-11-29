// Copyright 2026 SoEasy Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#ifndef SOEASY_SRC_COMMON_APP_PATHS_H_
#define SOEASY_SRC_COMMON_APP_PATHS_H_

#include <filesystem>
#include <string>

namespace soeasy::common {

/**
 * @brief Shared application path resolution across GUI, CLI, and core services.
 *
 * Ensures soeasy-gui and soeasy-cli share a single persistent AppData directory,
 * config.json, encrypted SQLite3MC database, Jieba dictionary directory, and
 * worker binary lookup order.
 */
class AppPaths {
 public:
  static std::string ResolveAppDataDir();
  static std::string ResolveConfigPath(const std::string &app_data_dir);
  static std::string ResolveDatabasePath(const std::string &app_data_dir);
  static std::filesystem::path ResolveExecutableDir();
  static std::string FindDefaultDictDir();
  static bool IsValidDictDir(const std::string &dir_path);
  static std::string FindDefaultWorkerBinary();
};

}  // namespace soeasy::common

#endif  // SOEASY_SRC_COMMON_APP_PATHS_H_
