// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include "worker/ocr/image_decoder.h"

#include <algorithm>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstring>
#include <fstream>
#include <locale>
#include <memory>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <sstream>
#include <unordered_set>

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_GIF
#define STBI_NO_STDIO
#include "stb_image.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

#include "common/encoding_utils.h"

namespace snowrevery {
namespace worker {
namespace ocr {

namespace {

uint16_t ReadU16Le(const uint8_t *p) {
  return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8U));
}

uint32_t ReadU32Le(const uint8_t *p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8U) | (static_cast<uint32_t>(p[2]) << 16U) |
         (static_cast<uint32_t>(p[3]) << 24U);
}

uint16_t ReadU16Be(const uint8_t *p) {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8U) | static_cast<uint16_t>(p[1]));
}

uint32_t ReadU32Be(const uint8_t *p) {
  return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) |
         (static_cast<uint32_t>(p[2]) << 8U) | static_cast<uint32_t>(p[3]);
}

uint64_t ReadU64Be(const uint8_t *p) {
  return (static_cast<uint64_t>(ReadU32Be(p)) << 32U) | static_cast<uint64_t>(ReadU32Be(p + 4));
}

void WriteU32Le(uint8_t *p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v & 0xFFU);
  p[1] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
  p[2] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
  p[3] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
}

std::string TrimAsciiSpaces(const std::string &s) {
  size_t start = 0;
  while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r')) {
    ++start;
  }
  size_t end = s.size();
  while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r')) {
    --end;
  }
  return s.substr(start, end - start);
}

void AppendRecognizedRowsDedup(const std::string &frame_text, std::unordered_set<std::string> &seen_rows,
                               std::string &merged_text) {
  std::istringstream iss(frame_text);
  std::string row;
  while (std::getline(iss, row)) {
    const std::string key = TrimAsciiSpaces(row);
    if (key.empty()) continue;
    if (seen_rows.insert(key).second) {
      if (!merged_text.empty()) merged_text += "\n";
      merged_text += row;
    }
  }
}

bool ReadFileToBuffer(const std::string &file_path, uint64_t max_bytes, std::vector<uint8_t> *out_buf) {
  if (!out_buf) return false;
  out_buf->clear();
  auto ifs = common::EncodingUtils::OpenIfstream(file_path, std::ios::binary | std::ios::ate);
  if (!ifs.is_open()) return false;
  const auto end_pos = ifs.tellg();
  if (end_pos <= 0) return false;
  const uint64_t file_size = static_cast<uint64_t>(end_pos);
  if ((max_bytes > 0 && file_size > max_bytes) || file_size > static_cast<uint64_t>(INT_MAX)) {
    return false;
  }
  ifs.seekg(0, std::ios::beg);
  out_buf->resize(static_cast<size_t>(file_size));
  ifs.read(reinterpret_cast<char *>(out_buf->data()), static_cast<std::streamsize>(file_size));
  return ifs.gcount() == static_cast<std::streamsize>(file_size);
}

}  // namespace

bool IsJpegHeader(const uint8_t *buf, size_t size) {
  return buf && size >= 3 && buf[0] == 0xFF && buf[1] == 0xD8 && buf[2] == 0xFF;
}

bool IsTiffHeader(const uint8_t *buf, size_t size) {
  if (!buf || size < 4) return false;
  return (buf[0] == 'I' && buf[1] == 'I' && buf[2] == 0x2A && buf[3] == 0x00) ||
         (buf[0] == 'M' && buf[1] == 'M' && buf[2] == 0x00 && buf[3] == 0x2A);
}

bool IsGifHeader(const uint8_t *buf, size_t size) {
  if (!buf || size < 6) return false;
  return buf[0] == 'G' && buf[1] == 'I' && buf[2] == 'F' && buf[3] == '8' && (buf[4] == '7' || buf[4] == '9') &&
         buf[5] == 'a';
}

bool IsFitsHeader(const uint8_t *buf, size_t size) {
  return buf && size >= 9 && std::memcmp(buf, "SIMPLE  =", 9) == 0;
}

bool TryParseFitsHeader(const uint8_t *buf, size_t size, FitsHeaderInfo *out_info) {
  if (!IsFitsHeader(buf, size) || size < 2880) return false;

  auto parse_int = [](const std::string &s, int *out) -> bool {
    if (s.empty() || !out) return false;
    int v = 0;
    const char *begin = s.data();
    const char *end = begin + s.size();
    const auto res = std::from_chars(begin, end, v);
    if (res.ec != std::errc() || res.ptr != end) return false;
    *out = v;
    return true;
  };
  auto parse_double = [](const std::string &s, double *out) -> bool {
    if (s.empty() || !out) return false;
    std::istringstream iss(s);
    iss.imbue(std::locale::classic());
    double v = 0.0;
    if (!(iss >> v)) return false;
    char extra = '\0';
    if (iss >> extra) return false;
    if (!std::isfinite(v)) return false;
    *out = v;
    return true;
  };

  FitsHeaderInfo info;
  bool simple_true = false;
  bool found_end = false;
  constexpr size_t kBlock = 2880;
  const size_t max_blocks = (std::min)(size / kBlock, size_t{256});

  for (size_t blk = 0; blk < max_blocks && !found_end; ++blk) {
    const size_t base = blk * kBlock;
    for (size_t card_idx = 0; card_idx < 36; ++card_idx) {
      std::string card(reinterpret_cast<const char *>(buf + base + card_idx * 80), 80);
      const std::string key = TrimAsciiSpaces(card.substr(0, 8));
      if (key == "END") {
        info.data_offset = (blk + 1) * kBlock;
        found_end = true;
        break;
      }
      if (card.size() < 10 || card[8] != '=' || card[9] != ' ') continue;
      std::string val = card.substr(10);
      if (!val.empty()) {
        const size_t q0 = val.find('\'');
        const size_t slash = val.find('/');
        if (slash != std::string::npos && (q0 == std::string::npos || slash < q0)) {
          val.resize(slash);
        }
      }
      val = TrimAsciiSpaces(val);
      if (key == "SIMPLE") {
        simple_true = (!val.empty() && val[0] == 'T');
      } else if (key == "BITPIX") {
        if (!parse_int(val, &info.bitpix)) return false;
      } else if (key == "NAXIS") {
        if (!parse_int(val, &info.naxis)) return false;
      } else if (key == "NAXIS1") {
        if (!parse_int(val, &info.width)) return false;
      } else if (key == "NAXIS2") {
        if (!parse_int(val, &info.height)) return false;
      } else if (key == "NAXIS3") {
        if (!parse_int(val, &info.channels)) return false;
      } else if (key == "BSCALE") {
        if (!parse_double(val, &info.bscale)) return false;
      } else if (key == "BZERO") {
        if (!parse_double(val, &info.bzero)) return false;
      }
    }
  }

  if (!found_end || !simple_true) return false;
  if (info.naxis < 2 || info.naxis > 3 || info.width <= 0 || info.height <= 0 || info.width > 32768 ||
      info.height > 32768) {
    return false;
  }
  if (info.naxis == 2) info.channels = 1;
  if (info.channels != 1 && info.channels != 3) return false;
  if (info.bitpix != 8 && info.bitpix != 16 && info.bitpix != 32 && info.bitpix != -32 && info.bitpix != -64) {
    return false;
  }
  if (out_info) *out_info = info;
  return true;
}

bool TryParseAliasPixHeader(const uint8_t *buf, size_t size, int *out_width, int *out_height, int *out_bpp) {
  if (!buf || size < 10) return false;
  const int width = static_cast<int>(ReadU16Be(buf + 0));
  const int height = static_cast<int>(ReadU16Be(buf + 2));
  const int bpp = static_cast<int>(ReadU16Be(buf + 8));
  if (width <= 0 || height <= 0 || (bpp != 24 && bpp != 8)) return false;
  const uint64_t total_pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
  if (total_pixels > 64ULL * 1024ULL * 1024ULL) return false;
  if (out_width) *out_width = width;
  if (out_height) *out_height = height;
  if (out_bpp) *out_bpp = bpp;
  return true;
}

bool DecodeFitsFromMemory(const uint8_t *buf, size_t size, cv::Mat *out_bgr) {
  if (!out_bgr) return false;
  FitsHeaderInfo info;
  if (!TryParseFitsHeader(buf, size, &info)) return false;

  const uint64_t plane_pixels = static_cast<uint64_t>(info.width) * static_cast<uint64_t>(info.height);
  if (plane_pixels > 64ULL * 1024ULL * 1024ULL) return false;
  const size_t elem_bytes = static_cast<size_t>(std::abs(info.bitpix) / 8);
  const uint64_t needed_bytes = plane_pixels * static_cast<uint64_t>(info.channels) * static_cast<uint64_t>(elem_bytes);
  if (info.data_offset > size || needed_bytes > size - info.data_offset) return false;

  const uint8_t *data = buf + info.data_offset;
  std::vector<cv::Mat> bgr_planes(static_cast<size_t>(info.channels));

  if (info.bitpix == 8 && info.bscale == 1.0 && info.bzero == 0.0) {
    for (int c = 0; c < info.channels; ++c) {
      cv::Mat plane(info.height, info.width, CV_8U);
      if (!plane.isContinuous()) return false;
      const uint8_t *src = data + static_cast<size_t>(c) * plane_pixels;
      std::memcpy(plane.data, src, static_cast<size_t>(plane_pixels));
      const int dst_idx = (info.channels == 3) ? (2 - c) : 0;
      bgr_planes[static_cast<size_t>(dst_idx)] = std::move(plane);
    }
  } else {
    for (int c = 0; c < info.channels; ++c) {
      cv::Mat fplane(info.height, info.width, CV_64F);
      if (!fplane.isContinuous()) return false;
      const uint8_t *src = data + static_cast<size_t>(c) * plane_pixels * elem_bytes;
      auto *dst = reinterpret_cast<double *>(fplane.data);
      for (uint64_t i = 0; i < plane_pixels; ++i) {
        const uint8_t *p = src + i * elem_bytes;
        double raw_v = 0.0;
        if (info.bitpix == 8) {
          raw_v = static_cast<double>(p[0]);
        } else if (info.bitpix == 16) {
          raw_v = static_cast<double>(static_cast<int16_t>(ReadU16Be(p)));
        } else if (info.bitpix == 32) {
          raw_v = static_cast<double>(static_cast<int32_t>(ReadU32Be(p)));
        } else if (info.bitpix == -32) {
          const uint32_t bits = ReadU32Be(p);
          float fv = 0.0f;
          std::memcpy(&fv, &bits, sizeof(fv));
          raw_v = std::isfinite(fv) ? static_cast<double>(fv) : 0.0;
        } else {
          const uint64_t bits = ReadU64Be(p);
          double dv = 0.0;
          std::memcpy(&dv, &bits, sizeof(dv));
          raw_v = std::isfinite(dv) ? dv : 0.0;
        }
        const double scaled = raw_v * info.bscale + info.bzero;
        dst[i] = std::isfinite(scaled) ? scaled : 0.0;
      }
      cv::Mat norm_u8;
      cv::normalize(fplane, norm_u8, 0.0, 255.0, cv::NORM_MINMAX, CV_8U);
      const int dst_idx = (info.channels == 3) ? (2 - c) : 0;
      bgr_planes[static_cast<size_t>(dst_idx)] = std::move(norm_u8);
    }
  }

  cv::Mat assembled;
  if (info.channels == 1) {
    cv::cvtColor(bgr_planes[0], assembled, cv::COLOR_GRAY2BGR);
  } else {
    cv::merge(bgr_planes, assembled);
  }
  // FITS pixel coordinates originate at the bottom-left (Y increases upwards).
  cv::flip(assembled, *out_bgr, 0);
  return true;
}

bool DecodeAliasPixFromMemory(const uint8_t *buf, size_t size, cv::Mat *out_bgr) {
  if (!out_bgr) return false;
  int width = 0;
  int height = 0;
  int bpp = 0;
  if (!TryParseAliasPixHeader(buf, size, &width, &height, &bpp)) return false;

  const uint64_t total_pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
  const size_t px_bytes = (bpp == 24) ? 3U : 1U;
  cv::Mat img(height, width, (bpp == 24) ? CV_8UC3 : CV_8UC1);
  if (!img.isContinuous()) return false;

  uint8_t *dst = img.data;
  uint64_t written = 0;
  size_t pos = 10;

  while (pos < size && written < total_pixels) {
    const uint8_t run = buf[pos++];
    if (run == 0 || px_bytes > size - pos || run > total_pixels - written) {
      return false;
    }
    if (px_bytes == 3) {
      const uint8_t b = buf[pos];
      const uint8_t g = buf[pos + 1];
      const uint8_t r = buf[pos + 2];
      for (uint8_t k = 0; k < run; ++k) {
        const size_t idx = static_cast<size_t>(written + k) * 3U;
        dst[idx + 0] = b;
        dst[idx + 1] = g;
        dst[idx + 2] = r;
      }
    } else {
      std::memset(dst + written, buf[pos], run);
    }
    pos += px_bytes;
    written += run;
  }

  if (written != total_pixels) return false;
  if (bpp == 8) {
    cv::cvtColor(img, *out_bgr, cv::COLOR_GRAY2BGR);
  } else {
    *out_bgr = std::move(img);
  }
  return true;
}

bool TryParseHeaderlessDib(const uint8_t *buf, size_t size, int *out_width, int *out_height,
                           uint64_t *out_data_offset) {
  if (!buf || size < 40) return false;
  if (buf[0] == 'B' && buf[1] == 'M') return false;

  const uint32_t bi_size = ReadU32Le(buf);
  if (bi_size != 40 && bi_size != 52 && bi_size != 56 && bi_size != 108 && bi_size != 124) {
    return false;
  }

  const int32_t width = static_cast<int32_t>(ReadU32Le(buf + 4));
  const int32_t raw_height = static_cast<int32_t>(ReadU32Le(buf + 8));
  if (width <= 0 || width > 65536 || raw_height == 0 || raw_height == INT32_MIN || std::abs(raw_height) > 65536) {
    return false;
  }

  const uint16_t planes = ReadU16Le(buf + 12);
  const uint16_t bpp = ReadU16Le(buf + 14);
  const uint32_t comp = ReadU32Le(buf + 16);
  const uint32_t clr_used = ReadU32Le(buf + 32);
  if (planes != 1 || (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32)) {
    return false;
  }
  if (comp != 0 && comp != 1 && comp != 2 && comp != 3 && comp != 6) {
    return false;
  }
  if ((bpp <= 8 && clr_used > (1U << bpp)) || (bpp > 8 && clr_used > 256U)) {
    return false;
  }

  uint64_t mask_bytes = 0;
  if (bi_size == 40 && (bpp == 16 || bpp == 32)) {
    if (comp == 3) {
      mask_bytes = 12;
    } else if (comp == 6) {
      mask_bytes = 16;
    }
  }
  const uint64_t palette_entries = (bpp <= 8) ? (clr_used > 0 ? clr_used : (1ULL << bpp)) : clr_used;
  const uint64_t off_bits_u64 = 14ULL + bi_size + mask_bytes + palette_entries * 4ULL;

  if (out_width) *out_width = static_cast<int>(width);
  if (out_height) *out_height = std::abs(raw_height);
  if (out_data_offset) *out_data_offset = off_bits_u64;
  return true;
}

bool TryWrapHeaderlessDibAsBmp(const uint8_t *buf, size_t size, std::vector<uint8_t> *out_bmp) {
  if (!buf || !out_bmp || size < 40 || size > static_cast<size_t>(INT_MAX) - 14) {
    return false;
  }
  uint64_t off_bits_u64 = 0;
  if (!TryParseHeaderlessDib(buf, size, nullptr, nullptr, &off_bits_u64)) {
    return false;
  }
  const uint32_t bi_size = ReadU32Le(buf);
  const uint64_t total_size_u64 = 14ULL + size;
  if (size < static_cast<size_t>(bi_size) || off_bits_u64 > total_size_u64 ||
      total_size_u64 > static_cast<uint64_t>(UINT32_MAX)) {
    return false;
  }

  out_bmp->resize(static_cast<size_t>(total_size_u64));
  (*out_bmp)[0] = 'B';
  (*out_bmp)[1] = 'M';
  WriteU32Le(out_bmp->data() + 2, static_cast<uint32_t>(total_size_u64));
  WriteU32Le(out_bmp->data() + 6, 0U);
  WriteU32Le(out_bmp->data() + 10, static_cast<uint32_t>(off_bits_u64));
  std::memcpy(out_bmp->data() + 14, buf, size);
  return true;
}

std::vector<cv::Mat> DecodeGifKeyframesFromMemory(const uint8_t *buf, size_t size) {
  std::vector<cv::Mat> keyframes;
  if (!buf || size == 0 || size > static_cast<size_t>(INT_MAX)) {
    return keyframes;
  }

  int *raw_delays = nullptr;
  int w = 0;
  int h = 0;
  int frames = 0;
  int comp = 0;
  std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
      stbi_load_gif_from_memory(buf, static_cast<int>(size), &raw_delays, &w, &h, &frames, &comp, 4), &stbi_image_free);
  std::unique_ptr<int, decltype(&stbi_image_free)> delays(raw_delays, &stbi_image_free);

  if (!pixels || w <= 0 || h <= 0 || frames <= 0) {
    int sw = 0;
    int sh = 0;
    int scomp = 0;
    std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> single(
        stbi_load_from_memory(buf, static_cast<int>(size), &sw, &sh, &scomp, 4), &stbi_image_free);
    if (single && sw > 0 && sh > 0) {
      cv::Mat rgba(sh, sw, CV_8UC4, single.get());
      cv::Mat bgra;
      cv::cvtColor(rgba, bgra, cv::COLOR_RGBA2BGRA);
      keyframes.push_back(std::move(bgra));
    }
    return keyframes;
  }

  if (frames == 1) {
    cv::Mat rgba(h, w, CV_8UC4, pixels.get());
    cv::Mat bgra;
    cv::cvtColor(rgba, bgra, cv::COLOR_RGBA2BGRA);
    keyframes.push_back(std::move(bgra));
    return keyframes;
  }

  constexpr size_t kMaxGifKeyframes = 12;
  constexpr double kKeyframeDiffThreshold = 2.0;
  constexpr int kStrongDiffMinDelta = 10;
  constexpr int kStrongDiffMinCells = 20;
  const size_t frame_bytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
  const int stride = (frames > 48) ? (std::max)(1, frames / 24) : 1;

  auto make_thumb = [](const cv::Mat &bgra) -> cv::Mat {
    cv::Mat bgr = ImageFilter::NormalizeToBgr(bgra);
    cv::Mat gray;
    cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);
    cv::Mat thumb;
    cv::resize(gray, thumb, cv::Size(64, 64), 0, 0, cv::INTER_AREA);
    return thumb;
  };

  auto is_significant_change = [&](const cv::Mat &a, const cv::Mat &b) -> bool {
    cv::Mat diff;
    cv::absdiff(a, b, diff);
    if (cv::mean(diff)[0] >= kKeyframeDiffThreshold) {
      return true;
    }
    return cv::countNonZero(diff >= kStrongDiffMinDelta) >= kStrongDiffMinCells;
  };

  cv::Mat prev_thumb;
  int last_sampled_idx = -1;
  stbi_uc *const raw_pixels = pixels.get();
  for (int f = 0; f < frames && keyframes.size() < kMaxGifKeyframes; f += stride) {
    cv::Mat rgba(h, w, CV_8UC4, raw_pixels + static_cast<size_t>(f) * frame_bytes);
    cv::Mat bgra;
    cv::cvtColor(rgba, bgra, cv::COLOR_RGBA2BGRA);
    cv::Mat thumb = make_thumb(bgra);
    last_sampled_idx = f;
    if (prev_thumb.empty() || is_significant_change(thumb, prev_thumb)) {
      prev_thumb = std::move(thumb);
      keyframes.push_back(std::move(bgra));
    }
  }
  if (stride > 1 && last_sampled_idx < frames - 1 && keyframes.size() < kMaxGifKeyframes) {
    cv::Mat rgba(h, w, CV_8UC4, raw_pixels + static_cast<size_t>(frames - 1) * frame_bytes);
    cv::Mat bgra;
    cv::cvtColor(rgba, bgra, cv::COLOR_RGBA2BGRA);
    cv::Mat thumb = make_thumb(bgra);
    if (is_significant_change(thumb, prev_thumb)) {
      keyframes.push_back(std::move(bgra));
    }
  }
  return keyframes;
}

bool DecodeImagePagesFromBuffer(const uint8_t *buf, size_t size, std::vector<cv::Mat> *out_pages, bool *out_is_gif,
                                const std::string &hint_ext) {
  if (!buf || size == 0 || size > static_cast<size_t>(INT_MAX) || !out_pages) {
    return false;
  }
  out_pages->clear();
  if (out_is_gif) *out_is_gif = false;

  if (IsGifHeader(buf, size)) {
    if (out_is_gif) *out_is_gif = true;
    *out_pages = DecodeGifKeyframesFromMemory(buf, size);
    return !out_pages->empty();
  }

  if (IsFitsHeader(buf, size)) {
    cv::Mat fits_img;
    if (!DecodeFitsFromMemory(buf, size, &fits_img) || fits_img.empty()) {
      return false;
    }
    out_pages->push_back(std::move(fits_img));
    return true;
  }

  if (hint_ext == "pix") {
    cv::Mat pix_img;
    if (!DecodeAliasPixFromMemory(buf, size, &pix_img) || pix_img.empty()) {
      return false;
    }
    out_pages->push_back(std::move(pix_img));
    return true;
  }

  cv::Mat buf_view(1, static_cast<int>(size), CV_8UC1, const_cast<uint8_t *>(buf));
#if CV_VERSION_MAJOR > 4 || (CV_VERSION_MAJOR == 4 && CV_VERSION_MINOR >= 9)
  if (IsTiffHeader(buf, size)) {
    if (cv::imdecodemulti(buf_view, cv::IMREAD_UNCHANGED, *out_pages) && !out_pages->empty()) {
      return true;
    }
    out_pages->clear();
  }
#endif

  std::vector<uint8_t> wrapped_dib;
  cv::Mat decode_view = buf_view;
  if (TryWrapHeaderlessDibAsBmp(buf, size, &wrapped_dib)) {
    decode_view = cv::Mat(1, static_cast<int>(wrapped_dib.size()), CV_8UC1, wrapped_dib.data());
  }

  const int decode_flags = IsJpegHeader(buf, size) ? cv::IMREAD_COLOR : cv::IMREAD_UNCHANGED;
  cv::Mat raw_img = cv::imdecode(decode_view, decode_flags);
  if (raw_img.empty()) {
    return false;
  }
  out_pages->push_back(std::move(raw_img));
  return true;
}

bool DecodeImagePagesFromFile(const std::string &file_path, const std::string &lower_ext, uint64_t max_file_size,
                              std::vector<cv::Mat> *out_pages, bool *out_is_gif) {
  if (!out_pages) return false;
  out_pages->clear();
  if (out_is_gif) *out_is_gif = false;

  std::string native_path = common::EncodingUtils::ToNativeAnsiPath(file_path);

  if (lower_ext == "tiff" || lower_ext == "tif") {
    if (cv::imreadmulti(native_path, *out_pages, cv::IMREAD_UNCHANGED) && !out_pages->empty()) {
      return true;
    }
    out_pages->clear();
  }

  if (lower_ext == "gif" || lower_ext == "dib" || lower_ext == "fit" || lower_ext == "fits" || lower_ext == "pix") {
    std::vector<uint8_t> bytes;
    if (!ReadFileToBuffer(file_path, max_file_size, &bytes)) {
      return false;
    }
    return DecodeImagePagesFromBuffer(bytes.data(), bytes.size(), out_pages, out_is_gif, lower_ext);
  }

  // Fallback for raster formats on disk: preserve JPEG EXIF orientation via IMREAD_COLOR
  // while keeping IMREAD_UNCHANGED for PNG/WebP/BMP so alpha channels composite cleanly onto white.
  int decode_flags = cv::IMREAD_UNCHANGED;
  if (lower_ext == "jpg" || lower_ext == "jpeg" || lower_ext == "jfif") {
    decode_flags = cv::IMREAD_COLOR;
  } else {
    auto ifs = common::EncodingUtils::OpenIfstream(file_path, std::ios::binary);
    if (ifs.is_open()) {
      uint8_t hdr[40] = {};
      ifs.read(reinterpret_cast<char *>(hdr), sizeof(hdr));
      const size_t n = static_cast<size_t>(ifs.gcount());
      if (IsGifHeader(hdr, n) || IsFitsHeader(hdr, n) || TryParseHeaderlessDib(hdr, n)) {
        std::vector<uint8_t> bytes;
        if (ReadFileToBuffer(file_path, max_file_size, &bytes)) {
          return DecodeImagePagesFromBuffer(bytes.data(), bytes.size(), out_pages, out_is_gif, lower_ext);
        }
      }
      if (IsJpegHeader(hdr, n)) {
        decode_flags = cv::IMREAD_COLOR;
      }
    }
  }

  cv::Mat raw_img = cv::imread(native_path, decode_flags);
  if (raw_img.empty()) {
    // Fallback to u8path memory read when ANSI path fails (e.g., Windows without 8.3 short paths on Unicode dirs).
    std::vector<uint8_t> bytes;
    if (ReadFileToBuffer(file_path, max_file_size, &bytes)) {
      return DecodeImagePagesFromBuffer(bytes.data(), bytes.size(), out_pages, out_is_gif, lower_ext);
    }
    return false;
  }
  out_pages->push_back(std::move(raw_img));
  return true;
}

bool RecognizeDecodedPages(IOcrEngine &engine, const ImageFilter &filter, const std::vector<cv::Mat> &pages,
                           bool is_gif, size_t min_effective_chars, bool *out_filtered, std::string *out_utf8_text,
                           const std::function<bool()> &should_stop, bool *out_stopped_early) {
  if (!out_utf8_text) return false;
  out_utf8_text->clear();
  if (out_filtered) *out_filtered = false;
  if (out_stopped_early) *out_stopped_early = false;
  if (pages.empty()) return false;

  std::string full_text;
  std::unordered_set<std::string> seen_rows;
  bool any_success = false;
  bool any_passed_filter = false;

  for (size_t i = 0; i < pages.size(); ++i) {
    if (should_stop && should_stop()) {
      if (out_stopped_early) *out_stopped_early = true;
      break;
    }
    cv::Mat bgr_page = ImageFilter::NormalizeToBgr(pages[i]);
    if (bgr_page.empty()) continue;

    if (filter.CheckDecodedImage(bgr_page) != FilterDecision::kPass) {
      any_success = true;
      continue;
    }
    any_passed_filter = true;

    OcrResult ocr_res = engine.Recognize(bgr_page);
    if (!ocr_res.success) {
      continue;
    }
    any_success = true;
    if (ocr_res.full_text.empty()) {
      continue;
    }

    if (is_gif && pages.size() > 1) {
      AppendRecognizedRowsDedup(ocr_res.full_text, seen_rows, full_text);
    } else {
      if (!full_text.empty()) full_text += "\n";
      full_text += ocr_res.full_text;
    }
  }

  if (!any_success) {
    return false;
  }

  if (!any_passed_filter && full_text.empty()) {
    if (out_filtered) *out_filtered = true;
    return true;
  }

  if (min_effective_chars > 0 && ImageFilter::CountEffectiveChars(full_text) < min_effective_chars) {
    if (out_filtered) *out_filtered = true;
    out_utf8_text->clear();
    return true;
  }

  *out_utf8_text = std::move(full_text);
  return true;
}

}  // namespace ocr
}  // namespace worker
}  // namespace snowrevery
