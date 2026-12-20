// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include "worker/ocr/ppocr_v6_engine.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <thread>

#include "common/encoding_utils.h"
#include "common/logger.h"
#include "common/system_env.h"
#include "worker/ocr/image_decoder.h"
#include "worker/ocr/image_filter.h"

namespace snowrevery {
namespace worker {
namespace ocr {

namespace {

struct ScopedHeapTrim {
  ~ScopedHeapTrim() { common::SystemEnv::TrimHeap(); }
};

struct BoxEntry {
  size_t idx = 0;
  float left = 0.0f;
  float right = 0.0f;
  float top = 0.0f;
  float bottom = 0.0f;
  float line_h = 0.0f;
};

struct BoxAabb {
  float left = 0.0f;
  float right = 0.0f;
  float top = 0.0f;
  float bottom = 0.0f;
  float width() const { return (std::max)(0.0f, right - left); }
  float height() const { return (std::max)(1.0f, bottom - top); }
};

BoxAabb ComputeBoxAabb(const OcrBox &b) {
  BoxAabb aabb;
  if (b.points.empty()) return aabb;
  aabb.left = b.points[0].x;
  aabb.right = aabb.left;
  aabb.top = b.points[0].y;
  aabb.bottom = aabb.top;
  for (const auto &pt : b.points) {
    aabb.left = (std::min)(aabb.left, pt.x);
    aabb.right = (std::max)(aabb.right, pt.x);
    aabb.top = (std::min)(aabb.top, pt.y);
    aabb.bottom = (std::max)(aabb.bottom, pt.y);
  }
  return aabb;
}

std::vector<std::vector<BoxEntry>> ClusterEntriesIntoRows(std::vector<BoxEntry> entries) {
  std::vector<std::vector<BoxEntry>> rows;
  if (entries.empty()) return rows;
  std::sort(entries.begin(), entries.end(), [](const BoxEntry &a, const BoxEntry &b) {
    if (a.top != b.top) return a.top < b.top;
    return a.left < b.left;
  });
  for (const auto &entry : entries) {
    if (rows.empty()) {
      rows.push_back({entry});
      continue;
    }
    constexpr float kMinRowVerticalOverlapRatio = 0.45f;
    constexpr float kMaxRowHorizontalOverlapRatio = 0.30f;
    const auto &anchor = rows.back().front();
    const float overlap = (std::min)(anchor.bottom, entry.bottom) - (std::max)(anchor.top, entry.top);
    const float min_h = (std::max)(1.0f, (std::min)(anchor.bottom - anchor.top, entry.bottom - entry.top));
    const float x_overlap = (std::min)(anchor.right, entry.right) - (std::max)(anchor.left, entry.left);
    const float min_w = (std::max)(1.0f, (std::min)(anchor.right - anchor.left, entry.right - entry.left));
    if (x_overlap <= kMaxRowHorizontalOverlapRatio * min_w && overlap >= kMinRowVerticalOverlapRatio * min_h) {
      rows.back().push_back(entry);
    } else {
      rows.push_back({entry});
    }
  }
  return rows;
}

float ComputeMedianHeight(const std::vector<BoxEntry> &entries) {
  if (entries.empty()) return 12.0f;
  std::vector<float> heights;
  heights.reserve(entries.size());
  for (const auto &e : entries) {
    const float h = (e.line_h > 0.0f) ? e.line_h : (e.bottom - e.top);
    heights.push_back((std::max)(1.0f, h));
  }
  const auto mid = static_cast<std::ptrdiff_t>(heights.size() / 2);
  std::nth_element(heights.begin(), heights.begin() + mid, heights.end());
  return heights[heights.size() / 2];
}

bool ValidateColumnSplit(const std::vector<std::vector<BoxEntry>> &cols, float median_h, float reg_w) {
  if (cols.size() < 2 || cols.size() > 3) return false;
  bool has_wide_prose_col = false;
  size_t total_boxes = 0;
  for (const auto &col : cols) {
    total_boxes += col.size();
    const auto col_rows = ClusterEntriesIntoRows(col);
    if (col_rows.size() < 3) return false;
    const float avg_boxes_per_row = static_cast<float>(col.size()) / static_cast<float>(col_rows.size());
    if (avg_boxes_per_row >= 2.2f) return false;

    float col_min_x = col[0].left;
    float col_max_x = col[0].right;
    std::vector<float> widths;
    widths.reserve(col.size());
    for (const auto &e : col) {
      col_min_x = (std::min)(col_min_x, e.left);
      col_max_x = (std::max)(col_max_x, e.right);
      widths.push_back(e.right - e.left);
    }
    const auto w_mid = static_cast<std::ptrdiff_t>(widths.size() / 2);
    std::nth_element(widths.begin(), widths.begin() + w_mid, widths.end());
    const float med_w = widths[widths.size() / 2];
    if ((col_max_x - col_min_x) >= 0.28f * reg_w || med_w >= 4.5f * median_h) {
      has_wide_prose_col = true;
    }
  }
  return has_wide_prose_col && total_boxes >= 6;
}

std::vector<std::vector<BoxEntry>> TryCleanXSplit(std::vector<BoxEntry> entries, float median_h, float reg_w) {
  if (entries.size() < 6) return {};
  std::sort(entries.begin(), entries.end(), [](const BoxEntry &a, const BoxEntry &b) {
    if (a.left != b.left) return a.left < b.left;
    return a.top < b.top;
  });
  const float gutter_thresh = (std::max)(1.2f * median_h, 0.02f * reg_w);
  std::vector<std::vector<BoxEntry>> cols;
  cols.push_back({entries[0]});
  float cur_max_right = entries[0].right;
  for (size_t i = 1; i < entries.size(); ++i) {
    if (entries[i].left - cur_max_right >= gutter_thresh) {
      cols.push_back({entries[i]});
    } else {
      cols.back().push_back(entries[i]);
    }
    cur_max_right = (std::max)(cur_max_right, entries[i].right);
  }
  if (ValidateColumnSplit(cols, median_h, reg_w)) {
    return cols;
  }
  if (cols.size() >= 3 && cols.size() <= 4) {
    std::vector<std::vector<BoxEntry>> merged;
    for (size_t ci = 0; ci < cols.size(); ++ci) {
      const bool is_tiny = (cols[ci].size() <= 2 && ClusterEntriesIntoRows(cols[ci]).size() < 3);
      if (is_tiny && !merged.empty()) {
        merged.back().insert(merged.back().end(), cols[ci].begin(), cols[ci].end());
      } else if (is_tiny && merged.empty() && ci + 1 < cols.size()) {
        cols[ci + 1].insert(cols[ci + 1].end(), cols[ci].begin(), cols[ci].end());
      } else {
        merged.push_back(std::move(cols[ci]));
      }
    }
    if (merged.size() >= 2 && ValidateColumnSplit(merged, median_h, reg_w)) {
      return merged;
    }
  }
  return {};
}

void SortRegionReadingOrder(std::vector<BoxEntry> &region, std::vector<BoxEntry> &ordered, std::vector<size_t> &row_ids,
                            size_t &next_row_id, int depth) {
  if (region.empty()) return;
  if (region.size() == 1 || depth >= 12) {
    auto rows = ClusterEntriesIntoRows(std::move(region));
    for (auto &row : rows) {
      std::sort(row.begin(), row.end(), [](const BoxEntry &a, const BoxEntry &b) { return a.left < b.left; });
      const size_t rid = next_row_id++;
      for (const auto &item : row) {
        ordered.push_back(item);
        row_ids.push_back(rid);
      }
    }
    return;
  }

  auto provisional_rows = ClusterEntriesIntoRows(region);
  if (provisional_rows.size() <= 1) {
    auto &row = provisional_rows[0];
    std::sort(row.begin(), row.end(), [](const BoxEntry &a, const BoxEntry &b) { return a.left < b.left; });
    const size_t rid = next_row_id++;
    for (const auto &item : row) {
      ordered.push_back(item);
      row_ids.push_back(rid);
    }
    return;
  }

  float reg_left = region[0].left;
  float reg_right = region[0].right;
  for (const auto &e : region) {
    reg_left = (std::min)(reg_left, e.left);
    reg_right = (std::max)(reg_right, e.right);
  }
  const float reg_w = (std::max)(1.0f, reg_right - reg_left);
  const float median_h = ComputeMedianHeight(region);

  auto x_cols = TryCleanXSplit(region, median_h, reg_w);
  if (!x_cols.empty()) {
    for (auto &col : x_cols) {
      SortRegionReadingOrder(col, ordered, row_ids, next_row_id, depth + 1);
    }
    return;
  }

  if (region.size() >= 7) {
    std::vector<float> x_coords;
    x_coords.reserve(region.size() * 2);
    const float min_cand_x = reg_left + 0.15f * reg_w;
    const float max_cand_x = reg_right - 0.15f * reg_w;
    for (const auto &e : region) {
      if (e.left >= min_cand_x && e.left <= max_cand_x) x_coords.push_back(e.left);
      if (e.right >= min_cand_x && e.right <= max_cand_x) x_coords.push_back(e.right);
    }
    std::sort(x_coords.begin(), x_coords.end());
    x_coords.erase(std::unique(x_coords.begin(), x_coords.end()), x_coords.end());

    const size_t max_allowed_cross = (std::max)(size_t{2}, region.size() / 4);
    const float gutter_thresh = (std::max)(1.0f * median_h, 0.015f * reg_w);
    size_t best_cross = SIZE_MAX;
    float best_gap = -1.0f;
    float best_gx = 0.0f;

    for (size_t i = 0; i + 1 < x_coords.size(); ++i) {
      if (x_coords[i + 1] - x_coords[i] < 1.0f) continue;
      const float gx = 0.5f * (x_coords[i] + x_coords[i + 1]);
      size_t cross_cnt = 0;
      float max_l_right = reg_left;
      float min_r_left = reg_right;
      size_t left_cnt = 0;
      size_t right_cnt = 0;
      for (const auto &e : region) {
        if (e.left < gx && e.right > gx) {
          ++cross_cnt;
        } else if (e.right <= gx) {
          max_l_right = (std::max)(max_l_right, e.right);
          ++left_cnt;
        } else {
          min_r_left = (std::min)(min_r_left, e.left);
          ++right_cnt;
        }
      }
      if (cross_cnt == 0 || cross_cnt > max_allowed_cross || left_cnt < 3 || right_cnt < 3) {
        continue;
      }
      const float gap = min_r_left - max_l_right;
      if (gap < gutter_thresh) continue;
      if (cross_cnt < best_cross || (cross_cnt == best_cross && gap > best_gap)) {
        best_cross = cross_cnt;
        best_gap = gap;
        best_gx = gx;
      }
    }

    if (best_cross != SIZE_MAX) {
      std::vector<BoxEntry> top_sorted = region;
      std::sort(top_sorted.begin(), top_sorted.end(), [](const BoxEntry &a, const BoxEntry &b) {
        if (a.top != b.top) return a.top < b.top;
        return a.left < b.left;
      });
      std::vector<std::vector<BoxEntry>> y_strips;
      std::vector<bool> strip_crosses;
      float cur_max_b = top_sorted[0].bottom;
      y_strips.push_back({top_sorted[0]});
      strip_crosses.push_back(top_sorted[0].left < best_gx && top_sorted[0].right > best_gx);
      for (size_t i = 1; i < top_sorted.size(); ++i) {
        const bool cross = (top_sorted[i].left < best_gx && top_sorted[i].right > best_gx);
        if (top_sorted[i].top > cur_max_b) {
          y_strips.push_back({top_sorted[i]});
          strip_crosses.push_back(cross);
        } else {
          y_strips.back().push_back(top_sorted[i]);
          if (cross) strip_crosses.back() = true;
        }
        cur_max_b = (std::max)(cur_max_b, top_sorted[i].bottom);
      }
      if (y_strips.size() >= 4) {
        std::vector<std::vector<BoxEntry>> y_blocks;
        for (size_t s = 0; s < y_strips.size(); ++s) {
          if (y_blocks.empty() || strip_crosses[s] || strip_crosses[s - 1]) {
            y_blocks.push_back(std::move(y_strips[s]));
          } else {
            y_blocks.back().insert(y_blocks.back().end(), std::make_move_iterator(y_strips[s].begin()),
                                   std::make_move_iterator(y_strips[s].end()));
          }
        }
        bool any_block_x_splits = false;
        for (const auto &blk : y_blocks) {
          if (blk.size() < 6) continue;
          float bl = blk[0].left, br = blk[0].right;
          for (const auto &e : blk) {
            bl = (std::min)(bl, e.left);
            br = (std::max)(br, e.right);
          }
          if (!TryCleanXSplit(blk, ComputeMedianHeight(blk), (std::max)(1.0f, br - bl)).empty()) {
            any_block_x_splits = true;
            break;
          }
        }
        if (y_blocks.size() >= 2 && any_block_x_splits) {
          for (auto &blk : y_blocks) {
            SortRegionReadingOrder(blk, ordered, row_ids, next_row_id, depth + 1);
          }
          return;
        }
      }
    }
  }

  for (auto &row : provisional_rows) {
    std::sort(row.begin(), row.end(), [](const BoxEntry &a, const BoxEntry &b) { return a.left < b.left; });
    const size_t rid = next_row_id++;
    for (const auto &item : row) {
      ordered.push_back(item);
      row_ids.push_back(rid);
    }
  }
}

double EstimateSkewDeg(const std::vector<OcrBox> &boxes, double min_width_px = 35.0, double min_aspect = 2.0,
                       size_t *out_sample_count = nullptr, double *out_iqr_deg = nullptr) {
  constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;
  std::vector<double> angles;
  angles.reserve(boxes.size());
  for (const auto &b : boxes) {
    if (b.points.size() < 4) continue;
    const double dx = static_cast<double>(b.points[1].x - b.points[0].x);
    const double dy = static_cast<double>(b.points[1].y - b.points[0].y);
    const double w = std::hypot(dx, dy);
    const double h = std::hypot(static_cast<double>(b.points[2].x - b.points[0].x),
                                static_cast<double>(b.points[2].y - b.points[0].y));
    if (w >= h * min_aspect && w >= min_width_px) {
      angles.push_back(std::atan2(dy, dx) * kRadToDeg);
    }
  }
  if (out_sample_count) *out_sample_count = angles.size();
  if (angles.size() < 2) {
    if (out_iqr_deg) *out_iqr_deg = 0.0;
    return 0.0;
  }
  std::sort(angles.begin(), angles.end());
  if (out_iqr_deg) {
    *out_iqr_deg = angles[(angles.size() * 3) / 4] - angles[angles.size() / 4];
  }
  return angles[angles.size() / 2];
}

std::vector<size_t> SortBoxesReadingOrder(std::vector<OcrBox> &boxes) {
  if (boxes.empty()) return {};

  std::vector<BoxEntry> entries;
  entries.reserve(boxes.size());
  double sum_cx = 0.0;
  for (size_t i = 0; i < boxes.size(); ++i) {
    if (boxes[i].points.size() < 4) continue;
    const BoxAabb aabb = ComputeBoxAabb(boxes[i]);
    // DetectTextBoxes stores points in Z-order: [0]=TL, [1]=TR, [2]=BL, [3]=BR.
    const float h_left =
        std::hypot(boxes[i].points[2].x - boxes[i].points[0].x, boxes[i].points[2].y - boxes[i].points[0].y);
    const float h_right =
        std::hypot(boxes[i].points[3].x - boxes[i].points[1].x, boxes[i].points[3].y - boxes[i].points[1].y);
    const float oriented_h = (std::max)(1.0f, 0.5f * (h_left + h_right));
    const float true_h = (std::min)(aabb.bottom - aabb.top, oriented_h);
    entries.push_back({i, aabb.left, aabb.right, aabb.top, aabb.bottom, true_h});
    sum_cx += 0.5 * static_cast<double>(aabb.left + aabb.right);
  }

  // Coordinate-only micro-skew row alignment compensation using longer boxes (>=90px, width>=3*height).
  constexpr double kMicroSkewMinWidthPx = 90.0;
  constexpr double kMicroSkewMinAspect = 3.0;
  constexpr size_t kMinMicroSkewSamples = 5;
  constexpr double kMinMicroSkewDeg = 0.5;
  constexpr double kMaxMicroSkewDeg = 2.0;
  constexpr double kMaxMicroSkewIqrDeg = 0.8;
  constexpr double kDegToRad = 3.14159265358979323846 / 180.0;
  size_t skew_cnt = 0;
  double skew_iqr = 0.0;
  const double skew_deg = EstimateSkewDeg(boxes, kMicroSkewMinWidthPx, kMicroSkewMinAspect, &skew_cnt, &skew_iqr);
  if (!entries.empty() && skew_cnt >= kMinMicroSkewSamples && std::abs(skew_deg) >= kMinMicroSkewDeg &&
      std::abs(skew_deg) < kMaxMicroSkewDeg && skew_iqr <= kMaxMicroSkewIqrDeg) {
    const float mean_cx = static_cast<float>(sum_cx / static_cast<double>(entries.size()));
    const float slope = static_cast<float>(std::tan(skew_deg * kDegToRad));
    for (auto &e : entries) {
      const float cx = 0.5f * (e.left + e.right);
      const float dy = -slope * (cx - mean_cx);
      e.top += dy;
      e.bottom += dy;
    }
  }

  std::vector<BoxEntry> ordered;
  ordered.reserve(entries.size());
  std::vector<size_t> row_ids;
  row_ids.reserve(entries.size());
  size_t next_row_id = 0;
  SortRegionReadingOrder(entries, ordered, row_ids, next_row_id, 0);

  std::vector<OcrBox> sorted_boxes;
  sorted_boxes.reserve(ordered.size());
  for (const auto &item : ordered) {
    sorted_boxes.push_back(std::move(boxes[item.idx]));
  }
  boxes = std::move(sorted_boxes);
  return row_ids;
}

cv::Mat RotateArbitraryWhite(const cv::Mat &src, double ccw_deg) {
  if (src.empty() || std::abs(ccw_deg) < 1e-3) return src.clone();
  const cv::Point2f center(static_cast<float>(src.cols) * 0.5f, static_cast<float>(src.rows) * 0.5f);
  cv::Mat M = cv::getRotationMatrix2D(center, ccw_deg, 1.0);
  const cv::Rect2f bbox = cv::RotatedRect(cv::Point2f(), src.size(), static_cast<float>(ccw_deg)).boundingRect2f();
  M.at<double>(0, 2) += bbox.width * 0.5 - src.cols * 0.5;
  M.at<double>(1, 2) += bbox.height * 0.5 - src.rows * 0.5;
  cv::Mat dst;
  cv::warpAffine(src, dst, M, bbox.size(), cv::INTER_CUBIC, cv::BORDER_CONSTANT, cv::Scalar(255, 255, 255));
  return dst;
}

cv::Mat Rotate90Step(const cv::Mat &src, int cw_deg) {
  if (src.empty()) return src.clone();
  const int d = ((cw_deg % 360) + 360) % 360;
  cv::Mat out;
  if (d == 0) return src.clone();
  if (d == 90)
    cv::rotate(src, out, cv::ROTATE_90_CLOCKWISE);
  else if (d == 180)
    cv::rotate(src, out, cv::ROTATE_180);
  else if (d == 270)
    cv::rotate(src, out, cv::ROTATE_90_COUNTERCLOCKWISE);
  return out;
}

std::vector<size_t> TopLongestBoxIndices(const std::vector<OcrBox> &boxes, size_t max_k) {
  std::vector<size_t> by_len(boxes.size());
  std::iota(by_len.begin(), by_len.end(), 0);
  std::sort(by_len.begin(), by_len.end(), [&](size_t a, size_t b) {
    const BoxAabb ba = ComputeBoxAabb(boxes[a]);
    const BoxAabb bb = ComputeBoxAabb(boxes[b]);
    return (std::max)(ba.width(), ba.height()) > (std::max)(bb.width(), bb.height());
  });
  if (by_len.size() > max_k) {
    by_len.resize(max_k);
  }
  return by_len;
}

std::vector<cv::Rect> DetectWiredTableCells(const cv::Mat &bgr) {
  std::vector<cv::Rect> cells;
  if (bgr.empty() || bgr.cols < 120 || bgr.rows < 80) return cells;

  cv::Mat gray;
  if (bgr.channels() == 3 || bgr.channels() == 4) {
    const int code = (bgr.channels() == 3) ? cv::COLOR_BGR2GRAY : cv::COLOR_BGRA2GRAY;
    cv::cvtColor(bgr, gray, code);
  } else {
    gray = bgr;
  }

  cv::Mat dark_adapt;
  cv::adaptiveThreshold(gray, dark_adapt, 255, cv::ADAPTIVE_THRESH_MEAN_C, cv::THRESH_BINARY_INV, 15, 5);
  cv::Mat bg_dil;
  cv::dilate(gray, bg_dil, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(9, 9)));
  cv::Mat dark_contrast;
  cv::absdiff(bg_dil, gray, dark_contrast);
  cv::threshold(dark_contrast, dark_contrast, 10, 255, cv::THRESH_BINARY);
  cv::Mat dark = dark_adapt | dark_contrast;

  cv::Mat h_dark;
  cv::Mat v_dark;
  cv::dilate(dark, h_dark, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(1, 3)));
  cv::dilate(dark, v_dark, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(3, 1)));

  const int h_len = (std::max)(28, bgr.cols / 16);
  const int v_len = (std::max)(22, bgr.rows / 12);
  cv::Mat horiz;
  cv::Mat vert;
  cv::morphologyEx(h_dark, horiz, cv::MORPH_OPEN, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(h_len, 1)));
  cv::morphologyEx(v_dark, vert, cv::MORPH_OPEN, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(1, v_len)));

  if (cv::countNonZero(horiz) < bgr.cols || cv::countNonZero(vert) < bgr.rows) {
    return cells;
  }

  cv::dilate(horiz, horiz, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(7, 1)));
  cv::dilate(vert, vert, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(1, 7)));

  cv::Mat grid = horiz | vert;
  std::vector<cv::Point> nz_pts;
  cv::findNonZero(grid, nz_pts);
  if (!nz_pts.empty()) {
    const cv::Rect gb = cv::boundingRect(nz_pts);
    const int edge_tol_x = (std::max)(8, bgr.cols / 40);
    const int edge_tol_y = (std::max)(16, bgr.rows / 25);
    if (gb.x <= edge_tol_x && gb.x + gb.width >= bgr.cols - edge_tol_x && gb.y <= edge_tol_y &&
        gb.y + gb.height >= bgr.rows - edge_tol_y) {
      cv::rectangle(grid, cv::Rect(0, 0, bgr.cols, bgr.rows), cv::Scalar(255), 2);
    }
  }

  cv::Mat inv_grid = 255 - grid;
  std::vector<std::vector<cv::Point>> contours;
  std::vector<cv::Vec4i> hierarchy;
  cv::findContours(inv_grid, contours, hierarchy, cv::RETR_CCOMP, cv::CHAIN_APPROX_SIMPLE);

  std::vector<cv::Rect> candidates;
  for (const auto &cnt : contours) {
    const cv::Rect r = cv::boundingRect(cnt);
    if (r.width < 16 || r.height < 10) continue;
    if (r.width > bgr.cols * 0.92 && r.height > bgr.rows * 0.92) continue;
    const double area = cv::contourArea(cnt);
    if (area < 0.78 * static_cast<double>(r.width) * static_cast<double>(r.height)) continue;
    candidates.push_back(r);
  }

  constexpr double kHugePanelMinHeightRatio = 0.55;
  constexpr double kHugePanelMinWidthRatio = 0.50;
  constexpr double kSmallCellAreaDivisor = 8.0;
  constexpr int kMinSmallCellsForHugePanelDrop = 4;
  cells.reserve(candidates.size());
  for (size_t i = 0; i < candidates.size(); ++i) {
    int children = 0;
    int much_smaller_cells = 0;
    const double parent_area = static_cast<double>(candidates[i].area());
    const bool is_huge_panel = (candidates[i].height > bgr.rows * kHugePanelMinHeightRatio) ||
                               (candidates[i].width > bgr.cols * kHugePanelMinWidthRatio);
    for (size_t j = 0; j < candidates.size(); ++j) {
      if (i == j) continue;
      const double child_area = static_cast<double>(candidates[j].area());
      if (child_area < 0.7 * parent_area &&
          static_cast<double>((candidates[i] & candidates[j]).area()) >= 0.9 * child_area) {
        ++children;
      }
      if (is_huge_panel && child_area * kSmallCellAreaDivisor < parent_area) {
        ++much_smaller_cells;
      }
      if (children >= 2 || (is_huge_panel && much_smaller_cells >= kMinSmallCellsForHugePanelDrop)) {
        break;
      }
    }
    if (children < 2 && !(is_huge_panel && much_smaller_cells >= kMinSmallCellsForHugePanelDrop)) {
      cells.push_back(candidates[i]);
    }
  }
  return cells;
}

std::string FormatWiredTableOutput(const std::vector<cv::Rect> &raw_cells, const std::vector<OcrLine> &lines) {
  if (raw_cells.size() < 4 || lines.empty()) return "";

  struct CellBox {
    cv::Rect rect;
    std::vector<size_t> line_indices;
  };
  std::vector<CellBox> boxes(raw_cells.size());
  for (size_t i = 0; i < raw_cells.size(); ++i) {
    boxes[i].rect = raw_cells[i];
  }

  std::vector<size_t> orphan_indices;
  size_t inside_cnt = 0;
  for (size_t li = 0; li < lines.size(); ++li) {
    const auto &pts = lines[li].box.points;
    if (pts.size() < 4) continue;
    float cx = 0.0f, cy = 0.0f;
    for (const auto &p : pts) {
      cx += p.x;
      cy += p.y;
    }
    cx /= static_cast<float>(pts.size());
    cy /= static_cast<float>(pts.size());
    constexpr float kMinCellLineCoverageRatio = 0.55f;
    const cv::Point2i cpt(static_cast<int>(std::round(cx)), static_cast<int>(std::round(cy)));
    const BoxAabb lb = ComputeBoxAabb(lines[li].box);
    const float line_area = (std::max)(1.0f, lb.width()) * (std::max)(1.0f, lb.height());

    int best_ci = -1;
    int best_area = INT_MAX;
    for (size_t ci = 0; ci < boxes.size(); ++ci) {
      const cv::Rect &cell_rect = boxes[ci].rect;
      if (!cell_rect.contains(cpt)) continue;
      const float ix0 = (std::max)(lb.left, static_cast<float>(cell_rect.x));
      const float iy0 = (std::max)(lb.top, static_cast<float>(cell_rect.y));
      const float ix1 = (std::min)(lb.right, static_cast<float>(cell_rect.x + cell_rect.width));
      const float iy1 = (std::min)(lb.bottom, static_cast<float>(cell_rect.y + cell_rect.height));
      const float inter_area = (std::max)(0.0f, ix1 - ix0) * (std::max)(0.0f, iy1 - iy0);
      if (inter_area < kMinCellLineCoverageRatio * line_area) continue;
      const int area = cell_rect.area();
      if (area < best_area) {
        best_area = area;
        best_ci = static_cast<int>(ci);
      }
    }
    if (best_ci >= 0) {
      boxes[static_cast<size_t>(best_ci)].line_indices.push_back(li);
      ++inside_cnt;
    } else {
      orphan_indices.push_back(li);
    }
  }

  size_t non_empty_cells = 0;
  for (const auto &b : boxes) {
    if (!b.line_indices.empty()) ++non_empty_cells;
  }
  if (non_empty_cells < 4 || inside_cnt < 4) {
    return "";
  }

  std::vector<CellBox *> active;
  active.reserve(non_empty_cells);
  for (auto &b : boxes) {
    if (!b.line_indices.empty()) active.push_back(&b);
  }
  std::sort(active.begin(), active.end(), [](const CellBox *a, const CellBox *b) {
    if (a->rect.y != b->rect.y) return a->rect.y < b->rect.y;
    return a->rect.x < b->rect.x;
  });

  std::vector<std::vector<CellBox *>> table_rows;
  for (CellBox *c : active) {
    if (table_rows.empty()) {
      table_rows.push_back({c});
      continue;
    }
    const cv::Rect &anchor = table_rows.back().front()->rect;
    const int overlap =
        (std::min)(anchor.y + anchor.height, c->rect.y + c->rect.height) - (std::max)(anchor.y, c->rect.y);
    const int min_h = (std::max)(1, (std::min)(anchor.height, c->rect.height));
    if (static_cast<float>(overlap) >= 0.45f * static_cast<float>(min_h)) {
      table_rows.back().push_back(c);
    } else {
      table_rows.push_back({c});
    }
  }

  auto line_y = [&](size_t li) -> float { return lines[li].box.points.empty() ? 0.0f : lines[li].box.points[0].y; };
  auto line_x = [&](size_t li) -> float { return lines[li].box.points.empty() ? 0.0f : lines[li].box.points[0].x; };
  auto cluster_lines_into_rows = [&](std::vector<size_t> &indices, float y_thresh) {
    std::sort(indices.begin(), indices.end(), [&](size_t i1, size_t i2) {
      const float y1 = line_y(i1), y2 = line_y(i2);
      if (y1 != y2) return y1 < y2;
      return line_x(i1) < line_x(i2);
    });
    std::vector<std::vector<size_t>> rows;
    for (size_t idx : indices) {
      if (rows.empty() || std::abs(line_y(idx) - line_y(rows.back().front())) > y_thresh) {
        rows.push_back({idx});
      } else {
        rows.back().push_back(idx);
      }
    }
    for (auto &row : rows) {
      std::sort(row.begin(), row.end(), [&](size_t i1, size_t i2) { return line_x(i1) < line_x(i2); });
    }
    return rows;
  };

  struct OutputBlock {
    float y = 0.0f;
    float sub_y = 0.0f;
    std::string text;
  };
  std::vector<OutputBlock> blocks;
  blocks.reserve(table_rows.size() + orphan_indices.size());

  for (auto &r : table_rows) {
    std::sort(r.begin(), r.end(), [](const CellBox *a, const CellBox *b) { return a->rect.x < b->rect.x; });
    OutputBlock blk;
    blk.y = static_cast<float>(r.front()->rect.y);
    for (CellBox *cell : r) {
      auto idxs = cell->line_indices;
      const auto cell_rows = cluster_lines_into_rows(idxs, 8.0f);
      std::string cell_txt;
      for (const auto &crow : cell_rows) {
        for (size_t idx : crow) {
          if (!cell_txt.empty()) cell_txt += " ";
          cell_txt += lines[idx].text;
        }
      }
      if (!cell_txt.empty()) {
        if (!blk.text.empty()) blk.text += "\t";
        blk.text += cell_txt;
      }
    }
    if (!blk.text.empty()) {
      blocks.push_back(std::move(blk));
    }
  }

  if (!orphan_indices.empty()) {
    int table_min_x = INT_MAX;
    int table_max_x = INT_MIN;
    int table_min_y = INT_MAX;
    int table_max_y = INT_MIN;
    for (const CellBox *c : active) {
      table_min_x = (std::min)(table_min_x, c->rect.x);
      table_max_x = (std::max)(table_max_x, c->rect.x + c->rect.width);
      table_min_y = (std::min)(table_min_y, c->rect.y);
      table_max_y = (std::max)(table_max_y, c->rect.y + c->rect.height);
    }

    const auto orphan_rows = cluster_lines_into_rows(orphan_indices, 12.0f);
    for (const auto &orow : orphan_rows) {
      const BoxAabb first_ab = ComputeBoxAabb(lines[orow.front()].box);
      float orow_min_x = first_ab.left;
      float orow_max_x = first_ab.right;
      for (size_t k = 1; k < orow.size(); ++k) {
        const BoxAabb ab = ComputeBoxAabb(lines[orow[k]].box);
        orow_min_x = (std::min)(orow_min_x, ab.left);
        orow_max_x = (std::max)(orow_max_x, ab.right);
      }
      OutputBlock blk;
      const float ry = line_y(orow.front());
      const bool overlaps_table_y =
          (ry >= static_cast<float>(table_min_y) - 20.0f && ry <= static_cast<float>(table_max_y) + 20.0f);
      if (overlaps_table_y && orow_max_x <= static_cast<float>(table_min_x) - 20.0f) {
        blk.y = static_cast<float>(table_min_y) - 1.0f;
        blk.sub_y = ry;
      } else if (overlaps_table_y && orow_min_x >= static_cast<float>(table_max_x) + 20.0f) {
        blk.y = static_cast<float>(table_max_y) + 1.0f;
        blk.sub_y = ry;
      } else {
        blk.y = ry;
      }
      for (size_t idx : orow) {
        if (!blk.text.empty()) blk.text += " ";
        blk.text += lines[idx].text;
      }
      if (!blk.text.empty()) {
        blocks.push_back(std::move(blk));
      }
    }
    std::stable_sort(blocks.begin(), blocks.end(), [](const OutputBlock &a, const OutputBlock &b) {
      if (a.y != b.y) return a.y < b.y;
      return a.sub_y < b.sub_y;
    });
  }

  std::string out;
  for (const auto &blk : blocks) {
    if (!out.empty()) out += "\n";
    out += blk.text;
  }
  return out;
}

size_t CountUtf8Codepoints(const std::string &text) {
  size_t n = 0;
  for (unsigned char c : text) {
    if ((c & 0xC0U) != 0x80U) {
      ++n;
    }
  }
  return n;
}

std::string FormatTabularAlignedText(const std::vector<OcrLine> &lines, const std::vector<size_t> &line_row_ids) {
  if (lines.empty() || lines.size() != line_row_ids.size()) {
    return "";
  }

  struct VisualRow {
    std::vector<size_t> idxs;
    float first_left = 0.0f;
    size_t col_tabs = 0;
  };

  std::vector<VisualRow> rows;
  std::vector<float> lefts;
  std::vector<float> char_widths;
  size_t tab_rows = 0;
  size_t multi_col_rows = 0;

  for (size_t i = 0; i < lines.size(); ++i) {
    const BoxAabb aabb = ComputeBoxAabb(lines[i].box);
    if (rows.empty() || line_row_ids[i] != line_row_ids[rows.back().idxs.back()]) {
      rows.push_back({{i}, aabb.left, 0});
      lefts.push_back(aabb.left);
    } else {
      auto &row = rows.back();
      const BoxAabb prev_aabb = ComputeBoxAabb(lines[row.idxs.back()].box);
      const float min_h = (std::min)(prev_aabb.height(), aabb.height());
      if (aabb.left - prev_aabb.right > 1.8f * min_h) {
        ++row.col_tabs;
        if (row.col_tabs == 1) ++tab_rows;
        if (row.col_tabs == 2) ++multi_col_rows;
      }
      row.idxs.push_back(i);
    }

    const size_t codepoints = CountUtf8Codepoints(lines[i].text);
    if (codepoints >= 3 && aabb.width() > 0.0f) {
      char_widths.push_back(aabb.width() / static_cast<float>(codepoints));
    }
  }

  if (rows.size() < 6 || tab_rows < 4 || tab_rows * 2 < rows.size() || multi_col_rows < 2 || char_widths.empty()) {
    return "";
  }

  std::sort(lefts.begin(), lefts.end());
  const float base_left = lefts[lefts.size() / 6];
  const auto cw_mid = static_cast<std::ptrdiff_t>(char_widths.size() / 2);
  std::nth_element(char_widths.begin(), char_widths.begin() + cw_mid, char_widths.end());
  const float char_w = (std::max)(4.0f, char_widths[char_widths.size() / 2]);

  std::string out;
  for (const auto &row : rows) {
    if (!out.empty()) out += "\n";
    if (row.first_left - base_left >= 2.0f * char_w) {
      const int spaces = (std::min)(120, static_cast<int>(std::round((row.first_left - base_left) / char_w)));
      out.append(static_cast<size_t>(spaces), ' ');
    }
    for (size_t k = 0; k < row.idxs.size(); ++k) {
      const size_t li = row.idxs[k];
      if (k > 0) {
        const BoxAabb prev_aabb = ComputeBoxAabb(lines[row.idxs[k - 1]].box);
        const BoxAabb cur_aabb = ComputeBoxAabb(lines[li].box);
        const float min_h = (std::min)(prev_aabb.height(), cur_aabb.height());
        out += (cur_aabb.left - prev_aabb.right > 1.8f * min_h) ? "\t" : " ";
      }
      out += lines[li].text;
    }
  }
  return out;
}

}  // namespace

PPOCRv6Engine::PPOCRv6Engine()
    : env_(std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "PPOCRv6Engine")),
      mem_info_(std::make_unique<Ort::MemoryInfo>(Ort::MemoryInfo::CreateCpu(OrtDeviceAllocator, OrtMemTypeDefault))) {}

void PPOCRv6Engine::ApplySessionThreads(Ort::SessionOptions &opts, OcrMode mode) {
  opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
  if (mode == OcrMode::kNormal) {
    // General mode: <= 1 CPU core constraint
    opts.SetIntraOpNumThreads(1);
    opts.SetInterOpNumThreads(1);
  } else {
    // High performance mode: up to 4 threads
    unsigned int threads = (std::min)(4u, (std::max)(1u, std::thread::hardware_concurrency()));
    opts.SetIntraOpNumThreads(static_cast<int>(threads));
    opts.SetInterOpNumThreads(1);
  }
}

bool PPOCRv6Engine::Initialize(const OcrConfig &config) {
  std::lock_guard<std::mutex> lock(mutex_);
  config_ = config;

  try {
    Ort::SessionOptions session_opts;
    ApplySessionThreads(session_opts, config_.mode);

#ifdef _WIN32
    std::wstring det_path = std::filesystem::u8path(config_.det_model_path).wstring();
    std::wstring rec_path = std::filesystem::u8path(config_.rec_model_path).wstring();
    det_session_ = std::make_unique<Ort::Session>(*env_, det_path.c_str(), session_opts);
    rec_session_ = std::make_unique<Ort::Session>(*env_, rec_path.c_str(), session_opts);
#else
    det_session_ = std::make_unique<Ort::Session>(*env_, config_.det_model_path.c_str(), session_opts);
    rec_session_ = std::make_unique<Ort::Session>(*env_, config_.rec_model_path.c_str(), session_opts);
#endif

    // Load dictionary
    dict_.clear();
    std::ifstream ifs = common::EncodingUtils::OpenIfstream(config_.dict_path);
    if (!ifs.is_open()) {
      LOG_ERROR("[PPOCRv6] Failed to open dictionary file: '{}'", config_.dict_path);
      return false;
    }

    std::string line;
    while (std::getline(ifs, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      dict_.push_back(line);
    }

    // Auto-append trailing space when Rec model output class count includes PaddleOCR's use_space_char slot.
    try {
      const auto rec_out_info = rec_session_->GetOutputTypeInfo(0);
      const auto rec_out_shape = rec_out_info.GetTensorTypeAndShapeInfo().GetShape();
      if (rec_out_shape.size() >= 3 && rec_out_shape.back() > 0) {
        const size_t num_classes = static_cast<size_t>(rec_out_shape.back());
        if (dict_.size() + 1 == num_classes && (dict_.empty() || dict_.back() != " ")) {
          dict_.emplace_back(" ");
        }
      }
    } catch (const std::exception &ex) {
      LOG_DEBUG("[PPOCRv6] Skipping space-slot auto-detection (non-fatal): {}", ex.what());
    }

    initialized_ = true;
    LOG_INFO("[PPOCRv6] Engine successfully initialized (dict size: {}, mode: {})", dict_.size(),
             config_.mode == OcrMode::kNormal ? "Normal (1-thread)" : "HighPerformance");
    return true;
  } catch (const Ort::Exception &ex) {
    LOG_ERROR("[PPOCRv6] Ort::Exception during initialization: {}", ex.what());
    return false;
  } catch (const std::exception &ex) {
    LOG_ERROR("[PPOCRv6] Exception during initialization: {}", ex.what());
    return false;
  }
}

void PPOCRv6Engine::SetMode(OcrMode mode) {
  if (config_.mode == mode) return;
  config_.mode = mode;
  if (initialized_) {
    Initialize(config_);
  }
}

cv::Size PPOCRv6Engine::DetResize(cv::Mat &img, int limit_side_len, int max_side_limit, int align,
                                  DetLimitType limit_type) {
  if (img.empty()) {
    return cv::Size();
  }
  int h = img.rows, w = img.cols;
  cv::Size orig(w, h);
  float ratio = 1.0f;

  if (limit_type == DetLimitType::kMax) {
    int max_side = (std::max)(h, w);
    if (limit_side_len > 0 && max_side > limit_side_len) {
      ratio = static_cast<float>(limit_side_len) / static_cast<float>(max_side);
    }
  } else {
    int min_side = (std::min)(h, w);
    if (limit_side_len > 0 && min_side < limit_side_len) {
      ratio = static_cast<float>(limit_side_len) / static_cast<float>(min_side);
    }
  }

  // Always clamp longest side with max_side_limit to prevent narrow strips from blowing up in kMin mode.
  if (max_side_limit > 0) {
    int max_side = (std::max)(h, w);
    if (static_cast<float>(max_side) * ratio > static_cast<float>(max_side_limit)) {
      ratio = static_cast<float>(max_side_limit) / static_cast<float>(max_side);
    }
  }

  int new_w = static_cast<int>(std::round(static_cast<float>(w) * ratio));
  int new_h = static_cast<int>(std::round(static_cast<float>(h) * ratio));
  // Align input dimensions to nearest multiple of 32 required by DBNet backbone.
  new_w = (std::max)(static_cast<int>(std::round(static_cast<double>(new_w) / align)) * align, align);
  new_h = (std::max)(static_cast<int>(std::round(static_cast<double>(new_h) / align)) * align, align);
  // Keep rounded dimensions strictly within max_side_limit when max_side_limit >= align.
  if (max_side_limit >= align) {
    if (new_w > max_side_limit) new_w = (std::max)((max_side_limit / align) * align, align);
    if (new_h > max_side_limit) new_h = (std::max)((max_side_limit / align) * align, align);
  }
  if (new_w != w || new_h != h) {
    const int interp = (new_w < w || new_h < h) ? cv::INTER_AREA : cv::INTER_CUBIC;
    cv::resize(img, img, cv::Size(new_w, new_h), 0, 0, interp);
  }
  return orig;
}

std::vector<float> PPOCRv6Engine::DetPreprocess(const cv::Mat &img_bgr) {
  cv::Mat rgb;
  cv::cvtColor(img_bgr, rgb, cv::COLOR_BGR2RGB);
  rgb.convertTo(rgb, CV_32F, 1.0 / 255.0);

  constexpr float mean[3] = {0.485f, 0.456f, 0.406f};
  constexpr float std_val[3] = {0.229f, 0.224f, 0.225f};
  std::vector<cv::Mat> channels(3);
  cv::split(rgb, channels);
  for (int c = 0; c < 3; ++c) channels[c] = (channels[c] - mean[c]) / std_val[c];

  const size_t h = static_cast<size_t>(channels[0].rows);
  const size_t w = static_cast<size_t>(channels[0].cols);
  std::vector<float> data(static_cast<size_t>(3) * h * w);
  for (size_t c = 0; c < 3; ++c) {
    for (size_t y = 0; y < h; ++y) {
      const float *row = channels[c].ptr<float>(static_cast<int>(y));
      std::copy(row, row + w, data.data() + c * h * w + y * w);
    }
  }
  return data;
}

cv::Mat PPOCRv6Engine::GetRotateCrop(const cv::Mat &img, const std::vector<OcrPoint> &pts) {
  if (pts.size() < 4) return cv::Mat();

  cv::Point2f p0(pts[0].x, pts[0].y);
  cv::Point2f p1(pts[1].x, pts[1].y);
  cv::Point2f p2(pts[2].x, pts[2].y);
  cv::Point2f p3(pts[3].x, pts[3].y);

  float w1 = static_cast<float>(cv::norm(p1 - p0));
  float w2 = static_cast<float>(cv::norm(p3 - p2));
  float dst_w = (std::max)(w1, w2);
  float h1 = static_cast<float>(cv::norm(p2 - p0));
  float h2 = static_cast<float>(cv::norm(p3 - p1));
  float dst_h = (std::max)(h1, h2);

  int iw = (std::max)(static_cast<int>(dst_w), 1);
  int ih = (std::max)(static_cast<int>(dst_h), 1);

  const int pad = 3;
  std::vector<cv::Point2f> src = {p0, p1, p2, p3};
  std::vector<cv::Point2f> dst = {{static_cast<float>(pad), static_cast<float>(pad)},
                                  {static_cast<float>(iw - 1 + pad), static_cast<float>(pad)},
                                  {static_cast<float>(pad), static_cast<float>(ih - 1 + pad)},
                                  {static_cast<float>(iw - 1 + pad), static_cast<float>(ih - 1 + pad)}};

  cv::Mat M = cv::getPerspectiveTransform(src, dst);
  cv::Mat crop;
  cv::warpPerspective(img, crop, M, cv::Size(iw + 2 * pad, ih + 2 * pad), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
  return crop;
}

std::vector<float> PPOCRv6Engine::RecPreprocess(const cv::Mat &crop_bgr, int target_h, int target_w, int max_img_w) {
  if (crop_bgr.empty() || target_h <= 0 || max_img_w <= 0) {
    return {};
  }
  int h = crop_bgr.rows, w = crop_bgr.cols;
  float wh_ratio = static_cast<float>(w) / static_cast<float>(h);
  float max_wh_ratio = (std::max)(static_cast<float>(target_w) / static_cast<float>(target_h), wh_ratio);
  int img_w = static_cast<int>(static_cast<float>(target_h) * max_wh_ratio);
  if (img_w > max_img_w) img_w = max_img_w;
  img_w = (std::max)(img_w, 1);

  int resized_w = (std::min)(static_cast<int>(std::ceil(static_cast<float>(target_h) * wh_ratio)), img_w);
  cv::Mat img;
  const int interp = (h < 16) ? cv::INTER_CUBIC : cv::INTER_LINEAR;
  cv::resize(crop_bgr, img, cv::Size((std::max)(1, resized_w), target_h), 0, 0, interp);

  const size_t th = static_cast<size_t>(target_h);
  const size_t iw = static_cast<size_t>(img_w);
  std::vector<float> data(static_cast<size_t>(3) * th * iw, 0.f);
  for (size_t c = 0; c < 3; ++c) {
    for (int y = 0; y < target_h; ++y) {
      const cv::Vec3b *row = img.ptr<cv::Vec3b>(y);
      float *dst_row = data.data() + c * th * iw + static_cast<size_t>(y) * iw;
      for (int x = 0; x < img.cols; ++x) {
        dst_row[x] = (static_cast<float>(row[x][static_cast<int>(c)]) / 255.0f - 0.5f) / 0.5f;
      }
    }
  }
  return data;
}

std::string PPOCRv6Engine::CtcDecode(const float *logits, int T, int C, const std::vector<std::string> &char_dict,
                                     float *out_conf) {
  std::string result;
  int prev = -1;
  float conf_sum = 0.0f;
  int conf_cnt = 0;

  for (int t = 0; t < T; ++t) {
    const size_t row_off = static_cast<size_t>(t) * static_cast<size_t>(C);
    int max_c = 0;
    float max_v = logits[row_off];
    for (int c = 1; c < C; ++c) {
      if (logits[row_off + static_cast<size_t>(c)] > max_v) {
        max_v = logits[row_off + static_cast<size_t>(c)];
        max_c = c;
      }
    }
    if (max_c == 0) {
      prev = -1;
      continue;
    }  // blank token
    if (max_c == prev) continue;  // deduplicate CTC tokens
    if (max_c >= static_cast<int>(char_dict.size())) continue;

    result += char_dict[max_c];
    conf_sum += max_v;
    conf_cnt++;
    prev = max_c;
  }
  if (out_conf) *out_conf = (conf_cnt > 0) ? (conf_sum / static_cast<float>(conf_cnt)) : 0.0f;
  return result;
}

OcrResult PPOCRv6Engine::RecognizeFile(const std::string &file_path) {
  std::string lower_ext = std::filesystem::u8path(file_path).extension().u8string();
  if (!lower_ext.empty() && lower_ext.front() == '.') {
    lower_ext.erase(lower_ext.begin());
  }
  std::transform(lower_ext.begin(), lower_ext.end(), lower_ext.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

  std::vector<cv::Mat> pages;
  bool is_gif = false;
  if (!DecodeImagePagesFromFile(file_path, lower_ext, 64ULL * 1024ULL * 1024ULL, &pages, &is_gif) || pages.empty()) {
    OcrResult res;
    res.success = false;
    return res;
  }
  if (pages.size() == 1) {
    cv::Mat img = ImageFilter::NormalizeToBgr(pages[0]);
    if (img.empty()) {
      OcrResult res;
      res.success = false;
      return res;
    }
    return Recognize(img);
  }

  ImageFilter noop_filter(FilterOptions::StandaloneDefaults());
  std::string merged_text;
  bool filtered = false;
  if (!RecognizeDecodedPages(*this, noop_filter, pages, is_gif, 0, &filtered, &merged_text)) {
    OcrResult res;
    res.success = false;
    return res;
  }
  OcrResult merged;
  merged.success = true;
  merged.full_text = std::move(merged_text);
  return merged;
}

std::vector<OcrBox> PPOCRv6Engine::DetectTextBoxes(const cv::Mat &norm_bgr, const Ort::RunOptions &shrink_run_opts,
                                                   double *out_det_ms) {
  auto t0 = std::chrono::high_resolution_clock::now();

  cv::Mat det_img = norm_bgr.clone();
  cv::Size orig_size = DetResize(det_img, config_.limit_side_len, config_.max_side_limit, 32, config_.det_limit_type);
  int det_h = det_img.rows, det_w = det_img.cols;

  std::vector<float> det_in = DetPreprocess(det_img);
  std::vector<int64_t> det_shape = {1, 3, det_h, det_w};

  const char *in_names[] = {"x"};
  const char *out_names[] = {"fetch_name_0"};

  Ort::Value in_tensor =
      Ort::Value::CreateTensor<float>(*mem_info_, det_in.data(), det_in.size(), det_shape.data(), det_shape.size());

  // Run detection session and shrink CPU arena immediately after detection completes.
  auto det_out = det_session_->Run(shrink_run_opts, in_names, &in_tensor, 1, out_names, 1);
  if (det_out.empty()) {
    return {};
  }
  const size_t det_elems = det_out[0].GetTensorTypeAndShapeInfo().GetElementCount();
  if (det_elems < static_cast<size_t>(det_h) * static_cast<size_t>(det_w)) {
    return {};
  }
  const float *pred = det_out[0].GetTensorData<float>();

  auto t1 = std::chrono::high_resolution_clock::now();
  if (out_det_ms) {
    *out_det_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  }

  cv::Mat bin_map(det_h, det_w, CV_8U);
  for (int i = 0; i < det_h * det_w; ++i) bin_map.data[i] = (pred[i] > config_.det_db_thresh) ? 255 : 0;

  std::vector<std::vector<cv::Point>> contours;
  cv::findContours(bin_map, contours, cv::RETR_LIST, cv::CHAIN_APPROX_SIMPLE);

  float scale_w = static_cast<float>(orig_size.width) / static_cast<float>(det_w);
  float scale_h = static_cast<float>(orig_size.height) / static_cast<float>(det_h);

  std::vector<OcrBox> boxes;
  for (const auto &cnt : contours) {
    if (cnt.size() < 4) continue;
    cv::RotatedRect min_rect = cv::minAreaRect(cnt);
    if ((std::min)(min_rect.size.width, min_rect.size.height) < 3.0f) continue;

    float score = 0.f;
    {
      cv::Rect bbox = cv::boundingRect(cnt);
      bbox &= cv::Rect(0, 0, det_w, det_h);
      if (bbox.area() <= 0) continue;
      cv::Mat crop_mask = cv::Mat::zeros(bbox.size(), CV_8U);
      std::vector<cv::Point> shifted = cnt;
      for (auto &p : shifted) p -= bbox.tl();
      cv::drawContours(crop_mask, std::vector<std::vector<cv::Point>>{shifted}, 0, cv::Scalar(255), cv::FILLED);
      float sum = 0.f;
      int count = 0;
      for (int y = 0; y < bbox.height; ++y) {
        const uchar *mask_row = crop_mask.ptr<uchar>(y);
        const float *pred_row =
            pred + static_cast<std::ptrdiff_t>(bbox.y + y) * static_cast<std::ptrdiff_t>(det_w) + bbox.x;
        for (int x = 0; x < bbox.width; ++x) {
          if (mask_row[x] == 255) {
            sum += pred_row[x];
            count++;
          }
        }
      }
      if (count > 0) score = sum / static_cast<float>(count);
    }
    if (score < config_.det_box_thresh) continue;

    double peri = cv::arcLength(cnt, true);
    std::vector<cv::Point> approx;
    cv::approxPolyDP(cnt, approx, 0.002 * peri, true);
    if (approx.size() < 4) continue;

    double area = cv::contourArea(approx);
    double perimeter = cv::arcLength(approx, true);
    double distance = (perimeter > 1e-4) ? (area * config_.unclip_ratio / perimeter) : 0;

    int ksize = (std::max)(1, static_cast<int>(std::ceil(distance)));
    const int pad = ksize + 2;
    cv::Rect roi = cv::boundingRect(approx);
    const int rx = (std::max)(0, roi.x - pad);
    const int ry = (std::max)(0, roi.y - pad);
    const int rw = (std::min)(det_w - rx, roi.width + (roi.x - rx) + pad);
    const int rh = (std::min)(det_h - ry, roi.height + (roi.y - ry) + pad);
    cv::Rect exp_roi(rx, ry, rw, rh);
    if (exp_roi.area() <= 0) continue;

    cv::Mat poly_mask = cv::Mat::zeros(exp_roi.size(), CV_8U);
    std::vector<cv::Point> local_approx = approx;
    for (auto &p : local_approx) p -= exp_roi.tl();
    cv::drawContours(poly_mask, std::vector<std::vector<cv::Point>>{local_approx}, 0, cv::Scalar(255), cv::FILLED);

    cv::Mat kernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(ksize, ksize));
    cv::dilate(poly_mask, poly_mask, kernel);

    std::vector<std::vector<cv::Point>> dilated;
    cv::findContours(poly_mask, dilated, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
    if (dilated.empty()) continue;

    auto &unclipped = *std::max_element(dilated.begin(), dilated.end(), [](const auto &a, const auto &b) {
      return cv::contourArea(a) < cv::contourArea(b);
    });

    cv::RotatedRect rrect = cv::minAreaRect(unclipped);
    std::vector<cv::Point2f> pts(4);
    rrect.points(pts.data());
    for (auto &p : pts) {
      p += cv::Point2f(static_cast<float>(exp_roi.x), static_cast<float>(exp_roi.y));
    }

    // Order corners as (TL, TR, BL, BR) using X-first grouping so tilted lines (> ~2 deg) do not invert.
    std::sort(pts.begin(), pts.end(), [](const cv::Point2f &a, const cv::Point2f &b) {
      if (a.x != b.x) return a.x < b.x;
      return a.y < b.y;
    });
    cv::Point2f tl = pts[0];
    cv::Point2f bl = pts[1];
    if (bl.y < tl.y) std::swap(tl, bl);
    cv::Point2f tr = pts[2];
    cv::Point2f br = pts[3];
    if (br.y < tr.y) std::swap(tr, br);

    OcrBox obox;
    obox.score = score;
    for (const auto &p : {tl, tr, bl, br}) {
      obox.points.push_back({p.x * scale_w, p.y * scale_h});
    }
    boxes.push_back(std::move(obox));
  }
  return boxes;
}

bool PPOCRv6Engine::RecognizeSingleBox(const cv::Mat &norm_bgr, const OcrBox &box, bool rotate_180_extra,
                                       const Ort::RunOptions &run_opts, std::string *out_text, float *out_conf) {
  cv::Mat crop = GetRotateCrop(norm_bgr, box.points);
  if (crop.empty()) return false;
  if (static_cast<float>(crop.rows) > static_cast<float>(crop.cols) * 1.5f) {
    cv::rotate(crop, crop, cv::ROTATE_90_CLOCKWISE);
  }
  if (rotate_180_extra) {
    cv::rotate(crop, crop, cv::ROTATE_180);
  }

  constexpr int kTargetH = 48;
  const int target_w = (std::max)(
      320,
      static_cast<int>(static_cast<float>(crop.cols) * (static_cast<float>(kTargetH) / static_cast<float>(crop.rows))));
  auto rec_in = RecPreprocess(crop, kTargetH, target_w);
  if (rec_in.empty()) return false;
  const int cur_w = static_cast<int>(rec_in.size()) / (3 * kTargetH);
  if (cur_w <= 0) return false;
  std::vector<int64_t> rec_shape = {1, 3, kTargetH, cur_w};

  Ort::Value rec_tensor =
      Ort::Value::CreateTensor<float>(*mem_info_, rec_in.data(), rec_in.size(), rec_shape.data(), rec_shape.size());

  const char *in_names[] = {"x"};
  const char *out_names[] = {"fetch_name_0"};
  auto r_out = rec_session_->Run(run_opts, in_names, &rec_tensor, 1, out_names, 1);
  if (r_out.empty()) return false;
  auto type_info = r_out[0].GetTensorTypeAndShapeInfo();
  auto shape = type_info.GetShape();
  if (shape.size() < 3 || shape[1] <= 0 || shape[2] <= 0) return false;

  const int T = static_cast<int>(shape[1]);
  const int C = static_cast<int>(shape[2]);
  if (type_info.GetElementCount() < static_cast<size_t>(T) * static_cast<size_t>(C)) return false;
  const float *logits = r_out[0].GetTensorData<float>();

  float conf = 0.0f;
  std::string text = CtcDecode(logits, T, C, dict_, &conf);
  if (out_text) *out_text = std::move(text);
  if (out_conf) *out_conf = conf;
  return true;
}

bool PPOCRv6Engine::ApplyOrientationAndDeskew(cv::Mat &norm_bgr, const Ort::RunOptions &shrink_run_opts,
                                              const Ort::RunOptions &default_run_opts, std::vector<OcrBox> &boxes,
                                              double &total_det_ms, double &rec_probe_ms) {
  bool transformed = false;
  auto run_det = [&]() {
    double det_step_ms = 0.0;
    boxes = DetectTextBoxes(norm_bgr, shrink_run_opts, &det_step_ms);
    total_det_ms += det_step_ms;
    boxes.erase(std::remove_if(boxes.begin(), boxes.end(), [](const OcrBox &b) { return b.points.size() < 4; }),
                boxes.end());
  };

  // Correct 90/270-degree rotated pages when a majority of detected boxes are vertical.
  if (config_.auto_rotate && !boxes.empty()) {
    size_t vert_boxes = 0;
    for (const auto &b : boxes) {
      const BoxAabb aabb = ComputeBoxAabb(b);
      if (aabb.height() > aabb.width() * 1.5f) {
        ++vert_boxes;
      }
    }
    if (vert_boxes * 2 > boxes.size()) {
      const auto samples = TopLongestBoxIndices(boxes, 3);
      double sum0 = 0.0;
      double sum180 = 0.0;
      size_t probed0 = 0;
      size_t probed180 = 0;
      const auto tp0 = std::chrono::high_resolution_clock::now();
      for (size_t idx : samples) {
        std::string t;
        float c = 0.0f;
        if (RecognizeSingleBox(norm_bgr, boxes[idx], false, default_run_opts, &t, &c)) {
          ++probed0;
          if (!t.empty()) sum0 += c;
        }
        if (RecognizeSingleBox(norm_bgr, boxes[idx], true, default_run_opts, &t, &c)) {
          ++probed180;
          if (!t.empty()) sum180 += c;
        }
      }
      rec_probe_ms +=
          std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - tp0).count();
      const float c0 = probed0 ? static_cast<float>(sum0 / static_cast<double>(probed0)) : 0.0f;
      const float c180 = probed180 ? static_cast<float>(sum180 / static_cast<double>(probed180)) : 0.0f;
      norm_bgr = Rotate90Step(norm_bgr, (c180 > c0) ? 270 : 90);
      run_det();
      transformed = true;
    }
  }

  // Deskew rotated documents (2..65 deg) when at least 2 elongated text lines agree on skew.
  if (boxes.size() >= 2) {
    const double skew = EstimateSkewDeg(boxes);
    if (std::abs(skew) >= 2.0 && std::abs(skew) < 65.0) {
      norm_bgr = RotateArbitraryWhite(norm_bgr, skew);
      run_det();
      transformed = true;
    }
  }
  return transformed;
}

bool PPOCRv6Engine::ProbeAndFixUpsideDown180(cv::Mat &norm_bgr, const Ort::RunOptions &shrink_run_opts,
                                             const Ort::RunOptions &default_run_opts, std::vector<OcrBox> &boxes,
                                             std::vector<size_t> &box_row_ids, std::vector<PreDecodedBox> &cached,
                                             double &total_det_ms, double &rec_probe_ms) {
  if (!config_.auto_rotate || boxes.empty()) {
    return false;
  }

  const auto samples = TopLongestBoxIndices(boxes, 3);
  double sum0 = 0.0;
  size_t cnt0 = 0;
  size_t probed0 = 0;
  const auto tp0 = std::chrono::high_resolution_clock::now();
  for (size_t idx : samples) {
    std::string t;
    float c = 0.0f;
    if (RecognizeSingleBox(norm_bgr, boxes[idx], false, default_run_opts, &t, &c)) {
      cached[idx] = {true, t, c};
      ++probed0;
      if (!t.empty()) {
        sum0 += c;
        ++cnt0;
      }
    }
  }
  const float avg0 = probed0 ? static_cast<float>(sum0 / static_cast<double>(probed0)) : 0.0f;
  bool flipped = false;
  if (cnt0 == 0 || avg0 < 0.75f) {
    double sum180 = 0.0;
    size_t probed180 = 0;
    for (size_t idx : samples) {
      std::string t;
      float c = 0.0f;
      if (RecognizeSingleBox(norm_bgr, boxes[idx], true, default_run_opts, &t, &c)) {
        ++probed180;
        if (!t.empty()) {
          sum180 += c;
        }
      }
    }
    const float avg180 = probed180 ? static_cast<float>(sum180 / static_cast<double>(probed180)) : 0.0f;
    if (avg180 > avg0 + 0.05f) {
      flipped = true;
    }
  }
  rec_probe_ms += std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - tp0).count();

  if (flipped) {
    norm_bgr = Rotate90Step(norm_bgr, 180);
    double det_step_ms = 0.0;
    boxes = DetectTextBoxes(norm_bgr, shrink_run_opts, &det_step_ms);
    total_det_ms += det_step_ms;
    boxes.erase(std::remove_if(boxes.begin(), boxes.end(), [](const OcrBox &b) { return b.points.size() < 4; }),
                boxes.end());
    box_row_ids = SortBoxesReadingOrder(boxes);
    cached.assign(boxes.size(), PreDecodedBox{});
    return true;
  }
  return false;
}

OcrResult PPOCRv6Engine::Recognize(const cv::Mat &bgr_image) {
  std::lock_guard<std::mutex> lock(mutex_);
  OcrResult result;
  if (!initialized_ || bgr_image.empty()) return result;

  // Trim glibc heap after all temporary cv::Mat and Ort::Value buffers leave scope.
  ScopedHeapTrim heap_trim_guard;

  try {
    Ort::RunOptions default_run_opts{nullptr};
    Ort::RunOptions shrink_run_opts;
    shrink_run_opts.AddConfigEntry("memory.enable_memory_arena_shrinkage", "cpu:0");

    cv::Mat norm_bgr = ImageFilter::NormalizeToBgr(bgr_image);
    if (norm_bgr.empty()) return result;

    // Upscale tiny low-resolution images (<256px) or compact narrow-row wired tables (<800px,
    // median cell height <28px) before Det+Rec to preserve tight glyph spacing and small grid cells.
    std::vector<cv::Rect> pre_table_cells;
    bool has_pre_table_cells = false;
    const int max_dim = (std::max)(norm_bgr.cols, norm_bgr.rows);
    if (max_dim < 256) {
      cv::Mat upscaled;
      cv::resize(norm_bgr, upscaled, cv::Size(), 2.0, 2.0, cv::INTER_CUBIC);
      norm_bgr = std::move(upscaled);
    } else if (max_dim < 800) {
      pre_table_cells = DetectWiredTableCells(norm_bgr);
      has_pre_table_cells = true;
      if (pre_table_cells.size() >= 6) {
        std::vector<int> cell_heights;
        cell_heights.reserve(pre_table_cells.size());
        for (const auto &r : pre_table_cells) {
          cell_heights.push_back(r.height);
        }
        const auto ch_mid = static_cast<std::ptrdiff_t>(cell_heights.size() / 2);
        std::nth_element(cell_heights.begin(), cell_heights.begin() + ch_mid, cell_heights.end());
        if (cell_heights[cell_heights.size() / 2] < 28) {
          cv::Mat upscaled;
          cv::resize(norm_bgr, upscaled, cv::Size(), 2.0, 2.0, cv::INTER_CUBIC);
          norm_bgr = std::move(upscaled);
          pre_table_cells.clear();
          has_pre_table_cells = false;
        }
      }
    }

    std::vector<OcrBox> boxes = DetectTextBoxes(norm_bgr, shrink_run_opts, &result.det_ms);
    boxes.erase(std::remove_if(boxes.begin(), boxes.end(), [](const OcrBox &b) { return b.points.size() < 4; }),
                boxes.end());

    double rec_probe_ms = 0.0;
    const bool transformed_orient =
        ApplyOrientationAndDeskew(norm_bgr, shrink_run_opts, default_run_opts, boxes, result.det_ms, rec_probe_ms);

    std::vector<size_t> box_row_ids = SortBoxesReadingOrder(boxes);

    if (boxes.empty()) {
      result.success = true;
      result.rec_ms = rec_probe_ms;
      result.total_ms = result.det_ms + result.rec_ms;
      return result;
    }

    if (boxes.size() == 1) {
      const auto &pts = boxes[0].points;
      float dx = pts[1].x - pts[0].x, dy = pts[1].y - pts[0].y;
      float w = std::sqrt(dx * dx + dy * dy);
      float hx = pts[3].x - pts[0].x, hy = pts[3].y - pts[0].y;
      float h = std::sqrt(hx * hx + hy * hy);
      if (w * h < 200.0f || (std::max)(w, h) < 16.0f) {
        result.success = true;
        result.rec_ms = rec_probe_ms;
        result.total_ms = result.det_ms + result.rec_ms;
        return result;
      }
    }

    std::vector<PreDecodedBox> cached(boxes.size());
    const bool transformed_flip = ProbeAndFixUpsideDown180(norm_bgr, shrink_run_opts, default_run_opts, boxes,
                                                           box_row_ids, cached, result.det_ms, rec_probe_ms);
    if (transformed_orient || transformed_flip) {
      pre_table_cells.clear();
      has_pre_table_cells = false;
    }

    size_t last_uncached_bi = SIZE_MAX;
    for (size_t i = boxes.size(); i > 0; --i) {
      if (!cached[i - 1].valid) {
        last_uncached_bi = i - 1;
        break;
      }
    }

    // Recognition pipeline
    const bool has_multiple_rows = !box_row_ids.empty() && box_row_ids.back() > box_row_ids.front();
    auto tr0 = std::chrono::high_resolution_clock::now();
    size_t last_emitted_row = SIZE_MAX;
    size_t last_emitted_idx = SIZE_MAX;
    std::vector<size_t> emitted_row_ids;
    emitted_row_ids.reserve(boxes.size());

    for (size_t bi = 0; bi < boxes.size(); ++bi) {
      const auto &b = boxes[bi];
      std::string text;
      float conf = 0.0f;
      const bool is_last_uncached = (bi == last_uncached_bi);
      if (bi < cached.size() && cached[bi].valid) {
        text = std::move(cached[bi].text);
        conf = cached[bi].conf;
      } else if (!RecognizeSingleBox(norm_bgr, b, false, is_last_uncached ? shrink_run_opts : default_run_opts, &text,
                                     &conf)) {
        continue;
      }

      constexpr float kAutoRotateBoxRetryThresh = 0.72f;
      constexpr float kVerticalBoxRetryThresh = 0.65f;
      constexpr float kMinRetryConfMargin = 0.08f;
      const BoxAabb cur_aabb = ComputeBoxAabb(b);
      const bool is_vertical_box = cur_aabb.height() > cur_aabb.width() * 1.5f;
      const float retry_thresh =
          config_.auto_rotate ? kAutoRotateBoxRetryThresh : (is_vertical_box ? kVerticalBoxRetryThresh : -1.0f);
      if (conf < retry_thresh) {
        const bool release_retry_arena = (last_uncached_bi == SIZE_MAX || bi >= last_uncached_bi);
        std::string alt_text;
        float alt_conf = 0.0f;
        if (RecognizeSingleBox(norm_bgr, b, true, release_retry_arena ? shrink_run_opts : default_run_opts, &alt_text,
                               &alt_conf) &&
            !alt_text.empty() && alt_conf > conf + kMinRetryConfMargin) {
          text = std::move(alt_text);
          conf = alt_conf;
        }
      }
      if (!text.empty()) {
        if (conf < 0.35f && ImageFilter::CountEffectiveChars(text) <= 2) {
          continue;
        }

        OcrLine line;
        line.text = text;
        line.confidence = conf;
        line.box = b;
        result.lines.push_back(std::move(line));

        const size_t cur_row = (bi < box_row_ids.size()) ? box_row_ids[bi] : bi;
        emitted_row_ids.push_back(cur_row);
        if (!result.full_text.empty()) {
          if (cur_row == last_emitted_row) {
            const char *sep = " ";
            if (has_multiple_rows && last_emitted_idx < boxes.size()) {
              const BoxAabb prev_box = ComputeBoxAabb(boxes[last_emitted_idx]);
              const BoxAabb cur_box = ComputeBoxAabb(boxes[bi]);
              const float min_h = (std::min)(prev_box.height(), cur_box.height());
              if (cur_box.left - prev_box.right > 1.8f * min_h) {
                sep = "\t";
              }
            }
            result.full_text += sep;
          } else {
            result.full_text += "\n";
          }
        }
        result.full_text += text;
        last_emitted_row = cur_row;
        last_emitted_idx = bi;
      }
    }

    if (!result.lines.empty()) {
      const std::vector<cv::Rect> &table_cells =
          has_pre_table_cells ? pre_table_cells : DetectWiredTableCells(norm_bgr);
      const std::string grid_text =
          table_cells.empty() ? std::string() : FormatWiredTableOutput(table_cells, result.lines);
      if (!grid_text.empty()) {
        result.full_text = grid_text;
      } else {
        const std::string aligned_text = FormatTabularAlignedText(result.lines, emitted_row_ids);
        if (!aligned_text.empty()) {
          result.full_text = aligned_text;
        }
      }
    }

    auto tr1 = std::chrono::high_resolution_clock::now();
    result.rec_ms = rec_probe_ms + std::chrono::duration<double, std::milli>(tr1 - tr0).count();
    result.total_ms = result.det_ms + result.rec_ms;
    result.success = true;
    return result;
  } catch (const std::exception &ex) {
    LOG_ERROR("[PPOCRv6] Exception during recognition: {}", ex.what());
    result.success = false;
    return result;
  }
}

}  // namespace ocr
}  // namespace worker
}  // namespace snowrevery
