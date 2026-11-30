// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#ifndef SNOWREVERY_SRC_GUI_CODE_HIGHLIGHTER_H_
#define SNOWREVERY_SRC_GUI_CODE_HIGHLIGHTER_H_

#include <QString>
#include <QSyntaxHighlighter>
#include <QTextCharFormat>
#include <QTextDocument>
#include <cstdint>
#include <memory>

namespace QSourceHighlite {
class QSourceHighliter;
}  // namespace QSourceHighlite

namespace snowrevery::gui {

/**
 * @brief Three-way preview rendering mode determined by document format.
 */
enum class PreviewDisplayMode : uint8_t {
  kProseTypeset = 0,    // Office, PDF, RTF, email, and .txt prose (Knuth-Plass capable)
  kCodeHighlight = 1,   // Source code, structured configs, and Markdown (syntax highlighted)
  kPlainMonospace = 2,  // Logs, CSV, OCR outputs, and other plain/unknown formats (verbatim)
};

/**
 * @brief Return true when file_path refers to a Markdown document (.md / .markdown).
 */
[[nodiscard]] bool IsMarkdownFile(const QString &file_path);

/**
 * @brief Resolve the preview display mode from a file path or archive virtual path.
 */
[[nodiscard]] PreviewDisplayMode ResolvePreviewMode(const QString &file_path);

/**
 * @brief Guard against UI stalls on minified single-line or oversized code payloads.
 */
[[nodiscard]] bool ShouldSkipSyntaxHighlighting(const QString &text);

/**
 * @brief Lightweight stateful syntax highlighter for Markdown (.md / .markdown).
 */
class MarkdownHighlighter final : public QSyntaxHighlighter {
 public:
  explicit MarkdownHighlighter(QTextDocument *doc = nullptr);

 protected:
  void highlightBlock(const QString &text) override;

 private:
  QTextCharFormat heading_fmt_;
  QTextCharFormat quote_fmt_;
  QTextCharFormat list_fmt_;
  QTextCharFormat bold_fmt_;
  QTextCharFormat inline_code_fmt_;
  QTextCharFormat fenced_code_fmt_;
  QTextCharFormat link_text_fmt_;
  QTextCharFormat link_url_fmt_;
};

/**
 * @brief Owns and switches QSourceHighliter / MarkdownHighlighter on a target QTextDocument.
 */
class PreviewHighlighterManager {
 public:
  PreviewHighlighterManager();
  ~PreviewHighlighterManager();

  PreviewHighlighterManager(const PreviewHighlighterManager &) = delete;
  PreviewHighlighterManager &operator=(const PreviewHighlighterManager &) = delete;
  PreviewHighlighterManager(PreviewHighlighterManager &&) = delete;
  PreviewHighlighterManager &operator=(PreviewHighlighterManager &&) = delete;

  /**
   * @brief Attach the appropriate highlighter for file_path to doc, or detach if plain mode.
   * @return true if a syntax highlighter is active on doc, false for verbatim plain mode.
   */
  bool ApplyForFile(QTextDocument *doc, const QString &file_path, const QString &text);

  /**
   * @brief Detach any active highlighter from its QTextDocument.
   */
  void Clear();

  [[nodiscard]] bool is_highlighting() const { return is_highlighting_; }

 private:
  std::unique_ptr<QSourceHighlite::QSourceHighliter> code_highlighter_;
  std::unique_ptr<MarkdownHighlighter> markdown_highlighter_;
  bool is_highlighting_ = false;
};

}  // namespace snowrevery::gui

#endif  // SNOWREVERY_SRC_GUI_CODE_HIGHLIGHTER_H_
