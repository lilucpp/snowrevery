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

/**
 * @brief Validates a headerless DIB (BITMAPINFOHEADER / V2 / V3 / V4 / V5) and extracts geometry.
 */
bool TryParseHeaderlessDib(const uint8_t *buf, size_t size, int *out_width = nullptr, int *out_height = nullptr,
                           uint64_t *out_data_offset = nullptr);

/**
 * @brief Prepends a 14-byte BITMAPFILEHEADER to a headerless DIB buffer so OpenCV imdecode can decode it.
 */
bool TryWrapHeaderlessDibAsBmp(const uint8_t *buf, size_t size, std::vector<uint8_t> *out_bmp);

/**
 * @brief Decodes GIF animation frames via stb_image and selects distinct keyframes via thumbnail diff.
 */
std::vector<cv::Mat> DecodeGifKeyframesFromMemory(const uint8_t *buf, size_t size);

/**
 * @brief Decodes an encoded image buffer (single image, headerless DIB, GIF keyframes, or multi-page TIFF).
 */
bool DecodeImagePagesFromBuffer(const uint8_t *buf, size_t size, std::vector<cv::Mat> *out_pages, bool *out_is_gif);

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
