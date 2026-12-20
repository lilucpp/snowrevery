// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include "worker/l2_office_parser.h"

#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#else
#include <direct.h>
#include <io.h>
#include <process.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <opencv2/imgcodecs.hpp>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "common/encoding_utils.h"
#include "common/logger.h"
#include "common/system_env.h"
#include "doctotext_c_api.h"
#if !defined(DOCTOTEXT_VERSION_MAJOR) || !defined(DOCTOTEXT_VERSION_MINOR) || !defined(DOCTOTEXT_VERSION_PATCH) || \
    DOCTOTEXT_VERSION_MAJOR != 5 || DOCTOTEXT_VERSION_MINOR != 1 || DOCTOTEXT_VERSION_PATCH < 6
// cppcheck-suppress preprocessorErrorDirective
#error "DocToText header version mismatch: Snowrevery requires DocToText >= 5.1.6 headers."
#endif
#if !defined(DOCTOTEXT_PARSER_OFD) || !defined(DOCTOTEXT_PARSER_UOF) || !defined(DOCTOTEXT_PARSER_XPS) || \
    !defined(DOCTOTEXT_PARSER_CEBX) || !defined(DOCTOTEXT_PARSER_OFFICEXML)
// cppcheck-suppress preprocessorErrorDirective
#error \
    "DocToText headers lack DOCTOTEXT_PARSER_OFD/DOCTOTEXT_PARSER_UOF/DOCTOTEXT_PARSER_XPS/DOCTOTEXT_PARSER_CEBX/DOCTOTEXT_PARSER_OFFICEXML support."
#endif
#include "common/format_categories.h"
#include "miniz.h"
#include "utf8.h"
#include "worker/archive_reader.h"
#include "worker/l1_text_parser.h"
#include "worker/ocr/image_decoder.h"
#include "worker/ocr/image_filter.h"
#include "worker/ocr/ocr_engine_factory.h"

namespace snowrevery {
namespace worker {

namespace {

#ifdef _WIN32
constexpr const char *kNullDevice = "NUL";
inline unsigned long CurrentProcessId() { return static_cast<unsigned long>(_getpid()); }
#else
constexpr const char *kNullDevice = "/dev/null";
inline unsigned long CurrentProcessId() { return static_cast<unsigned long>(getpid()); }
#endif

static std::mutex g_dt_mutex;
static bool g_dt_logging_enabled = false;
static std::string &MutableDtLogPath() {
  static std::string path;
  return path;
}
static std::unique_ptr<std::ofstream> g_dt_file_stream;
static std::atomic<bool> s_parse_embedded_files{true};
static std::atomic<bool> s_embedded_image_ocr{false};
static std::atomic<uint64_t> g_dt_tmp_seq{0};

/// Convert an ASCII extension string to lowercase safely without unsigned char UB.
std::string ToLowerAscii(const std::string &s) {
  std::string lower = s;
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return lower;
}

/// Single source of truth mapping lowercase Office/document extensions to DocToText parser types.
const std::unordered_map<std::string, int> &GetParserTypeMap() {
  static const std::unordered_map<std::string, int> kParserTypeMap = {
      // OOXML & ODF (including macro-enabled, templates, and slide shows)
      {"docx", DOCTOTEXT_PARSER_ODF_OOXML},
      {"docm", DOCTOTEXT_PARSER_ODF_OOXML},
      {"dotx", DOCTOTEXT_PARSER_ODF_OOXML},
      {"dotm", DOCTOTEXT_PARSER_ODF_OOXML},
      {"xlsx", DOCTOTEXT_PARSER_ODF_OOXML},
      {"xlsm", DOCTOTEXT_PARSER_ODF_OOXML},
      {"xltx", DOCTOTEXT_PARSER_ODF_OOXML},
      {"xltm", DOCTOTEXT_PARSER_ODF_OOXML},
      {"pptx", DOCTOTEXT_PARSER_ODF_OOXML},
      {"pptm", DOCTOTEXT_PARSER_ODF_OOXML},
      {"ppsx", DOCTOTEXT_PARSER_ODF_OOXML},
      {"ppsm", DOCTOTEXT_PARSER_ODF_OOXML},
      {"potx", DOCTOTEXT_PARSER_ODF_OOXML},
      {"potm", DOCTOTEXT_PARSER_ODF_OOXML},
      {"odt", DOCTOTEXT_PARSER_ODF_OOXML},
      {"ott", DOCTOTEXT_PARSER_ODF_OOXML},
      {"ods", DOCTOTEXT_PARSER_ODF_OOXML},
      {"ots", DOCTOTEXT_PARSER_ODF_OOXML},
      {"odp", DOCTOTEXT_PARSER_ODF_OOXML},
      {"otp", DOCTOTEXT_PARSER_ODF_OOXML},
      {"odg", DOCTOTEXT_PARSER_ODF_OOXML},
      // Classic binary Office, WPS & Yozo Office
      {"doc", DOCTOTEXT_PARSER_DOC},
      {"dot", DOCTOTEXT_PARSER_DOC},
      {"wps", DOCTOTEXT_PARSER_DOC},
      {"wpt", DOCTOTEXT_PARSER_DOC},
      {"eid", DOCTOTEXT_PARSER_DOC},
      {"xls", DOCTOTEXT_PARSER_XLS},
      {"xlt", DOCTOTEXT_PARSER_XLS},
      {"et", DOCTOTEXT_PARSER_XLS},
      {"ett", DOCTOTEXT_PARSER_XLS},
      {"eis", DOCTOTEXT_PARSER_XLS},
      {"ppt", DOCTOTEXT_PARSER_PPT},
      {"pot", DOCTOTEXT_PARSER_PPT},
      {"pps", DOCTOTEXT_PARSER_PPT},
      {"dps", DOCTOTEXT_PARSER_PPT},
      {"dpt", DOCTOTEXT_PARSER_PPT},
      {"eip", DOCTOTEXT_PARSER_PPT},
      // Other structured documents
      {"rtf", DOCTOTEXT_PARSER_RTF},
      {"pdf", DOCTOTEXT_PARSER_PDF},
      {"ofd", DOCTOTEXT_PARSER_OFD},
      {"xps", DOCTOTEXT_PARSER_XPS},
      {"oxps", DOCTOTEXT_PARSER_XPS},
      {"cebx", DOCTOTEXT_PARSER_CEBX},
      {"uof", DOCTOTEXT_PARSER_UOF},
      {"uot", DOCTOTEXT_PARSER_UOF},
      {"uott", DOCTOTEXT_PARSER_UOF},
      {"uos", DOCTOTEXT_PARSER_UOF},
      {"uost", DOCTOTEXT_PARSER_UOF},
      {"uop", DOCTOTEXT_PARSER_UOF},
      {"uopt", DOCTOTEXT_PARSER_UOF},
      {"xlsb", DOCTOTEXT_PARSER_XLSB},
      {"eml", DOCTOTEXT_PARSER_EML},
      {"mhtml", DOCTOTEXT_PARSER_EML},
      {"mht", DOCTOTEXT_PARSER_EML},
      {"htm", DOCTOTEXT_PARSER_HTML},
      {"html", DOCTOTEXT_PARSER_HTML},
      {"fodt", DOCTOTEXT_PARSER_ODFXML},
      {"fods", DOCTOTEXT_PARSER_ODFXML},
      {"fodp", DOCTOTEXT_PARSER_ODFXML},
      {"xml", DOCTOTEXT_PARSER_AUTO},
      {"pages", DOCTOTEXT_PARSER_IWORK},
      {"numbers", DOCTOTEXT_PARSER_IWORK},
      {"key", DOCTOTEXT_PARSER_IWORK},
      {"keynote", DOCTOTEXT_PARSER_IWORK},
  };
  return kParserTypeMap;
}

/// Map lowercase file extension to explicit DocToText parser type.
int ResolveDocToTextParserType(const std::string &lower_ext) {
  const auto &parser_map = GetParserTypeMap();
  auto it = parser_map.find(lower_ext);
  return it != parser_map.end() ? it->second : DOCTOTEXT_PARSER_AUTO;
}

bool IsWordOoxmlExt(const std::string &lower_ext) {
  return lower_ext == "docx" || lower_ext == "docm" || lower_ext == "dotx" || lower_ext == "dotm";
}

bool IsExcelOoxmlExt(const std::string &lower_ext) {
  return lower_ext == "xlsx" || lower_ext == "xlsm" || lower_ext == "xltx" || lower_ext == "xltm";
}

bool IsPptOoxmlExt(const std::string &lower_ext) {
  return lower_ext == "pptx" || lower_ext == "pptm" || lower_ext == "ppsx" || lower_ext == "ppsm" ||
         lower_ext == "potx" || lower_ext == "potm";
}

bool HasMeaningfulText(const std::string &text) {
  return std::any_of(text.begin(), text.end(),
                     [](unsigned char c) { return !std::isspace(c); });
}

/// Count non-whitespace Unicode codepoints in sanitized valid UTF-8 text.
size_t CountNonWhitespaceCodepoints(const std::string &sanitized_utf8) {
  size_t count = 0;
  auto it = sanitized_utf8.begin();
  const auto end = sanitized_utf8.end();
  while (it != end) {
    uint32_t cp = utf8::next(it, end);
    if (cp > 0x7Fu || !std::isspace(static_cast<unsigned char>(cp))) {
      ++count;
    }
  }
  return count;
}

uint64_t GetFileSize(const std::string &path) {
  uint64_t size = 0;
  if (common::EncodingUtils::GetFileStat(path, &size, nullptr)) {
    return size;
  }
  return 0;
}

/// RAII guard for miniz zip archive handles opened via UTF-8 safe FILE* or memory buffer.
class ZipFileScope {
 public:
  ZipFileScope() : file_(nullptr), opened_(false) { std::memset(&zip_, 0, sizeof(zip_)); }
  ~ZipFileScope() { Close(); }

  ZipFileScope(const ZipFileScope &) = delete;
  ZipFileScope &operator=(const ZipFileScope &) = delete;

  bool Open(const std::string &file_path) {
    Close();
    file_ = common::EncodingUtils::FopenUtf8(file_path, "rb");
    if (!file_) return false;
    if (mz_zip_reader_init_cfile(&zip_, file_, 0, 0) != MZ_TRUE) {
      if (std::fclose(file_) != 0) {
        LOG_DEBUG("[L2OfficeParser] fclose failed during ZipFileScope cleanup");
      }
      file_ = nullptr;
      return false;
    }
    opened_ = true;
    return true;
  }

  bool OpenMemory(const char *raw_bytes, size_t raw_size) {
    Close();
    if (!raw_bytes || raw_size == 0) return false;
    if (mz_zip_reader_init_mem(&zip_, raw_bytes, raw_size, 0) != MZ_TRUE) {
      return false;
    }
    opened_ = true;
    return true;
  }

  void Close() {
    if (opened_) {
      mz_zip_reader_end(&zip_);
      opened_ = false;
    }
    if (file_) {
      if (std::fclose(file_) != 0) {
        LOG_DEBUG("[L2OfficeParser] fclose failed during ZipFileScope::Close");
      }
      file_ = nullptr;
    }
  }

  mz_zip_archive *zip() { return &zip_; }

 private:
  mz_zip_archive zip_;
  FILE *file_;
  bool opened_;
};

constexpr uint64_t kMaxFallbackZipEntryBytes = 64ULL * 1024ULL * 1024ULL;

bool AsciiEqualsIgnoreCase(const std::string &a, const char *b) {
  const size_t b_len = std::strlen(b);
  if (a.size() != b_len) {
    return false;
  }
  for (size_t i = 0; i < b_len; ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

std::string NormalizeZipRelPath(const std::string &raw_path) {
  std::vector<std::string> parts;
  size_t i = 0;
  while (i < raw_path.size()) {
    while (i < raw_path.size() && (raw_path[i] == '/' || raw_path[i] == '\\')) {
      ++i;
    }
    if (i >= raw_path.size()) {
      break;
    }
    size_t j = i;
    while (j < raw_path.size() && raw_path[j] != '/' && raw_path[j] != '\\') {
      ++j;
    }
    std::string seg = raw_path.substr(i, j - i);
    i = j;
    if (seg == ".") {
      continue;
    }
    if (seg == "..") {
      if (!parts.empty()) {
        parts.pop_back();
      }
      continue;
    }
    parts.push_back(std::move(seg));
  }
  std::string out;
  for (size_t k = 0; k < parts.size(); ++k) {
    if (k > 0) {
      out.push_back('/');
    }
    out += parts[k];
  }
  return out;
}

std::string ReadZipEntryString(mz_zip_archive *zip, const char *entry_name) {
  const int file_idx = mz_zip_reader_locate_file(zip, entry_name, nullptr, 0);
  if (file_idx < 0) {
    return "";
  }
  mz_zip_archive_file_stat stat{};
  if (!mz_zip_reader_file_stat(zip, static_cast<mz_uint>(file_idx), &stat) ||
      stat.m_uncomp_size > kMaxFallbackZipEntryBytes) {
    return "";
  }
  size_t uncomp_size = 0;
  void *data = mz_zip_reader_extract_to_heap(zip, static_cast<mz_uint>(file_idx), &uncomp_size, 0);
  if (!data) {
    return "";
  }
  std::unique_ptr<char, decltype(&mz_free)> data_guard(static_cast<char *>(data), mz_free);
  return std::string(data_guard.get(), uncomp_size);
}

/// Helper to safely extract and parse an XML entry from a zip archive using RAII.
std::string ExtractZipEntryXmlText(mz_zip_archive *zip, const char *entry_name, bool strip_tags) {
  const std::string xml = ReadZipEntryString(zip, entry_name);
  if (xml.empty()) {
    return "";
  }
  return L2OfficeParser::ExtractXmlText(xml, strip_tags);
}

std::string ResolveAlternateDocxPath(mz_zip_archive *zip) {
  const std::string rels = ReadZipEntryString(zip, "_rels/.rels");
  if (rels.empty()) {
    return "";
  }
  size_t pos = 0;
  while (pos < rels.size()) {
    const size_t open = rels.find('<', pos);
    if (open == std::string::npos) {
      break;
    }
    if (rels.compare(open, 4, "<!--") == 0) {
      const size_t cmt_end = rels.find("-->", open + 4);
      if (cmt_end == std::string::npos) {
        break;
      }
      pos = cmt_end + 3;
      continue;
    }
    if (rels.compare(open, 2, "<?") == 0) {
      const size_t pi_end = rels.find("?>", open + 2);
      if (pi_end == std::string::npos) {
        break;
      }
      pos = pi_end + 2;
      continue;
    }
    if (open + 1 < rels.size() && (rels[open + 1] == '!' || rels[open + 1] == '/')) {
      const size_t skip_end = rels.find('>', open + 2);
      if (skip_end == std::string::npos) {
        break;
      }
      pos = skip_end + 1;
      continue;
    }

    // Find matching unquoted '>' for start/empty-element tag
    char quote = '\0';
    size_t close = std::string::npos;
    for (size_t i = open + 1; i < rels.size(); ++i) {
      const char ch = rels[i];
      if (quote != '\0') {
        if (ch == quote) {
          quote = '\0';
        }
      } else if (ch == '"' || ch == '\'') {
        quote = ch;
      } else if (ch == '>') {
        close = i;
        break;
      }
    }
    if (close == std::string::npos) {
      break;
    }
    pos = close + 1;

    // Parse tag local name (supporting optional namespace prefix such as ns:Relationship)
    size_t p = open + 1;
    while (p < close && std::isspace(static_cast<unsigned char>(rels[p]))) {
      ++p;
    }
    const size_t name_start = p;
    while (p < close && !std::isspace(static_cast<unsigned char>(rels[p])) && rels[p] != '/') {
      ++p;
    }
    const size_t colon = rels.rfind(':', p - 1);
    const size_t local_start = (colon != std::string::npos && colon >= name_start) ? (colon + 1) : name_start;
    if (p <= local_start || rels.compare(local_start, p - local_start, "Relationship") != 0) {
      continue;
    }

    // Parse attributes cleanly within [p, close) respecting quotes
    std::string type;
    std::string raw_target;
    std::string target_mode;
    while (p < close) {
      while (p < close && (std::isspace(static_cast<unsigned char>(rels[p])) || rels[p] == '/')) {
        ++p;
      }
      if (p >= close) {
        break;
      }
      const size_t attr_start = p;
      while (p < close && !std::isspace(static_cast<unsigned char>(rels[p])) && rels[p] != '=' && rels[p] != '/') {
        ++p;
      }
      const std::string attr_name = rels.substr(attr_start, p - attr_start);
      while (p < close && std::isspace(static_cast<unsigned char>(rels[p]))) {
        ++p;
      }
      if (p >= close || rels[p] != '=') {
        continue;
      }
      ++p;
      while (p < close && std::isspace(static_cast<unsigned char>(rels[p]))) {
        ++p;
      }
      if (p >= close || (rels[p] != '"' && rels[p] != '\'')) {
        continue;
      }
      const char q = rels[p++];
      const size_t val_start = p;
      while (p < close && rels[p] != q) {
        ++p;
      }
      if (p >= close) {
        break;
      }
      const std::string attr_val = rels.substr(val_start, p - val_start);
      ++p;

      if (attr_name == "Type") {
        type = L2OfficeParser::UnescapeXmlEntities(attr_val);
      } else if (attr_name == "Target") {
        raw_target = L2OfficeParser::UnescapeXmlEntities(attr_val);
      } else if (attr_name == "TargetMode") {
        target_mode = L2OfficeParser::UnescapeXmlEntities(attr_val);
      }
    }

    if (AsciiEqualsIgnoreCase(target_mode, "External")) {
      continue;
    }
    constexpr const char kSuffix[] = "/officeDocument";
    constexpr size_t kSuffixLen = sizeof(kSuffix) - 1;
    if (type.size() < kSuffixLen || type.compare(type.size() - kSuffixLen, kSuffixLen, kSuffix) != 0) {
      continue;
    }
    const std::string target = NormalizeZipRelPath(raw_target);
    if (target.size() >= 4 && target[target.size() - 4] == '.' &&
        std::tolower(static_cast<unsigned char>(target[target.size() - 3])) == 'x' &&
        std::tolower(static_cast<unsigned char>(target[target.size() - 2])) == 'm' &&
        std::tolower(static_cast<unsigned char>(target[target.size() - 1])) == 'l' &&
        mz_zip_reader_locate_file(zip, target.c_str(), nullptr, 0) >= 0) {
      return target;
    }
  }
  return "";
}

/// Safely collect error messages from a DocToTextException using bounded iteration.
std::string ExtractDocToTextErrors(DocToTextException *exc) {
  if (!exc) {
    return {};
  }
  const size_t count = doctotext_exception_error_messages_count(exc);
  const size_t limit = std::min<size_t>(count, 4);
  std::string combined;
  for (size_t i = 0; i < limit; ++i) {
    const char *msg = doctotext_exception_get_error_message(exc, i);
    if (!msg || !*msg) {
      continue;
    }
    if (!combined.empty()) {
      combined += "; ";
    }
    combined += msg;
  }
  return combined;
}

/// Remove a temporary DocToText log file automatically on scope exit.
struct TempFileCleaner {
  std::string path;
  ~TempFileCleaner() {
    if (!path.empty()) {
      std::error_code ec;
      std::filesystem::remove(path, ec);
    }
  }
};

bool ExtractDocxFromZip(mz_zip_archive *zip, std::string *out_utf8) {
  *out_utf8 = ExtractZipEntryXmlText(zip, "word/document.xml", true);
  if (out_utf8->empty()) {
    const std::string alt_path = ResolveAlternateDocxPath(zip);
    if (!alt_path.empty()) {
      *out_utf8 = ExtractZipEntryXmlText(zip, alt_path.c_str(), true);
    }
  }
  return !out_utf8->empty();
}

bool ExtractXlsxFromZip(mz_zip_archive *zip, std::string *out_utf8) {
  std::ostringstream oss;
  std::string shared_text = ExtractZipEntryXmlText(zip, "xl/sharedStrings.xml", true);
  if (!shared_text.empty()) {
    oss << shared_text << "\n";
  }
  for (mz_uint i = 0; i < mz_zip_reader_get_num_files(zip); ++i) {
    mz_zip_archive_file_stat file_stat;
    if (!mz_zip_reader_file_stat(zip, i, &file_stat)) continue;
    std::string filename(file_stat.m_filename);
    if (filename.rfind("xl/worksheets/sheet", 0) == 0 && filename.size() >= 4 &&
        filename.substr(filename.size() - 4) == ".xml") {
      std::string sheet_text = ExtractZipEntryXmlText(zip, file_stat.m_filename, false);
      if (!sheet_text.empty()) {
        oss << sheet_text << "\n";
      }
    }
  }
  *out_utf8 = oss.str();
  return !out_utf8->empty();
}

bool ExtractPptxFromZip(mz_zip_archive *zip, std::string *out_utf8) {
  std::ostringstream oss;
  for (mz_uint i = 0; i < mz_zip_reader_get_num_files(zip); ++i) {
    mz_zip_archive_file_stat file_stat;
    if (!mz_zip_reader_file_stat(zip, i, &file_stat)) continue;
    std::string filename(file_stat.m_filename);
    if (filename.rfind("ppt/slides/slide", 0) == 0 && filename.size() >= 4 &&
        filename.substr(filename.size() - 4) == ".xml") {
      std::string slide_text = ExtractZipEntryXmlText(zip, file_stat.m_filename, true);
      if (!slide_text.empty()) {
        oss << slide_text << "\n";
      }
    }
  }
  *out_utf8 = oss.str();
  return !out_utf8->empty();
}

bool ExtractPdfFromBytes(std::string_view content, uint64_t file_size, std::string *out_utf8, bool *is_scanned) {
  if (is_scanned) *is_scanned = false;
  if (!out_utf8) return false;
  out_utf8->clear();

  std::string extracted;
  size_t pos = 0;
  while ((pos = content.find("BT", pos)) != std::string_view::npos) {
    bool valid_bt = (pos == 0 || std::isspace(static_cast<unsigned char>(content[pos - 1]))) &&
                    (pos + 2 >= content.size() || std::isspace(static_cast<unsigned char>(content[pos + 2])));
    if (!valid_bt) {
      pos += 2;
      continue;
    }
    size_t end_pos = content.find("ET", pos + 2);
    if (end_pos == std::string_view::npos) break;

    std::string_view bt_block = content.substr(pos + 2, end_pos - (pos + 2));
    size_t str_pos = 0;
    while ((str_pos = bt_block.find('(', str_pos)) != std::string_view::npos) {
      size_t str_end = str_pos + 1;
      int depth = 1;
      while (str_end < bt_block.size() && depth > 0) {
        if (bt_block[str_end] == '\\') {
          str_end += 2;
          continue;
        }
        if (bt_block[str_end] == '(') {
          depth++;
        } else if (bt_block[str_end] == ')') {
          depth--;
        }
        str_end++;
      }
      if (depth == 0) {
        std::string raw_str(bt_block.substr(str_pos + 1, str_end - str_pos - 2));
        if (!raw_str.empty()) {
          extracted += common::EncodingUtils::ToUtf8(raw_str) + " ";
        }
      }
      str_pos = str_end;
    }
    pos = end_pos + 2;
  }

  if (extracted.empty()) {
    if (file_size > 10ULL * 1024ULL && is_scanned) {
      *is_scanned = true;
    }
  } else {
    *out_utf8 = std::move(extracted);
  }
  return !out_utf8->empty() || (is_scanned && *is_scanned);
}

/// Dispatch secondary structured extractors only when DocToText failed (never scrape raw legacy binary bytes).
bool ApplyFallbackExtractor(const std::string &file_path, const char *raw_bytes, size_t raw_size,
                            const std::string &lower_ext, std::string *out_utf8_text, bool *is_scanned_pdf) {
  out_utf8_text->clear();
  bool ok = false;
  if (raw_bytes != nullptr) {
    if (IsWordOoxmlExt(lower_ext) || IsExcelOoxmlExt(lower_ext) || IsPptOoxmlExt(lower_ext)) {
      ZipFileScope zip_scope;
      if (zip_scope.OpenMemory(raw_bytes, raw_size)) {
        if (IsWordOoxmlExt(lower_ext)) {
          ok = ExtractDocxFromZip(zip_scope.zip(), out_utf8_text);
        } else if (IsExcelOoxmlExt(lower_ext)) {
          ok = ExtractXlsxFromZip(zip_scope.zip(), out_utf8_text);
        } else {
          ok = ExtractPptxFromZip(zip_scope.zip(), out_utf8_text);
        }
      }
    } else if (lower_ext == "pdf") {
      ok = ExtractPdfFromBytes(std::string_view(raw_bytes, raw_size), raw_size, out_utf8_text, is_scanned_pdf);
    } else if (lower_ext == "xml" || lower_ext == "htm" || lower_ext == "html") {
      L1TextParser l1;
      ok = l1.Parse(raw_bytes, raw_size, lower_ext, out_utf8_text);
    }
  } else {
    if (IsWordOoxmlExt(lower_ext)) {
      ok = L2OfficeParser::ParseDocx(file_path, out_utf8_text);
    } else if (IsExcelOoxmlExt(lower_ext)) {
      ok = L2OfficeParser::ParseXlsx(file_path, out_utf8_text);
    } else if (IsPptOoxmlExt(lower_ext)) {
      ok = L2OfficeParser::ParsePptx(file_path, out_utf8_text);
    } else if (lower_ext == "pdf") {
      ok = L2OfficeParser::ParsePdf(file_path, out_utf8_text, is_scanned_pdf);
    } else if (lower_ext == "xml" || lower_ext == "htm" || lower_ext == "html") {
      L1TextParser l1;
      ok = l1.ParseFile(file_path, lower_ext, out_utf8_text);
    }
  }
  if (!ok) {
    out_utf8_text->clear();
  }
  return ok;
}

}  // namespace

L2OfficeParser::L2OfficeParser() : last_embedded_ocr_active_time_(std::chrono::steady_clock::now()) {
  const auto &parser_map = GetParserTypeMap();
  supported_exts_.reserve(parser_map.size());
  for (const auto &kv : parser_map) {
    supported_exts_.insert(kv.first);
  }
}

L2OfficeParser::~L2OfficeParser() = default;

struct L2OfficeParser::EmbeddedOcrBudget {
  L2OfficeParser *parser = nullptr;
  std::chrono::steady_clock::time_point deadline;
  uint32_t budget_ms = 0;
  size_t processed_count = 0;
  size_t skipped_count = 0;
  bool hit_limit = false;
  int archive_depth = 0;
  size_t archive_text_bytes = 0;
  bool archive_limit_hit = false;

  bool IsExpired() {
    if (hit_limit) {
      return true;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      hit_limit = true;
      return true;
    }
    return false;
  }

  bool IsArchiveExpired() {
    if (archive_limit_hit) {
      return true;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      archive_limit_hit = true;
      return true;
    }
    return false;
  }
};

namespace {

const std::unordered_set<std::string> &GetEmbeddedArchiveExts(bool include_images) {
  auto build_exts = [](bool with_images) {
    std::unordered_set<std::string> exts;
    for (const auto &cat : common::GetPresetCategories()) {
      if (cat.disabled) continue;
      for (const auto &fmt : cat.formats) {
        if (fmt.disabled) continue;
        if (common::IsSupportedArchiveExtension(fmt.ext) || common::IsOptionalArchiveExtension(fmt.ext)) {
          continue;
        }
        if (!with_images && common::IsSupportedImageExtension(fmt.ext)) {
          continue;
        }
        exts.insert(fmt.ext);
      }
    }
    return exts;
  };
  static const std::unordered_set<std::string> kExtsWithImages = build_exts(true);
  static const std::unordered_set<std::string> kExtsNoImages = build_exts(false);
  return include_images ? kExtsWithImages : kExtsNoImages;
}

struct ArchiveDepthGuard {
  explicit ArchiveDepthGuard(int *d) : depth(d) {
    if (depth) ++(*depth);
  }
  ~ArchiveDepthGuard() {
    if (depth) --(*depth);
  }
  ArchiveDepthGuard(const ArchiveDepthGuard &) = delete;
  ArchiveDepthGuard &operator=(const ArchiveDepthGuard &) = delete;
  int *depth = nullptr;
};

void TrimIncompleteUtf8Tail(std::string *text) {
  if (!text || text->empty()) return;
  constexpr unsigned char kUtf8LeadMask = 0x80U;
  constexpr unsigned char kUtf8ContMask = 0xC0U;
  constexpr unsigned char kUtf8TwoMask = 0xE0U;
  constexpr unsigned char kUtf8ThreeMask = 0xF0U;
  constexpr unsigned char kUtf8FourMask = 0xF8U;
  constexpr size_t kUtf8LenTwo = 2;
  constexpr size_t kUtf8LenThree = 3;
  constexpr size_t kUtf8LenFour = 4;

  const size_t max_scan = std::min(text->size(), kUtf8LenFour);
  for (size_t offset = 1; offset <= max_scan; ++offset) {
    const size_t idx = text->size() - offset;
    const auto byte = static_cast<unsigned char>((*text)[idx]);
    if ((byte & kUtf8LeadMask) == 0U) {
      return;
    }
    if ((byte & kUtf8ContMask) == kUtf8ContMask) {
      size_t expected_len = 1;
      if ((byte & kUtf8TwoMask) == kUtf8ContMask) {
        expected_len = kUtf8LenTwo;
      } else if ((byte & kUtf8ThreeMask) == kUtf8TwoMask) {
        expected_len = kUtf8LenThree;
      } else if ((byte & kUtf8FourMask) == kUtf8ThreeMask) {
        expected_len = kUtf8LenFour;
      }
      if (offset < expected_len) {
        text->resize(idx);
      }
      return;
    }
  }
  text->resize(text->size() - std::min(text->size(), kUtf8LenThree));
}

}  // namespace

std::string L2OfficeParser::RunEmbeddedImageOcr(const std::string &image_name, const char *image_buffer,
                                                size_t image_size, EmbeddedOcrBudget *budget) {
  if (!image_buffer || image_size < 128 || image_size > 30ULL * 1024ULL * 1024ULL) return "";
  if (budget && budget->IsExpired()) {
    ++budget->skipped_count;
    return "";
  }

  const ocr::ImageFilter filter(ocr::FilterOptions::EmbeddedDefaults());
  // 1. Fast zero-copy header probe before decoding (< 1 microsecond, 0 memory allocation)
  if (filter.PrecheckBuffer(image_name, reinterpret_cast<const uint8_t *>(image_buffer), image_size) !=
      ocr::FilterDecision::kPass) {
    return "";  // Drop icons, bullets, extreme strips, cache thumbnails, and pixel bombs without decoding
  }

  try {
    std::string hint_ext;
    const size_t slash = image_name.find_last_of("/\\");
    const std::string base = (slash == std::string::npos) ? image_name : image_name.substr(slash + 1);
    const size_t dot = base.find_last_of('.');
    if (dot != std::string::npos && dot + 1 < base.size()) {
      hint_ext = base.substr(dot + 1);
      std::transform(hint_ext.begin(), hint_ext.end(), hint_ext.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    }
    std::vector<cv::Mat> pages;
    bool is_gif = false;
    if (!ocr::DecodeImagePagesFromBuffer(reinterpret_cast<const uint8_t *>(image_buffer), image_size, &pages, &is_gif,
                                         hint_ext) ||
        pages.empty()) {
      return "";
    }

    std::lock_guard<std::mutex> lock(ocr_mutex_);
    if (!ocr_engine_) {
      // Use max limit_side_len = 640 for embedded images (optimal balance for speed, memory and accuracy)
      ocr_engine_ = ocr::OcrEngineFactory::CreateDefaultEngine("", ocr::OcrMode::kNormal, 640);
    }
    if (budget && budget->IsExpired()) {
      ++budget->skipped_count;
      return "";
    }
    if (!ocr_engine_) return "";
    if (budget) {
      ++budget->processed_count;
    }
    last_embedded_ocr_active_time_ = std::chrono::steady_clock::now();

    std::string out_text;
    bool filtered = false;
    bool stopped_early = false;
    const auto should_stop = [budget]() { return budget && budget->IsExpired(); };
    const bool ok =
        ocr::RecognizeDecodedPages(*ocr_engine_, filter, pages, is_gif, filter.options().min_effective_chars, &filtered,
                                   &out_text, should_stop, &stopped_early);
    if (stopped_early && budget) {
      ++budget->skipped_count;
    }
    last_embedded_ocr_active_time_ = std::chrono::steady_clock::now();
    if (ok && !filtered) {
      return out_text;
    }
  } catch (const std::exception &e) {
    LOG_WARN("[OfficeParser] Embedded image OCR failed for {}: {}", image_name, e.what());
  } catch (...) {
    LOG_WARN("[OfficeParser] Embedded image OCR failed for {} with unknown exception", image_name);
  }
  return "";
}

const char *L2OfficeParser::DocToTextImageParserCallbackC(const char *image_name, const char *image_buffer,
                                                         size_t image_size, void *user_data) {
  if (!user_data) return nullptr;
  auto *budget = static_cast<EmbeddedOcrBudget *>(user_data);
  if (!budget->parser) return nullptr;
  if (budget->IsExpired()) {
    ++budget->skipped_count;
    return nullptr;
  }
  static thread_local std::string tls_ocr_result;
  tls_ocr_result =
      budget->parser->RunEmbeddedImageOcr(image_name ? image_name : "", image_buffer, image_size, budget);
  return tls_ocr_result.empty() ? nullptr : tls_ocr_result.c_str();
}

std::string L2OfficeParser::RunEmbeddedArchiveExtract(const std::string &archive_name, const char *archive_buffer,
                                                      size_t archive_size, EmbeddedOcrBudget *budget) {
  constexpr int kMaxEmbeddedArchiveDepth = 4;
  constexpr size_t kMaxEmbeddedArchiveBytes = 64ULL * 1024ULL * 1024ULL;
  constexpr size_t kMaxEmbeddedArchiveTextBytes = 16ULL * 1024ULL * 1024ULL;
  constexpr size_t kMaxEmbeddedArchiveEntries = 1000;

  if (!archive_buffer || archive_size == 0 || archive_size > kMaxEmbeddedArchiveBytes) {
    return "";
  }
  if (budget &&
      (budget->hit_limit || budget->IsArchiveExpired() || budget->archive_depth >= kMaxEmbeddedArchiveDepth)) {
    return "";
  }

  ArchiveDepthGuard depth_guard(budget ? &budget->archive_depth : nullptr);
  const bool ocr_enabled = s_embedded_image_ocr.load(std::memory_order_relaxed);
  ArchiveExtractOptions opts;
  opts.enabled_exts = GetEmbeddedArchiveExts(ocr_enabled);
  opts.max_depth = kMaxEmbeddedArchiveDepth;
  opts.max_entries = kMaxEmbeddedArchiveEntries;
  opts.max_entry_bytes = 50ULL * 1024ULL * 1024ULL;
  opts.max_nested_archive_bytes = kMaxEmbeddedArchiveBytes;

  std::string collected;
  try {
    std::unique_ptr<L1TextParser> l1_parser;
    const ArchiveReader reader;
    std::string archive_err;
    auto item_cb = [&](const ArchiveItem &item) -> bool {
      if (budget && (budget->hit_limit || budget->IsArchiveExpired())) {
        return false;
      }
      if (item.event != ArchiveItemEvent::kData || !item.raw_data || item.raw_size == 0) {
        return true;
      }

      const std::string item_ext = common::NormalizeExtensionLower(item.ext);
      std::string entry_text;
      if (IsSupported(item_ext)) {
        uint32_t sub_timeout_ms = 5000;
        if (budget) {
          if (budget->IsArchiveExpired()) {
            return false;
          }
          const auto now = std::chrono::steady_clock::now();
          const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(budget->deadline - now).count();
          sub_timeout_ms = static_cast<uint32_t>(std::clamp<int64_t>(rem_ms, 100, 60000));
        }
        ExtractedDocument sub_doc;
        // Bypass ParserRegistry::mutex_ by invoking L2OfficeParser::ParseInternal directly.
        ParseInternal(item.virtual_path, item.raw_data, item.raw_size, item.raw_size, item_ext, sub_timeout_ms,
                      &sub_doc, budget);
        entry_text = std::move(sub_doc.utf8_text);
      } else if (common::IsSupportedImageExtension(item_ext)) {
        if (ocr_enabled) {
          entry_text = RunEmbeddedImageOcr(item.virtual_path, item.raw_data, item.raw_size, budget);
        }
      } else if (!item_ext.empty()) {
        if (!l1_parser) {
          l1_parser = std::make_unique<L1TextParser>();
        }
        ParseContext l1_ctx;
        l1_ctx.file_path = item.virtual_path;
        l1_ctx.ext = item_ext;
        l1_ctx.file_size = item.raw_size;
        if (l1_parser->CanHandle(l1_ctx)) {
          l1_parser->Parse(item.raw_data, item.raw_size, item_ext, &entry_text);
        }
      }

      if (!entry_text.empty()) {
        const size_t used_bytes = budget ? budget->archive_text_bytes : collected.size();
        if (used_bytes >= kMaxEmbeddedArchiveTextBytes) {
          if (budget) budget->archive_limit_hit = true;
          return false;
        }
        const size_t remaining_bytes = kMaxEmbeddedArchiveTextBytes - used_bytes;
        if (entry_text.size() > remaining_bytes) {
          entry_text.resize(remaining_bytes);
          TrimIncompleteUtf8Tail(&entry_text);
          if (budget) budget->archive_limit_hit = true;
        }
        if (!entry_text.empty()) {
          if (!collected.empty() && collected.back() != '\n') {
            collected.push_back('\n');
          }
          collected += entry_text;
          if (budget) {
            budget->archive_text_bytes += entry_text.size();
          }
        }
        if (budget && budget->archive_limit_hit) {
          return false;
        }
      }
      return true;
    };

    reader.ExtractFromBuffer(archive_buffer, archive_size, archive_name, "", opts, item_cb, &archive_err);
    if (!archive_err.empty()) {
      LOG_DEBUG("[OfficeParser] Embedded archive '{}' note: {}", archive_name, archive_err);
    }
  } catch (const std::exception &e) {
    LOG_WARN("[OfficeParser] Embedded archive extract failed for {}: {}", archive_name, e.what());
  } catch (...) {
    LOG_WARN("[OfficeParser] Embedded archive extract failed for {} with unknown exception", archive_name);
  }
  return collected;
}

const char *L2OfficeParser::DocToTextArchiveParserCallbackC(const char *archive_name, const char *archive_buffer,
                                                            size_t archive_size, void *user_data) {
  if (!user_data) return nullptr;
  auto *budget = static_cast<EmbeddedOcrBudget *>(user_data);
  if (!budget->parser) return nullptr;
  if (budget->hit_limit || budget->IsArchiveExpired()) {
    return nullptr;
  }
  std::string extracted =
      budget->parser->RunEmbeddedArchiveExtract(archive_name ? archive_name : "", archive_buffer, archive_size, budget);
  if (extracted.empty()) {
    return nullptr;
  }
  static thread_local std::string tls_archive_result;
  tls_archive_result = std::move(extracted);
  return tls_archive_result.c_str();
}

void L2OfficeParser::ExtractWithDocToText(const std::string &file_path, const char *raw_bytes, size_t raw_size,
                                          const std::string &lower_ext, uint32_t timeout_ms, std::string *out_utf8_text,
                                          int *out_dt_status, std::string *out_dt_error, EmbeddedOcrBudget *budget) {
  if (out_dt_status) *out_dt_status = DOCTOTEXT_STATUS_OK;
  if (out_dt_error) out_dt_error->clear();
  const uint32_t effective_timeout_ms = timeout_ms > 0 ? timeout_ms : 60000;
  const uint32_t ocr_budget_ms =
      static_cast<uint32_t>(std::max<uint64_t>(1, (static_cast<uint64_t>(effective_timeout_ms) * 3) / 4));
  EmbeddedOcrBudget fallback_budget;
  EmbeddedOcrBudget *active_budget = budget ? budget : &fallback_budget;
  const bool is_root_budget = (active_budget->parser == nullptr);
  if (is_root_budget) {
    active_budget->parser = this;
    active_budget->budget_ms = ocr_budget_ms;
    active_budget->deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ocr_budget_ms);
  }

  TempFileCleaner temp_cleaner;
  bool enable_logging = false;
  try {
    std::string log_file_path;
    {
      std::lock_guard<std::mutex> lock(g_dt_mutex);
      if (g_dt_logging_enabled && g_dt_file_stream && g_dt_file_stream->is_open()) {
        enable_logging = true;
        log_file_path = MutableDtLogPath();
        *g_dt_file_stream << "\n[DocToText] Parsing: " << file_path << " (ext: " << lower_ext << ")\n" << std::flush;
      }
    }

    std::unique_ptr<DocToTextExtractorParams, decltype(&doctotext_free_extractor_params)> params(
        doctotext_create_extractor_params(), &doctotext_free_extractor_params);
    if (!params) {
      if (out_dt_status) *out_dt_status = DOCTOTEXT_STATUS_ERROR;
      if (out_dt_error) *out_dt_error = "Failed to allocate DocToText extractor parameters";
      return;
    }

    doctotext_extractor_params_set_verbose_logging(params.get(), enable_logging ? 1 : 0);
    if (enable_logging && !log_file_path.empty()) {
      const uint64_t seq = g_dt_tmp_seq.fetch_add(1, std::memory_order_relaxed);
      temp_cleaner.path =
          log_file_path + ".dt." + std::to_string(CurrentProcessId()) + "." + std::to_string(seq) + ".tmp";
      doctotext_extractor_params_set_log_file(params.get(), temp_cleaner.path.c_str());
    } else {
      // DocToText defaults to stderr even with verbose=0; redirect to null device when disabled.
      doctotext_extractor_params_set_log_file(params.get(), kNullDevice);
    }
    doctotext_extractor_params_set_parser_type(params.get(), ResolveDocToTextParserType(lower_ext));
    const bool parse_embedded = s_parse_embedded_files.load(std::memory_order_relaxed);
    const bool parse_doc_images = s_embedded_image_ocr.load(std::memory_order_relaxed);
    doctotext_extractor_params_set_parse_embedded_files(params.get(), parse_embedded ? 1 : 0);
    doctotext_extractor_params_set_parse_document_images(params.get(), parse_doc_images ? 1 : 0);
    if (parse_doc_images) {
      doctotext_extractor_params_set_image_parser_callback(params.get(), &L2OfficeParser::DocToTextImageParserCallbackC,
                                                           active_budget);
    } else {
      doctotext_extractor_params_set_image_parser_callback(params.get(), nullptr, nullptr);
    }
    if (parse_embedded) {
      doctotext_extractor_params_set_archive_parser_callback(
          params.get(), &L2OfficeParser::DocToTextArchiveParserCallbackC, active_budget);
    } else {
      doctotext_extractor_params_set_archive_parser_callback(params.get(), nullptr, nullptr);
    }

    if (raw_bytes != nullptr && !file_path.empty() && (lower_ext == "htm" || lower_ext == "html")) {
      std::error_code ec;
      if (std::filesystem::is_regular_file(common::EncodingUtils::PathFromUtf8(file_path), ec)) {
        const std::string native_hint = common::EncodingUtils::ToNativeAnsiPath(file_path);
        doctotext_extractor_params_set_source_path_hint(params.get(), native_hint.c_str());
      }
    }

    DocToTextException *raw_exc = nullptr;
    doctotext_status dt_status = DOCTOTEXT_STATUS_OK;
    DocToTextExtractedData *raw_data = nullptr;
    if (raw_bytes != nullptr) {
      raw_data = doctotext_process_file_from_buffer_ex(raw_bytes, raw_size, params.get(), &dt_status, &raw_exc);
    } else {
      std::string native_path = common::EncodingUtils::ToNativeAnsiPath(file_path);
      raw_data = doctotext_process_file_ex(native_path.c_str(), params.get(), &dt_status, &raw_exc);
    }
    std::unique_ptr<DocToTextExtractedData, decltype(&doctotext_free_extracted_data)> data(
        raw_data, &doctotext_free_extracted_data);
    std::unique_ptr<DocToTextException, decltype(&doctotext_free_exception)> exc(raw_exc, &doctotext_free_exception);

    if (data) {
      const char *txt = doctotext_extracted_data_get_text(data.get());
      if (txt && *txt) {
        *out_utf8_text = txt;
      }
      if (out_dt_status) *out_dt_status = DOCTOTEXT_STATUS_OK;
    } else {
      std::string dt_err = ExtractDocToTextErrors(exc.get());
      if (dt_status == DOCTOTEXT_STATUS_ENCRYPTED) {
        if (out_dt_status) *out_dt_status = DOCTOTEXT_STATUS_ENCRYPTED;
        if (out_dt_error) {
          *out_dt_error = dt_err.empty() ? "Document is encrypted and requires a password" : std::move(dt_err);
        }
      } else {
        if (out_dt_status) *out_dt_status = DOCTOTEXT_STATUS_ERROR;
        if (out_dt_error) *out_dt_error = std::move(dt_err);
      }
    }

    if (!temp_cleaner.path.empty()) {
      std::error_code ec;
      bool exists = std::filesystem::exists(temp_cleaner.path, ec);
      if (!ec && exists) {
        std::ifstream tmp_ifs(temp_cleaner.path);
        if (tmp_ifs.is_open()) {
          std::string dt_logs((std::istreambuf_iterator<char>(tmp_ifs)), std::istreambuf_iterator<char>());
          tmp_ifs.close();
          std::lock_guard<std::mutex> lock(g_dt_mutex);
          if (g_dt_file_stream && g_dt_file_stream->is_open()) {
            *g_dt_file_stream << dt_logs << std::flush;
          }
        }
      }
    }

    if (enable_logging) {
      std::lock_guard<std::mutex> lock(g_dt_mutex);
      if (g_dt_file_stream && g_dt_file_stream->is_open()) {
        g_dt_file_stream->flush();
      }
    }
    if (is_root_budget && active_budget->hit_limit) {
      LOG_WARN(
          "[OfficeParser] Embedded OCR 3/4 budget reached ({} ms) for '{}': processed {} images, skipped {} remaining "
          "images (document text preserved).",
          active_budget->budget_ms, file_path, active_budget->processed_count, active_budget->skipped_count);
    }
    if (is_root_budget && active_budget->archive_limit_hit) {
      LOG_WARN(
          "[OfficeParser] Embedded archive extraction budget/cap reached ({} ms) for '{}' (extracted {} text bytes).",
          active_budget->budget_ms, file_path, active_budget->archive_text_bytes);
    }
  } catch (const std::exception &e) {
    LOG_WARN("[OfficeParser] ExtractDocToText failed for {}: {}", file_path, e.what());
    if (out_dt_status) *out_dt_status = DOCTOTEXT_STATUS_ERROR;
    if (out_dt_error && out_dt_error->empty()) *out_dt_error = e.what();
    // Graceful fallback to secondary extractors
  } catch (...) {
    LOG_WARN("[OfficeParser] ExtractDocToText failed for {} with unknown exception", file_path);
    if (out_dt_status) *out_dt_status = DOCTOTEXT_STATUS_ERROR;
    if (out_dt_error && out_dt_error->empty()) *out_dt_error = "DocToText unknown internal exception";
    // Graceful fallback to secondary extractors
  }
}

void L2OfficeParser::CheckIdleUnload(double idle_seconds) {
  std::lock_guard<std::mutex> lock(ocr_mutex_);
  if (!ocr_engine_) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  const double elapsed = std::chrono::duration<double>(now - last_embedded_ocr_active_time_).count();
  if (elapsed >= idle_seconds) {
    ocr_engine_.reset();
    LOG_INFO("[OfficeParser] Embedded OCR engine idle for {:.1f}s. Unloaded from memory to reclaim RAM.", elapsed);
    common::SystemEnv::TrimHeap();
  }
}

bool L2OfficeParser::is_embedded_ocr_loaded() const {
  std::lock_guard<std::mutex> lock(ocr_mutex_);
  return ocr_engine_ != nullptr;
}

bool L2OfficeParser::IsSupported(const std::string &ext) const {
  return supported_exts_.find(ToLowerAscii(ext)) != supported_exts_.end();
}

void L2OfficeParser::SetLogging(bool enable, const std::string &log_file_path) {
  std::lock_guard<std::mutex> lock(g_dt_mutex);
  g_dt_logging_enabled = enable;
  if (!log_file_path.empty()) {
    MutableDtLogPath() = log_file_path;
  }
  if (g_dt_file_stream && g_dt_file_stream->is_open()) {
    g_dt_file_stream->close();
  }
  g_dt_file_stream.reset();

  const std::string &dt_log_path = MutableDtLogPath();
  if (g_dt_logging_enabled && !dt_log_path.empty()) {
    try {
      std::filesystem::path p(dt_log_path);
      if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path());
      }
      g_dt_file_stream = std::make_unique<std::ofstream>(dt_log_path, std::ios::app);
      if (g_dt_file_stream->is_open()) {
        *g_dt_file_stream << "\n========================================================\n"
                          << "[DocToText Session Started]\n"
                          << "========================================================\n"
                          << std::flush;
      }
    } catch (...) {
      g_dt_file_stream.reset();
    }
  }
}

void L2OfficeParser::SetParseEmbeddedFiles(bool enable) {
  s_parse_embedded_files.store(enable, std::memory_order_relaxed);
}

bool L2OfficeParser::parse_embedded_files() {
  return s_parse_embedded_files.load(std::memory_order_relaxed);
}

void L2OfficeParser::SetEmbeddedImageOcr(bool enable) {
  s_embedded_image_ocr.store(enable, std::memory_order_relaxed);
}

bool L2OfficeParser::embedded_image_ocr() {
  return s_embedded_image_ocr.load(std::memory_order_relaxed);
}

bool L2OfficeParser::ParseInternal(const std::string &file_path, const char *raw_bytes, size_t raw_size,
                                   uint64_t file_size, const std::string &ext, uint32_t timeout_ms,
                                   ExtractedDocument *out_doc, EmbeddedOcrBudget *shared_budget) {
  if (!out_doc) return false;
  out_doc->utf8_text.clear();
  out_doc->is_scanned_pdf = false;
  out_doc->outcome = ParseOutcome::kOk;
  out_doc->error_message.clear();

  const std::string lower = ToLowerAscii(ext);

  // 1. Primary: Use DocToText (lithiumFlower/doctotext) for comprehensive multi-format extraction
  int dt_status = DOCTOTEXT_STATUS_OK;
  std::string dt_error;
  EmbeddedOcrBudget local_budget;
  EmbeddedOcrBudget *active_budget = shared_budget ? shared_budget : &local_budget;
  ExtractWithDocToText(file_path, raw_bytes, raw_size, lower, timeout_ms, &out_doc->utf8_text, &dt_status, &dt_error,
                       active_budget);
  const EmbeddedOcrBudget &ocr_budget = *active_budget;

  // Never fall back to raw stream/ZIP scanners on encrypted documents (avoids scanned-PDF false positives).
  if (dt_status == DOCTOTEXT_STATUS_ENCRYPTED) {
    out_doc->utf8_text.clear();
    out_doc->is_scanned_pdf = false;
    out_doc->outcome = ParseOutcome::kEncrypted;
    out_doc->error_message =
        dt_error.empty() ? "Document is encrypted and requires a password" : std::move(dt_error);
    return false;
  }

  // 2. Secondary / Fallback: Only run structured OOXML/PDF fallback (or L1 text fallback for plain .xml) when DocToText
  // reported an error.
  if (dt_status != DOCTOTEXT_STATUS_OK && !HasMeaningfulText(out_doc->utf8_text)) {
    const bool fb_ok =
        ApplyFallbackExtractor(file_path, raw_bytes, raw_size, lower, &out_doc->utf8_text, &out_doc->is_scanned_pdf);
    if (fb_ok && (lower == "xml" || lower == "htm" || lower == "html")) {
      dt_status = DOCTOTEXT_STATUS_OK;
    }
  }

  // 3. Sanitize UTF-8 output before counting Unicode codepoints
  if (!out_doc->utf8_text.empty()) {
    std::string sanitized;
    sanitized.reserve(out_doc->utf8_text.size());
    utf8::replace_invalid(out_doc->utf8_text.begin(), out_doc->utf8_text.end(), std::back_inserter(sanitized), ' ');
    out_doc->utf8_text = std::move(sanitized);
  }

  // 4. Flag scanned / image-only PDFs that still lack meaningful text (> 10 KB & < 15 codepoints)
  if (lower == "pdf") {
    const size_t non_ws_codepoints = CountNonWhitespaceCodepoints(out_doc->utf8_text);
    const uint64_t effective_size = (raw_bytes != nullptr) ? raw_size : (file_size > 0 ? file_size : GetFileSize(file_path));
    if (non_ws_codepoints < 15 && effective_size > 10ULL * 1024ULL) {
      out_doc->is_scanned_pdf = true;
    }
  }

  auto build_budget_msg = [&ocr_budget](bool has_text) {
    return "Embedded image OCR budget (" + std::to_string(ocr_budget.budget_ms) + " ms) reached after " +
           std::to_string(ocr_budget.processed_count) + " images; skipped " +
           std::to_string(ocr_budget.skipped_count) + " images (" +
           (has_text ? "document text preserved)" : "no document text extracted)");
  };

  const bool has_text = HasMeaningfulText(out_doc->utf8_text);
  if (has_text || (lower == "pdf" && (out_doc->is_scanned_pdf || dt_status == DOCTOTEXT_STATUS_OK))) {
    if (ocr_budget.hit_limit) {
      out_doc->outcome = ParseOutcome::kPartialOcr;
      out_doc->error_message = build_budget_msg(has_text);
    } else {
      out_doc->outcome = ParseOutcome::kOk;
    }
    return true;
  }

  if (dt_status == DOCTOTEXT_STATUS_OK && !ocr_budget.hit_limit) {
    out_doc->utf8_text.clear();
    out_doc->outcome = ParseOutcome::kEmptyContent;
    out_doc->error_message =
        "Document contains no extractable text (empty body, images without text, macros, or links only)";
    return true;
  }

  out_doc->outcome = ParseOutcome::kFailed;
  if (!dt_error.empty()) {
    out_doc->error_message = std::move(dt_error);
  } else if (ocr_budget.hit_limit) {
    out_doc->error_message = build_budget_msg(false);
  } else {
    out_doc->error_message = "Failed to extract text from document (empty or unsupported structure)";
  }
  return false;
}

bool L2OfficeParser::Parse(const std::string &file_path, const std::string &ext, std::string *out_utf8_text,
                           bool *is_scanned_pdf) {
  if (!out_utf8_text) return false;
  out_utf8_text->clear();
  if (is_scanned_pdf) *is_scanned_pdf = false;

  ExtractedDocument doc;
  const bool ok = ParseInternal(file_path, nullptr, 0, 0, ext, 60000, &doc);
  *out_utf8_text = std::move(doc.utf8_text);
  if (is_scanned_pdf) *is_scanned_pdf = doc.is_scanned_pdf;
  return ok && doc.outcome != ParseOutcome::kEmptyContent;
}

bool L2OfficeParser::ParseDocx(const std::string &file_path, std::string *out_utf8) {
  ZipFileScope zip_scope;
  if (!zip_scope.Open(file_path)) {
    return false;
  }
  return ExtractDocxFromZip(zip_scope.zip(), out_utf8);
}

bool L2OfficeParser::ParseXlsx(const std::string &file_path, std::string *out_utf8) {
  ZipFileScope zip_scope;
  if (!zip_scope.Open(file_path)) {
    return false;
  }
  return ExtractXlsxFromZip(zip_scope.zip(), out_utf8);
}

bool L2OfficeParser::ParsePptx(const std::string &file_path, std::string *out_utf8) {
  ZipFileScope zip_scope;
  if (!zip_scope.Open(file_path)) {
    return false;
  }
  return ExtractPptxFromZip(zip_scope.zip(), out_utf8);
}

bool L2OfficeParser::ParsePdf(const std::string &file_path, std::string *out_utf8, bool *is_scanned) {
  if (is_scanned) *is_scanned = false;
  if (!out_utf8) return false;
  out_utf8->clear();

  auto ifs = common::EncodingUtils::OpenIfstream(file_path, std::ios::binary);
  if (!ifs.is_open()) {
    return false;
  }

  std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  ifs.close();
  return ExtractPdfFromBytes(content, GetFileSize(file_path), out_utf8, is_scanned);
}

std::string L2OfficeParser::ExtractXmlText(const std::string &xml_content, bool insert_newlines) {
  std::string result;
  result.reserve(xml_content.size() / 3);

  bool in_tag = false;
  std::string tag_name;

  for (size_t i = 0; i < xml_content.size(); ++i) {
    char c = xml_content[i];
    if (c == '<') {
      in_tag = true;
      tag_name.clear();
    } else if (c == '>') {
      in_tag = false;
      // Emit line break on paragraph or table row boundary
      if (insert_newlines) {
        if (tag_name == "/w:p" || tag_name == "w:p" || tag_name == "/a:p" || tag_name == "a:p" || tag_name == "w:br" ||
            tag_name == "a:br" || tag_name == "/row" || tag_name == "/tr") {
          result.push_back('\n');
        } else if (tag_name == "w:tab") {
          result.push_back('\t');
        }
      }
    } else {
      if (in_tag) {
        if (!std::isspace(static_cast<unsigned char>(c)) && tag_name.size() < 16) {
          tag_name.push_back(c);
        }
      } else {
        result.push_back(c);
      }
    }
  }

  return UnescapeXmlEntities(result);
}

std::string L2OfficeParser::UnescapeXmlEntities(const std::string &text) {
  std::string result;
  result.reserve(text.size());

  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '&') {
      if (text.compare(i, 4, "&lt;") == 0) {
        result.push_back('<');
        i += 3;
      } else if (text.compare(i, 4, "&gt;") == 0) {
        result.push_back('>');
        i += 3;
      } else if (text.compare(i, 5, "&amp;") == 0) {
        result.push_back('&');
        i += 4;
      } else if (text.compare(i, 6, "&quot;") == 0) {
        result.push_back('"');
        i += 5;
      } else if (text.compare(i, 6, "&apos;") == 0) {
        result.push_back('\'');
        i += 5;
      } else {
        result.push_back(text[i]);
      }
    } else {
      result.push_back(text[i]);
    }
  }

  return result;
}

bool L2OfficeParser::Parse(const ParseContext &ctx, ExtractedDocument *out_doc) {
  if (!out_doc) {
    return false;
  }
  out_doc->page_count = 1;
  const uint32_t effective_timeout_ms = ctx.timeout_ms > 0 ? ctx.timeout_ms : 60000;
  return ParseInternal(ctx.file_path, nullptr, 0, ctx.file_size, ctx.ext, effective_timeout_ms, out_doc);
}

bool L2OfficeParser::ParseBuffer(const char *raw_bytes, size_t raw_size, const ParseContext &ctx,
                                 ExtractedDocument *out_doc) {
  if (!out_doc) {
    return false;
  }
  out_doc->page_count = 1;
  if (raw_size > 0 && !raw_bytes) {
    out_doc->outcome = ParseOutcome::kFailed;
    out_doc->error_message = "Null buffer provided to L2OfficeParser";
    return false;
  }
  const uint32_t effective_timeout_ms = ctx.timeout_ms > 0 ? ctx.timeout_ms : 60000;
  return ParseInternal(ctx.file_path, raw_bytes ? raw_bytes : "", raw_size, raw_size, ctx.ext, effective_timeout_ms,
                       out_doc);
}

bool L2OfficeParser::ParseStream(std::istream &stream, const ParseContext &ctx, ExtractedDocument *out_doc) {
  if (!out_doc) {
    return false;
  }
  std::string buffer;
  constexpr size_t kMaxStreamSize = 128ULL * 1024 * 1024;
  if (ctx.file_size > 0 && ctx.file_size <= kMaxStreamSize) {
    buffer.reserve(ctx.file_size);
  }
  char chunk[65536];
  while (stream.read(chunk, sizeof(chunk)) || stream.gcount() > 0) {
    const size_t count = static_cast<size_t>(stream.gcount());
    if (buffer.size() + count > kMaxStreamSize) {
      out_doc->outcome = ParseOutcome::kFailed;
      out_doc->error_message = "Input stream exceeds maximum buffer size";
      return false;
    }
    buffer.append(chunk, count);
  }
  return ParseBuffer(buffer.data(), buffer.size(), ctx, out_doc);
}

}  // namespace worker
}  // namespace snowrevery
