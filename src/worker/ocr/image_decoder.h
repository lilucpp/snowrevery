// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#ifndef SNOWREVERY_SRC_WORKER_OCR_IMAGE_DECODER_H_
#define SNOWREVERY_SRC_WORKER_OCR_IMAGE_DECODER_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <opencv2/core.hpp>
#include <string>
#include <vector>

#include "worker/ocr/i_ocr_engine.h"
#include "worker/ocr/image_filter.h"

namespace snowrevery {
namespace worker {
namespace ocr {

bool IsJpegHeader(const uint8_t *buf, size_t size);
bool IsTiffHeader(const uint8_t *buf, size_t size);
bool IsGifHeader(const uint8_t *buf, size_t size);
bool IsFitsHeader(const uint8_t *buf, size_t size);

struct FitsHeaderInfo {
  int bitpix = 0;
  int naxis = 0;
  int width = 0;
  int height = 0;
  int channels = 1;
  double bscale = 1.0;
  double bzero = 0.0;
  size_t data_offset = 0;
};

/**
 * @brief Validates a headerless DIB (BITMAPINFOHEADER / V2 / V3 / V4 / V5) and extracts geometry.
 */
bool TryParseHeaderlessDib(const uint8_t *buf, size_t size, int *out_width = nullptr, int *out_height = nullptr,
                           uint64_t *out_data_offset = nullptr);

/**
 * @brief Validates a FITS ASCII header ("SIMPLE  =" + 2880-byte card blocks) and extracts image geometry.
 */
bool TryParseFitsHeader(const uint8_t *buf, size_t size, FitsHeaderInfo *out_info = nullptr);

/**
 * @brief Validates an Alias PIX 10-byte big-endian header and extracts geometry and bits-per-pixel.
 */
bool TryParseAliasPixHeader(const uint8_t *buf, size_t size, int *out_width = nullptr, int *out_height = nullptr,
                            int *out_bpp = nullptr);

/**
 * @brief Decodes uncompressed 2D/3D FITS image payloads (BITPIX 8/16/32/-32/-64) into BGR Mat.
 */
bool DecodeFitsFromMemory(const uint8_t *buf, size_t size, cv::Mat *out_bgr);

/**
 * @brief Decodes Alias/Wavefront PIX RLE stream (24bpp BGR or 8bpp grayscale) into BGR Mat.
 */
bool DecodeAliasPixFromMemory(const uint8_t *buf, size_t size, cv::Mat *out_bgr);

/**
 * @brief Prepends a 14-byte BITMAPFILEHEADER to a headerless DIB buffer so OpenCV imdecode can decode it.
 */
bool TryWrapHeaderlessDibAsBmp(const uint8_t *buf, size_t size, std::vector<uint8_t> *out_bmp);

/**
 * @brief Decodes GIF animation frames via stb_image and selects distinct keyframes via thumbnail diff.
 */
std::vector<cv::Mat> DecodeGifKeyframesFromMemory(const uint8_t *buf, size_t size);

/**
 * @brief Decodes an encoded image buffer (single image, headerless DIB, FITS, Alias PIX, GIF, or multi-page TIFF).
 */
bool DecodeImagePagesFromBuffer(const uint8_t *buf, size_t size, std::vector<cv::Mat> *out_pages, bool *out_is_gif,
                                const std::string &hint_ext = "");

/**
 * @brief Decodes an image file on disk (handling multi-page TIFF, GIF keyframes, headerless DIB, and EXIF JPEG).
 */
bool DecodeImagePagesFromFile(const std::string &file_path, const std::string &lower_ext, uint64_t max_file_size,
                              std::vector<cv::Mat> *out_pages, bool *out_is_gif);

/**
 * @brief Runs filtering, OCR recognition, optional GIF cross-frame deduplication, and char threshold filtering.
 */
bool RecognizeDecodedPages(IOcrEngine &engine, const ImageFilter &filter, const std::vector<cv::Mat> &pages,
                           bool is_gif, size_t min_effective_chars, bool *out_filtered, std::string *out_utf8_text,
                           const std::function<bool()> &should_stop = {}, bool *out_stopped_early = nullptr);

}  // namespace ocr
}  // namespace worker
}  // namespace snowrevery

#endif  // SNOWREVERY_SRC_WORKER_OCR_IMAGE_DECODER_H_
