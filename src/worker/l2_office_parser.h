// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#ifndef SNOWREVERY_SRC_WORKER_L2_OFFICE_PARSER_H_
#define SNOWREVERY_SRC_WORKER_L2_OFFICE_PARSER_H_

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "worker/idocument_parser.h"

namespace snowrevery {
namespace worker {

namespace ocr {
class IOcrEngine;
}  // namespace ocr

class L2OfficeParser : public IDocumentParser {
 public:
  L2OfficeParser();
  ~L2OfficeParser() override;

  // Disallow copy and assign
  L2OfficeParser(const L2OfficeParser &) = delete;
  L2OfficeParser &operator=(const L2OfficeParser &) = delete;

  // IDocumentParser implementation
  bool CanHandle(const ParseContext &ctx) const override { return IsSupported(ctx.ext); }
  bool Parse(const ParseContext &ctx, ExtractedDocument *out_doc) override;
  bool ParseBuffer(const char *raw_bytes, size_t raw_size, const ParseContext &ctx,
                   ExtractedDocument *out_doc) override;
  bool ParseStream(std::istream &stream, const ParseContext &ctx, ExtractedDocument *out_doc) override;
  void CheckIdleUnload(double idle_seconds = 60.0) override;
  bool is_embedded_ocr_loaded() const;
  int Priority() const override { return 20; }
  std::string Name() const override { return "L2OfficeParser"; }

  /**
   * @brief Check if this extension is handled by L2OfficeParser.
   *
   * @param ext File extension in lowercase without dot (e.g. "docx", "pdf", "xlsx")
   */
  bool IsSupported(const std::string &ext) const;

  /**
   * @brief Parse an office document from file into normalized UTF-8 plain text.
   *
   * @param file_path Canonical filesystem path
   * @param ext Extension in lowercase
   * @param out_utf8_text Output extracted text
   * @param is_scanned_pdf Optional flag set to true when a PDF > 10 KB yields fewer than 15
   *                       non-whitespace characters (e.g., OCR disabled or unextracted scanned pages;
   *                       false once embedded OCR succeeds with sufficient text)
   * @return true on success
   */
  bool Parse(const std::string &file_path, const std::string &ext, std::string *out_utf8_text,
             bool *is_scanned_pdf = nullptr);

  /**
   * @brief Configure DocToText logging. Default disabled. When enabled, verbose logs output to log_file_path.
   *
   * @param enable Whether DocToText detailed logging is enabled
   * @param log_file_path Path to the log file to append DocToText output
   */
  static void SetLogging(bool enable, const std::string &log_file_path = "");

  /**
   * @brief Configure whether embedded files/attachments inside Office / PDF / ODF documents are extracted.
   * Default is true (enabled).
   *
   * @param enable Whether embedded file extraction is enabled
   */
  static void SetParseEmbeddedFiles(bool enable);
  static bool parse_embedded_files();

  /**
   * @brief Configure whether embedded images in Office / PDF documents are extracted and OCR'd.
   * Default is false (disabled for performance).
   *
   * @param enable Whether embedded image OCR is enabled
   */
  static void SetEmbeddedImageOcr(bool enable);
  static bool embedded_image_ocr();

  // Document format extractors
  static bool ParseDocx(const std::string &file_path, std::string *out_utf8);
  static bool ParseXlsx(const std::string &file_path, std::string *out_utf8);
  static bool ParsePptx(const std::string &file_path, std::string *out_utf8);
  static bool ParsePdf(const std::string &file_path, std::string *out_utf8, bool *is_scanned);

  /**
   * @brief Extract clean text content from OOXML XML markup.
   */
  static std::string ExtractXmlText(const std::string &xml_content, bool insert_newlines = true);

  /**
   * @brief Unescape standard XML entities (&amp;, &lt;, &gt;, &quot;, &apos;).
   */
  static std::string UnescapeXmlEntities(const std::string &text);

 private:
  struct EmbeddedOcrBudget;

  bool ParseInternal(const std::string &file_path, const char *raw_bytes, size_t raw_size, uint64_t file_size,
                     const std::string &ext, uint32_t timeout_ms, ExtractedDocument *out_doc,
                     EmbeddedOcrBudget *shared_budget = nullptr);
  std::string RunEmbeddedImageOcr(const std::string &image_name, const char *image_buffer, size_t image_size,
                                  EmbeddedOcrBudget *budget);
  std::string RunEmbeddedArchiveExtract(const std::string &archive_name, const char *archive_buffer,
                                        size_t archive_size, EmbeddedOcrBudget *budget);
  void ExtractWithDocToText(const std::string &file_path, const char *raw_bytes, size_t raw_size,
                            const std::string &lower_ext, uint32_t timeout_ms, std::string *out_utf8_text,
                            int *out_dt_status, std::string *out_dt_error, EmbeddedOcrBudget *budget);
  static const char *DocToTextImageParserCallbackC(const char *image_name, const char *image_buffer,
                                                   size_t image_size, void *user_data);
  static const char *DocToTextArchiveParserCallbackC(const char *archive_name, const char *archive_buffer,
                                                     size_t archive_size, void *user_data);

  std::unordered_set<std::string> supported_exts_;
  mutable std::mutex ocr_mutex_;
  std::unique_ptr<ocr::IOcrEngine> ocr_engine_;
  std::chrono::steady_clock::time_point last_embedded_ocr_active_time_;
};

}  // namespace worker
}  // namespace snowrevery

#endif  // SNOWREVERY_SRC_WORKER_L2_OFFICE_PARSER_H_
