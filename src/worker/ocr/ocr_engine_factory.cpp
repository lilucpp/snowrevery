// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include "worker/ocr/ocr_engine_factory.h"

#include <filesystem>
#include <vector>

#include "common/logger.h"
#include "worker/ocr/ppocr_v6_engine.h"

namespace snowrevery {
namespace worker {
namespace ocr {

std::unique_ptr<IOcrEngine> OcrEngineFactory::CreateEngine(OcrEngineType type) {
  if (type == OcrEngineType::kPPOCRv6) {
    return std::make_unique<PPOCRv6Engine>();
  }
  return nullptr;
}

std::unique_ptr<IOcrEngine> OcrEngineFactory::CreateDefaultEngine(const std::string &models_base_dir, OcrMode mode,
                                                                  int limit_side_len) {
  std::vector<std::string> candidate_dirs;
  if (!models_base_dir.empty()) {
    candidate_dirs.push_back(models_base_dir);
  }

  // Discover relative to current process executable
  std::error_code ec;
  auto exe_path = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (!ec && !exe_path.empty()) {
    auto exe_dir = exe_path.parent_path();
    candidate_dirs.push_back((exe_dir / "models/ppocr_v6").string());
    candidate_dirs.push_back((exe_dir / "../models/ppocr_v6").string());
    candidate_dirs.push_back((exe_dir / "../../models/ppocr_v6").string());
  }

  candidate_dirs.push_back("models/ppocr_v6");
  candidate_dirs.push_back("./models/ppocr_v6");
  candidate_dirs.push_back("../models/ppocr_v6");
  candidate_dirs.push_back("../../models/ppocr_v6");
  candidate_dirs.push_back("/usr/local/share/snowrevery/models/ppocr_v6");
  candidate_dirs.push_back("/usr/share/snowrevery/models/ppocr_v6");

  std::string found_dir;
  for (const auto &dir : candidate_dirs) {
    if (std::filesystem::exists(dir + "/PP-OCRv6_tiny_det_onnx/inference.onnx")) {
      found_dir = dir;
      break;
    }
  }

  if (found_dir.empty()) {
    LOG_ERROR("[OcrEngineFactory] Could not find PP-OCRv6 models in candidate directories");
    return nullptr;
  }

  auto engine = CreateEngine(OcrEngineType::kPPOCRv6);
  if (!engine) return nullptr;

  OcrConfig config;
  config.det_model_path = found_dir + "/PP-OCRv6_tiny_det_onnx/inference.onnx";
  config.rec_model_path = found_dir + "/PP-OCRv6_tiny_rec_onnx/inference.onnx";
  config.dict_path = found_dir + "/PP-OCRv6_tiny_rec_onnx/chars.txt";
  config.mode = mode;
  config.det_limit_type = DetLimitType::kMax;
  config.limit_side_len = limit_side_len;

  if (!engine->Initialize(config)) {
    LOG_ERROR("[OcrEngineFactory] Failed to initialize PP-OCRv6 engine from '{}'", found_dir);
    return nullptr;
  }

  return engine;
}

}  // namespace ocr
}  // namespace worker
}  // namespace snowrevery
