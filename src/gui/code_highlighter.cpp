// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include "gui/code_highlighter.h"

#include <QColor>
#include <QFileInfo>
#include <QFont>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <optional>

#include "qsourcehighliter.h"

namespace snowrevery::gui {

namespace {

constexpr int kMaxHighlightChars = 512 * 1024;
constexpr int kMaxSingleLineHighlightChars = 4096;
constexpr int kStateNormal = 0;
constexpr int kStateFencedCode = 1;

using Language = QSourceHighlite::QSourceHighliter::Language;

const QHash<QString, Language> &GetBasenameLanguageMap() {
  static const QHash<QString, Language> kMap = {
      {"cmakelists.txt", Language::CodeCMake}, {"makefile", Language::CodeMake}, {"gnumakefile", Language::CodeMake},
      {".bashrc", Language::CodeBash},         {".zshrc", Language::CodeBash},   {".bash_profile", Language::CodeBash},
      {".profile", Language::CodeBash},
  };
  return kMap;
}

const QHash<QString, Language> &GetSuffixLanguageMap() {
  static const QHash<QString, Language> kMap = {
      {"c", Language::CodeC},
      {"cpp", Language::CodeCpp},
      {"cc", Language::CodeCpp},
      {"cxx", Language::CodeCpp},
      {"c++", Language::CodeCpp},
      {"h", Language::CodeCpp},
      {"hh", Language::CodeCpp},
      {"hpp", Language::CodeCpp},
      {"hxx", Language::CodeCpp},
      {"inl", Language::CodeCpp},
      {"py", Language::CodePython},
      {"pyw", Language::CodePython},
      {"pyi", Language::CodePython},
      {"js", Language::CodeJs},
      {"mjs", Language::CodeJs},
      {"cjs", Language::CodeJs},
      {"jsx", Language::CodeJs},
      {"ts", Language::CodeTypeScript},
      {"mts", Language::CodeTypeScript},
      {"cts", Language::CodeTypeScript},
      {"tsx", Language::CodeTypeScript},
      {"rs", Language::CodeRust},
      {"go", Language::CodeGo},
      {"java", Language::CodeJava},
      {"jsp", Language::CodeJava},
      {"cs", Language::CodeCSharp},
      {"sh", Language::CodeBash},
      {"bash", Language::CodeBash},
      {"zsh", Language::CodeBash},
      {"cmake", Language::CodeCMake},
      {"mk", Language::CodeMake},
      {"mak", Language::CodeMake},
      {"sql", Language::CodeSQL},
      {"json", Language::CodeJSON},
      {"jsonc", Language::CodeJSON},
      {"xml", Language::CodeXML},
      {"xsd", Language::CodeXML},
      {"xsl", Language::CodeXML},
      {"xslt", Language::CodeXML},
      {"html", Language::CodeXML},
      {"htm", Language::CodeXML},
      {"xhtml", Language::CodeXML},
      {"svg", Language::CodeXML},
      {"rss", Language::CodeXML},
      {"qrc", Language::CodeXML},
      {"ui", Language::CodeXML},
      {"css", Language::CodeCSS},
      {"scss", Language::CodeCSS},
      {"less", Language::CodeCSS},
      {"qss", Language::CodeCSS},
      {"yml", Language::CodeYAML},
      {"yaml", Language::CodeYAML},
      {"ini", Language::CodeINI},
      {"conf", Language::CodeINI},
      {"cfg", Language::CodeINI},
      {"toml", Language::CodeINI},
      {"desktop", Language::CodeINI},
      {"properties", Language::CodeINI},
      {"php", Language::CodePHP},
      {"lua", Language::CodeLua},
      {"asm", Language::CodeAsm},
      {"s", Language::CodeAsm},
      {"qml", Language::CodeQML},
      {"v", Language::CodeV},
      {"vex", Language::CodeVex},
      {"rhai", Language::CodeRhai},
  };
  return kMap;
}

const QSet<QString> &GetProseTypesetSuffixes() {
  static const QSet<QString> kSuffixes = {
      "txt", "doc", "docx", "xls",  "xlsx", "xlsb",  "ppt", "pptx",    "wps",     "et",  "dps", "odt", "ods",
      "odp", "odg", "fodt", "fods", "fodp", "pages", "key", "keynote", "numbers", "pdf", "rtf", "eml",
  };
  return kSuffixes;
}

bool IsMarkdownFileInfo(const QFileInfo &fi) {
  const QString suffix = fi.suffix().toLower();
  return suffix == QLatin1String("md") || suffix == QLatin1String("markdown");
}

std::optional<Language> ResolveCodeLanguage(const QFileInfo &fi) {
  const QString base = fi.fileName().toLower();
  const auto &base_map = GetBasenameLanguageMap();
  auto base_it = base_map.constFind(base);
  if (base_it != base_map.constEnd()) {
    return base_it.value();
  }

  const QString suffix = fi.suffix().toLower();
  if (suffix.isEmpty()) {
    return std::nullopt;
  }
  const auto &suffix_map = GetSuffixLanguageMap();
  auto suf_it = suffix_map.constFind(suffix);
  if (suf_it != suffix_map.constEnd()) {
    return suf_it.value();
  }
  return std::nullopt;
}

}  // namespace

bool IsMarkdownFile(const QString &file_path) {
  return !file_path.isEmpty() && IsMarkdownFileInfo(QFileInfo(file_path));
}

PreviewDisplayMode ResolvePreviewMode(const QString &file_path) {
  if (file_path.isEmpty()) {
    return PreviewDisplayMode::kPlainMonospace;
  }
  const QFileInfo fi(file_path);
  if (IsMarkdownFileInfo(fi) || ResolveCodeLanguage(fi).has_value()) {
    return PreviewDisplayMode::kCodeHighlight;
  }
  const QString suffix = fi.suffix().toLower();
  if (!suffix.isEmpty() && GetProseTypesetSuffixes().contains(suffix)) {
    return PreviewDisplayMode::kProseTypeset;
  }
  return PreviewDisplayMode::kPlainMonospace;
}

bool ShouldSkipSyntaxHighlighting(const QString &text) {
  if (text.size() > kMaxHighlightChars) {
    return true;
  }
  int line_start = 0;
  const int total_len = text.size();
  while (line_start < total_len) {
    int newline_pos = text.indexOf(QLatin1Char('\n'), line_start);
    if (newline_pos < 0) {
      newline_pos = total_len;
    }
    if ((newline_pos - line_start) > kMaxSingleLineHighlightChars) {
      return true;
    }
    line_start = newline_pos + 1;
  }
  return false;
}

MarkdownHighlighter::MarkdownHighlighter(QTextDocument *doc) : QSyntaxHighlighter(doc) {
  heading_fmt_.setForeground(QColor("#0550AE"));
  heading_fmt_.setFontWeight(QFont::Bold);

  quote_fmt_.setForeground(QColor("#57606A"));

  list_fmt_.setForeground(QColor("#953800"));
  list_fmt_.setFontWeight(QFont::Bold);

  bold_fmt_.setForeground(QColor("#1F2328"));
  bold_fmt_.setFontWeight(QFont::Bold);

  inline_code_fmt_.setForeground(QColor("#0A3069"));
  inline_code_fmt_.setBackground(QColor("#EFF6FF"));

  fenced_code_fmt_.setForeground(QColor("#0A3069"));
  fenced_code_fmt_.setBackground(QColor("#F8FAFC"));

  link_text_fmt_.setForeground(QColor("#0969DA"));
  link_url_fmt_.setForeground(QColor("#6E7781"));
}

void MarkdownHighlighter::highlightBlock(const QString &text) {
  static const QRegularExpression kFenceRe(QStringLiteral(R"(^\s*(?:```|~~~))"));
  static const QRegularExpression kHeadingRe(QStringLiteral(R"(^#{1,6}\s+.*$)"));
  static const QRegularExpression kQuoteRe(QStringLiteral(R"(^\s*>.*$)"));
  static const QRegularExpression kListRe(QStringLiteral(R"(^\s*(?:[-*+]|\d+\.)\s+)"));
  static const QRegularExpression kInlineCodeRe(QStringLiteral(R"(`[^`]+`)"));
  static const QRegularExpression kBoldRe(QStringLiteral(R"(\*\*[^*]+\*\*)"));
  static const QRegularExpression kLinkRe(QStringLiteral(R"(\[([^\]]+)\]\(([^)]+)\))"));

  const bool in_fence = previousBlockState() == kStateFencedCode;
  if (kFenceRe.match(text).hasMatch()) {
    setFormat(0, text.length(), fenced_code_fmt_);
    setCurrentBlockState(in_fence ? kStateNormal : kStateFencedCode);
    return;
  }
  if (in_fence) {
    setFormat(0, text.length(), fenced_code_fmt_);
    setCurrentBlockState(kStateFencedCode);
    return;
  }

  setCurrentBlockState(kStateNormal);

  if (kHeadingRe.match(text).hasMatch()) {
    setFormat(0, text.length(), heading_fmt_);
    return;
  }
  if (kQuoteRe.match(text).hasMatch()) {
    setFormat(0, text.length(), quote_fmt_);
  }

  const QRegularExpressionMatch list_match = kListRe.match(text);
  if (list_match.hasMatch()) {
    setFormat(list_match.capturedStart(), list_match.capturedLength(), list_fmt_);
  }

  auto apply_regex = [this, &text](const QRegularExpression &re, const QTextCharFormat &fmt) {
    QRegularExpressionMatchIterator it = re.globalMatch(text);
    while (it.hasNext()) {
      const QRegularExpressionMatch m = it.next();
      setFormat(m.capturedStart(), m.capturedLength(), fmt);
    }
  };

  apply_regex(kBoldRe, bold_fmt_);

  QRegularExpressionMatchIterator link_it = kLinkRe.globalMatch(text);
  while (link_it.hasNext()) {
    const QRegularExpressionMatch m = link_it.next();
    setFormat(m.capturedStart(1), m.capturedLength(1), link_text_fmt_);
    setFormat(m.capturedStart(2), m.capturedLength(2), link_url_fmt_);
  }

  apply_regex(kInlineCodeRe, inline_code_fmt_);
}

PreviewHighlighterManager::PreviewHighlighterManager() = default;
PreviewHighlighterManager::~PreviewHighlighterManager() = default;

void PreviewHighlighterManager::Clear() {
  if (code_highlighter_ != nullptr) {
    code_highlighter_->setDocument(nullptr);
  }
  if (markdown_highlighter_ != nullptr) {
    markdown_highlighter_->setDocument(nullptr);
  }
  is_highlighting_ = false;
}

bool PreviewHighlighterManager::ApplyForFile(QTextDocument *doc, const QString &file_path, const QString &text) {
  Clear();
  if (doc == nullptr || text.isEmpty() || ShouldSkipSyntaxHighlighting(text)) {
    return false;
  }

  const QFileInfo fi(file_path);
  if (IsMarkdownFileInfo(fi)) {
    if (markdown_highlighter_ == nullptr) {
      markdown_highlighter_ = std::make_unique<MarkdownHighlighter>();
    }
    markdown_highlighter_->setDocument(doc);
    is_highlighting_ = true;
    return true;
  }

  const std::optional<Language> lang = ResolveCodeLanguage(fi);
  if (!lang.has_value()) {
    return false;
  }

  if (code_highlighter_ == nullptr) {
    code_highlighter_ =
        std::make_unique<QSourceHighlite::QSourceHighliter>(nullptr, QSourceHighlite::QSourceHighliter::Themes::Light);
  }
  code_highlighter_->setCurrentLanguage(lang.value());
  code_highlighter_->setDocument(doc);
  is_highlighting_ = true;
  return true;
}

}  // namespace snowrevery::gui
