// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#ifndef SNOWREVERY_TESTS_TEST_HELPER_H_
#define SNOWREVERY_TESTS_TEST_HELPER_H_

#include <filesystem>
#include <string>
#include <vector>

namespace snowrevery {
namespace test {

#ifndef _WIN32
#include <unistd.h>
inline int GetProcessIdCompat() {
  return getpid();
}
inline std::filesystem::path GetExecutableDir() {
  std::error_code ec;
  auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (!ec && !p.empty()) {
    return p.parent_path();
  }
  return std::filesystem::current_path();
}
#else
#include <process.h>
#include <windows.h>
inline int GetProcessIdCompat() {
  return _getpid();
}
inline std::filesystem::path GetExecutableDir() {
  char path[MAX_PATH];
  GetModuleFileNameA(NULL, path, MAX_PATH);
  return std::filesystem::path(path).parent_path();
}
#endif

inline std::filesystem::path GetTestTempPath(const std::string &sub_name = "") {
  std::filesystem::path p = std::filesystem::temp_directory_path();
  if (!sub_name.empty()) {
    p /= sub_name;
  }
  std::string s = p.string();
  for (char &c : s) {
    if (c == '\\') c = '/';
  }
  return std::filesystem::path(s);
}

inline std::filesystem::path GetProjectRootDir() {
#ifdef SNOWREVERY_PROJECT_ROOT_DIR
  if (std::filesystem::exists(std::filesystem::path(SNOWREVERY_PROJECT_ROOT_DIR) / "CMakeLists.txt")) {
    return std::filesystem::path(SNOWREVERY_PROJECT_ROOT_DIR);
  }
#endif
  auto exe_dir = GetExecutableDir();
  // Typical CMake build layout: <project_root>/build/<test_executable>
  if (std::filesystem::exists(exe_dir.parent_path() / "CMakeLists.txt")) {
    return exe_dir.parent_path();
  }
  if (std::filesystem::exists(exe_dir / "CMakeLists.txt")) {
    return exe_dir;
  }
  return std::filesystem::current_path();
}

inline std::string FindDictDir() {
  auto root = GetProjectRootDir();
  auto exe_dir = GetExecutableDir();
  std::vector<std::filesystem::path> candidates = {root / "third_party/cppjieba/dict", exe_dir / "dict",
                                                   exe_dir / "../dict", "/usr/local/share/snowrevery/dict",
                                                   "/usr/share/snowrevery/dict"};
  for (const auto &c : candidates) {
    if (std::filesystem::exists(c / "jieba.dict.utf8")) {
      return c.string();
    }
  }
  return (root / "third_party/cppjieba/dict").string();
}

inline std::string FindWorkerBin() {
  auto root = GetProjectRootDir();
  auto exe_dir = GetExecutableDir();
#ifdef _WIN32
  const std::string bin_name = "snowrevery-worker.exe";
#else
  const std::string bin_name = "snowrevery-worker";
#endif
  std::vector<std::filesystem::path> candidates = {
      exe_dir / bin_name,
      root / "build" / bin_name,
      root / "build_test" / bin_name,
      exe_dir / "bin" / bin_name,
      exe_dir / ".." / "bin" / bin_name
  };
  for (const auto &c : candidates) {
    if (std::filesystem::exists(c)) {
      return c.string();
    }
  }
  return (exe_dir / bin_name).string();
}

inline std::string FindModelsDir() {
  auto root = GetProjectRootDir();
  auto exe_dir = GetExecutableDir();
  std::vector<std::filesystem::path> candidates = {
      root / "models/ppocr_v6", exe_dir / "models/ppocr_v6", exe_dir / "../models/ppocr_v6",
      "/usr/local/share/snowrevery/models/ppocr_v6", "/usr/share/snowrevery/models/ppocr_v6"};
  for (const auto &c : candidates) {
    if (std::filesystem::exists(c / "PP-OCRv6_tiny_det_onnx/inference.onnx")) {
      return c.string();
    }
  }
  return (root / "models/ppocr_v6").string();
}

inline std::string FindTestDatasetDir() {
  auto root = GetProjectRootDir();
  std::vector<std::filesystem::path> candidates = {root.parent_path() / "test_dataset", root / "test_dataset",
                                                   root / "../test_dataset"};
  for (const auto &c : candidates) {
    if (std::filesystem::exists(c)) {
      return c.string();
    }
  }
  return (root.parent_path() / "test_dataset").string();
}

}  // namespace test
}  // namespace snowrevery

#endif  // SNOWREVERY_TESTS_TEST_HELPER_H_
