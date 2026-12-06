// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#ifndef SNOWREVERY_SRC_COMMON_APP_PATHS_H_
#define SNOWREVERY_SRC_COMMON_APP_PATHS_H_

#include <filesystem>
#include <string>
#include <vector>

namespace snowrevery::common {

/**
 * @brief Shared application path resolution across GUI, CLI, and core services.
 *
 * Ensures snowrevery-gui and snowrevery-cli share a single persistent AppData directory,
 * config.json, encrypted SQLite3MC database, Jieba dictionary directory, and
 * worker binary lookup order.
 */
class AppPaths {
 public:
  static std::string ResolveAppDataDir();
  static std::string ResolveConfigPath(const std::string &app_data_dir);
  static std::string ResolveDatabasePath(const std::string &app_data_dir);
  static std::filesystem::path ResolveExecutableDir();
  static std::vector<std::string> ResolveDefaultIndexedDirectories();
  static std::vector<std::string> ResolvePosixDefaultIndexedDirectories(const std::string &home_dir,
                                                                        const std::string &xdg_config_home,
                                                                        const std::string &xdg_documents_env = "",
                                                                        const std::string &xdg_desktop_env = "",
                                                                        const std::string &xdg_download_env = "");
  static std::string FindDefaultDictDir();
  static bool IsValidDictDir(const std::string &dir_path);
  static std::string FindDefaultWorkerBinary();
};

}  // namespace snowrevery::common

#endif  // SNOWREVERY_SRC_COMMON_APP_PATHS_H_
