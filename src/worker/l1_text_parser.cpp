#include "worker/l1_text_parser.h"

#include <iconv.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "common/encoding_utils.h"
#include "uchardet/uchardet.h"
#include "utf8.h"

namespace snowrevery {
namespace worker {

namespace {

// 跨平台适配 iconv 的入参类型差异：
// - POSIX / glibc / MSYS2 GNU libiconv 期望 `char** inbuf`
// - WinIconv / BSD 等期望 `const char** inbuf`
template <typename T>
struct IconvCaller;

template <typename CdType>
struct IconvCaller<size_t (*)(CdType, char **, size_t *, char **, size_t *)> {
  static size_t Call(size_t (*func)(CdType, char **, size_t *, char **, size_t *), CdType cd, const char *in_bytes,
                     size_t *in_left, char **out_ptr, size_t *out_left) {
    char *in_ptr = const_cast<char *>(in_bytes);
    return func(cd, &in_ptr, in_left, out_ptr, out_left);
  }
};

template <typename CdType>
struct IconvCaller<size_t (*)(CdType, const char **, size_t *, char **, size_t *)> {
  static size_t Call(size_t (*func)(CdType, const char **, size_t *, char **, size_t *), CdType cd,
                     const char *in_bytes, size_t *in_left, char **out_ptr, size_t *out_left) {
    const char *in_ptr = in_bytes;
    return func(cd, &in_ptr, in_left, out_ptr, out_left);
  }
};

template <typename Fn, typename CdType>
inline size_t SafeIconv(Fn func, CdType cd, const char *in_bytes, size_t *in_left, char **out_ptr, size_t *out_left) {
  return IconvCaller<Fn>::Call(func, cd, in_bytes, in_left, out_ptr, out_left);
}

}  // namespace

L1TextParser::L1TextParser() = default;
L1TextParser::~L1TextParser() = default;

std::string L1TextParser::DetectEncoding(const char *raw_bytes, size_t raw_size) {
  if (!raw_bytes || raw_size == 0) {
    return "UTF-8";
  }

  // Fast check: BOM detection
  if (raw_size >= 3 && static_cast<uint8_t>(raw_bytes[0]) == 0xEF && static_cast<uint8_t>(raw_bytes[1]) == 0xBB &&
      static_cast<uint8_t>(raw_bytes[2]) == 0xBF) {
    return "UTF-8";
  }
  if (raw_size >= 2 && static_cast<uint8_t>(raw_bytes[0]) == 0xFF && static_cast<uint8_t>(raw_bytes[1]) == 0xFE) {
    return "UTF-16LE";
  }
  if (raw_size >= 2 && static_cast<uint8_t>(raw_bytes[0]) == 0xFE && static_cast<uint8_t>(raw_bytes[1]) == 0xFF) {
    return "UTF-16BE";
  }

  uchardet_t handle = uchardet_new();
  if (!handle) {
    return "UTF-8";
  }

  // Probe up to first 64KB for speed and accuracy
  size_t probe_len = std::min<size_t>(raw_size, 65536);
  uchardet_handle_data(handle, raw_bytes, probe_len);
  uchardet_data_end(handle);

  const char *enc = uchardet_get_charset(handle);
  std::string result = (enc && enc[0] != '\0') ? enc : "UTF-8";
  uchardet_delete(handle);

  // Normalize encoding names to standard uppercase
  std::transform(result.begin(), result.end(), result.begin(), ::toupper);
  return result;
}

bool L1TextParser::ConvertToUtf8(const char *in_bytes, size_t in_size, const std::string &from_encoding,
                                 std::string *out_utf8) {
  if (!out_utf8) {
    return false;
  }
  if (in_size == 0) {
    out_utf8->clear();
    return true;
  }

  const iconv_t invalid_cd = reinterpret_cast<iconv_t>(-1);  // NOLINT(performance-no-int-to-ptr)
  iconv_t cd = iconv_open("UTF-8//IGNORE", from_encoding.c_str());
  if (cd == invalid_cd) {
    // Fallback: try without //IGNORE
    cd = iconv_open("UTF-8", from_encoding.c_str());
    if (cd == invalid_cd) {
      return false;
    }
  }

  size_t in_left = in_size;
  size_t out_capacity = in_size * 4 + 64;
  std::vector<char> out_buf(out_capacity);
  char *out_ptr = out_buf.data();
  size_t out_left = out_capacity;

  size_t res = SafeIconv(&iconv, cd, in_bytes, &in_left, &out_ptr, &out_left);
  iconv_close(cd);

  if (res == static_cast<size_t>(-1) && out_left == out_capacity) {
    return false;
  }

  size_t written = out_capacity - out_left;
  out_utf8->assign(out_buf.data(), written);
  return true;
}

void L1TextParser::CleanControlChars(std::string *text) {
  if (!text || text->empty()) {
    return;
  }

  std::string clean;
  clean.reserve(text->size());

  for (char c : *text) {
    unsigned char uc = static_cast<unsigned char>(c);
    // Retain newline, carriage return, tab, and printable/non-ASCII bytes
    if (uc == '\n' || uc == '\r' || uc == '\t' || (uc >= 0x20 && uc != 0x7F)) {
      clean.push_back(c);
    }
  }

  *text = std::move(clean);
}

void L1TextParser::StripHtmlTags(std::string *text) {
  if (!text || text->empty()) {
    return;
  }

  std::string plain;
  plain.reserve(text->size());
  bool inside_tag = false;

  for (size_t i = 0; i < text->size(); ++i) {
    char c = (*text)[i];
    if (c == '<') {
      inside_tag = true;
    } else if (c == '>') {
      inside_tag = false;
      plain.push_back(' ');  // Space separator for block elements
    } else if (!inside_tag) {
      plain.push_back(c);
    }
  }

  *text = std::move(plain);
}

void L1TextParser::StripRtfTags(std::string *text) {
  if (!text || text->empty()) {
    return;
  }

  std::string plain;
  plain.reserve(text->size());
  bool in_control = false;

  for (size_t i = 0; i < text->size(); ++i) {
    char c = (*text)[i];
    if (c == '{' || c == '}') {
      continue;
    }
    if (c == '\\') {
      in_control = true;
      continue;
    }
    if (in_control) {
      if (std::isspace(static_cast<unsigned char>(c)) || c == ';' || c == '\n') {
        in_control = false;
      }
      continue;
    }
    plain.push_back(c);
  }

  *text = std::move(plain);
}

bool L1TextParser::Parse(const char *raw_bytes, size_t raw_size, const std::string &ext, std::string *out_utf8_text) {
  if (!out_utf8_text) {
    return false;
  }
  if (!raw_bytes || raw_size == 0) {
    out_utf8_text->clear();
    return true;
  }

  // 1. Detect encoding
  std::string encoding = DetectEncoding(raw_bytes, raw_size);

  // Skip UTF-8 BOM if present
  const char *content_start = raw_bytes;
  size_t content_size = raw_size;
  if (raw_size >= 3 && static_cast<uint8_t>(raw_bytes[0]) == 0xEF && static_cast<uint8_t>(raw_bytes[1]) == 0xBB &&
      static_cast<uint8_t>(raw_bytes[2]) == 0xBF) {
    content_start += 3;
    content_size -= 3;
    encoding = "UTF-8";
  }

  // 2. Convert to UTF-8
  std::string utf8_content;
  if (encoding == "UTF-8" || encoding == "ASCII" || encoding == "US-ASCII") {
    utf8_content.assign(content_start, content_size);
  } else {
    if (!ConvertToUtf8(content_start, content_size, encoding, &utf8_content)) {
      // Fallback: copy as-is and sanitize
      utf8_content.assign(content_start, content_size);
    }
  }

  // 3. Ensure valid UTF-8 sequence
  if (!utf8::is_valid(utf8_content.begin(), utf8_content.end())) {
    std::string sanitized;
    utf8::replace_invalid(utf8_content.begin(), utf8_content.end(), std::back_inserter(sanitized));
    utf8_content = std::move(sanitized);
  }

  // 4. Strip markup tags if applicable
  if (ext == "html" || ext == "htm" || ext == "xml") {
    StripHtmlTags(&utf8_content);
  } else if (ext == "rtf") {
    StripRtfTags(&utf8_content);
  }

  // 5. Clean non-printable control characters
  CleanControlChars(&utf8_content);

  *out_utf8_text = std::move(utf8_content);
  return true;
}

bool L1TextParser::ParseFile(const std::string &file_path, const std::string &ext, std::string *out_utf8_text) {
  if (!out_utf8_text) {
    return false;
  }

  auto ifs = common::EncodingUtils::OpenIfstream(file_path, std::ios::binary);
  if (!ifs.is_open()) {
    return false;
  }

  std::string buffer((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  return Parse(buffer.data(), buffer.size(), ext, out_utf8_text);
}

bool L1TextParser::CanHandle(const ParseContext &ctx) const {
  // L1 text/code parser acts as the general fallback parser in the chain
  return !ctx.file_path.empty() || !ctx.ext.empty();
}

bool L1TextParser::Parse(const ParseContext &ctx, ExtractedDocument *out_doc) {
  if (!out_doc) {
    return false;
  }
  out_doc->is_scanned_pdf = false;
  out_doc->page_count = 1;
  out_doc->outcome = ParseOutcome::kOk;
  out_doc->error_message.clear();
  if (!ParseFile(ctx.file_path, ctx.ext, &out_doc->utf8_text)) {
    out_doc->outcome = ParseOutcome::kFailed;
    out_doc->error_message = "Cannot open text file for reading";
    return false;
  }
  return true;
}

bool L1TextParser::ParseBuffer(const char *raw_bytes, size_t raw_size, const ParseContext &ctx,
                               ExtractedDocument *out_doc) {
  if (!out_doc) {
    return false;
  }
  out_doc->utf8_text.clear();
  out_doc->is_scanned_pdf = false;
  out_doc->page_count = 1;
  out_doc->metadata_json.clear();
  out_doc->outcome = ParseOutcome::kOk;
  out_doc->error_message.clear();

  if (raw_size > 0 && !raw_bytes) {
    out_doc->outcome = ParseOutcome::kFailed;
    out_doc->error_message = "Null buffer provided to L1TextParser";
    return false;
  }
  if (!Parse(raw_bytes ? raw_bytes : "", raw_size, ctx.ext, &out_doc->utf8_text)) {
    out_doc->outcome = ParseOutcome::kFailed;
    out_doc->error_message = "Failed to decode text buffer";
    return false;
  }
  if (out_doc->utf8_text.empty()) {
    out_doc->outcome = ParseOutcome::kEmptyContent;
  }
  return true;
}

bool L1TextParser::ParseStream(std::istream &stream, const ParseContext &ctx, ExtractedDocument *out_doc) {
  if (!out_doc) {
    return false;
  }
  out_doc->utf8_text.clear();
  out_doc->is_scanned_pdf = false;
  out_doc->page_count = 1;
  out_doc->metadata_json.clear();

  std::string buffer;
  if (ctx.file_size > 0 && ctx.file_size <= 64ULL * 1024ULL * 1024ULL) {
    buffer.reserve(ctx.file_size);
  }
  constexpr size_t kChunkSize = 65536;
  char chunk[kChunkSize];
  size_t total_read = 0;
  constexpr size_t kMaxStreamSize = 64ULL * 1024ULL * 1024ULL;  // 64MB safeguard
  while (stream.read(chunk, kChunkSize) || stream.gcount() > 0) {
    size_t count = static_cast<size_t>(stream.gcount());
    if (total_read + count > kMaxStreamSize) {
      break;
    }
    buffer.append(chunk, count);
    total_read += count;
  }

  return Parse(buffer.data(), buffer.size(), ctx.ext, &out_doc->utf8_text);
}

}  // namespace worker
}  // namespace snowrevery
