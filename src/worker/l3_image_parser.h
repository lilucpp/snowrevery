// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#ifndef SNOWREVERY_SRC_WORKER_L3_IMAGE_PARSER_H_
#define SNOWREVERY_SRC_WORKER_L3_IMAGE_PARSER_H_

#include <memory>
#include <string>
#include <unordered_set>

#include "worker/idocument_parser.h"
#include "worker/ocr/i_ocr_engine.h"
#include "worker/ocr/image_filter.h"
#include "worker/ocr/ocr_types.h"

namespace snowrevery {
namespace worker {

class L3ImageParser : public IDocumentParser {
 public:
  explicit L3ImageParser(ocr::OcrMode mode = ocr::OcrMode::kNormal, const std::string &models_dir = "");
  ~L3ImageParser() override = default;

  // Disallow copy and assign
  L3ImageParser(const L3ImageParser &) = delete;
  L3ImageParser &operator=(const L3ImageParser &) = delete;

  // IDocumentParser implementation
  bool CanHandle(const ParseContext &ctx) const override { return IsSupported(ctx.ext); }
  bool Parse(const ParseContext &ctx, ExtractedDocument *out_doc) override;
  bool ParseBuffer(const char *raw_bytes, size_t raw_size, const ParseContext &ctx,
                   ExtractedDocument *out_doc) override;
  bool ParseStream(std::istream &stream, const ParseContext &ctx, ExtractedDocument *out_doc) override;
  int Priority() const override { return 30; }
  std::string Name() const override { return "L3ImageParser"; }
  /**
   * @brief Check if file extension is an image format handled by L3ImageParser.
   */
  bool IsSupported(const std::string &ext) const;

  /**
   * @brief Parse an image file into recognized plain text via OCR or XML parsing.
   *
   * @param file_path Canonical filesystem path
   * @param ext File extension in lowercase
   * @param out_utf8_text Output extracted text string
   * @return true on success (or clean skip on filtered icons/blanks), false on fatal read error
   */
  bool Parse(const std::string &file_path, const std::string &ext, std::string *out_utf8_text);

  /**
   * @brief Toggle resource mode between Normal (<=1 thread) and HighPerformance.
   */
  void SetMode(ocr::OcrMode mode);

  /**
   * @brief Parse SVG XML to extract text nodes directly without OCR rasterization.
   */
  static bool ParseSvgText(const std::string &file_path, std::string *out_utf8);

  /**
   * @brief Check and unload OCR engine if idle for specified duration to reclaim RAM.
   */
  void CheckIdleUnload(double idle_seconds = 60.0) override;

  /**
   * @brief Check if the OCR engine model is currently instantiated in memory.
   */
  bool is_ocr_loaded() const { return ocr_engine_ != nullptr; }

  void set_min_effective_chars(size_t min_chars) { min_effective_chars_ = min_chars; }
  size_t min_effective_chars() const { return min_effective_chars_; }

 private:
  bool ParseInternal(const std::string &file_path, const uint8_t *raw_bytes, size_t raw_size, const std::string &ext,
                     std::string *out_utf8_text, std::string *out_error);
  bool RecognizeSingleImage(const std::string &file_path, const cv::Mat &raw_img, std::string *out_utf8_text,
                            std::string *out_error);
  void EnsureOcrEngineLoaded();

  ocr::ImageFilter filter_;
  std::unique_ptr<ocr::IOcrEngine> ocr_engine_;
  ocr::OcrMode mode_ = ocr::OcrMode::kNormal;
  std::string models_dir_;
  std::chrono::steady_clock::time_point last_ocr_active_time_;
  size_t min_effective_chars_ = ocr::FilterOptions::kDefaultMinEffectiveChars;
};

}  // namespace worker
}  // namespace snowrevery

#endif  // SNOWREVERY_SRC_WORKER_L3_IMAGE_PARSER_H_
