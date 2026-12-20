// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include <cassert>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <stdexcept>
#include <string>
#include <vector>

#include "common/logger.h"
#include "storage/storage_engine.h"
#include "tests/test_helper.h"
#include "worker/l3_image_parser.h"
#include "worker/ocr/image_filter.h"
#include "worker/ocr/ocr_engine_factory.h"
#include "worker/ocr/ppocr_v6_engine.h"

using namespace snowrevery::worker;
using namespace snowrevery::worker::ocr;

struct SyntheticDataset {
  std::string dir;
  std::string icon_path;
  std::string stripe_path;
  std::string solid_path;
  std::string doc_png_path;
  std::string doc_jpg_path;
  std::string svg_path;
  std::string noise_bmp_path;

  SyntheticDataset() {
    auto tmp = std::filesystem::temp_directory_path();
    dir = (tmp /
           ("snowrevery_synthetic_ocr_" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count())))
              .string();
    std::filesystem::create_directories(dir);

    icon_path = (std::filesystem::path(dir) / "icon_16x16.png").string();
    stripe_path = (std::filesystem::path(dir) / "stripe_2x500.png").string();
    solid_path = (std::filesystem::path(dir) / "solid_white.jpg").string();
    doc_png_path = (std::filesystem::path(dir) / "doc_standard.png").string();
    doc_jpg_path = (std::filesystem::path(dir) / "doc_standard.jpg").string();
    svg_path = (std::filesystem::path(dir) / "vector_badge.svg").string();

    // 1. Icon (16x16)
    cv::Mat icon(16, 16, CV_8UC3, cv::Scalar(128, 128, 128));
    cv::imwrite(icon_path, icon);

    // 2. Stripe (2x500)
    cv::Mat stripe(2, 500, CV_8UC3, cv::Scalar(64, 64, 64));
    cv::imwrite(stripe_path, stripe);

    // 3. Solid color (300x300 white, larger than min_side 120 to test stddev blank filter)
    cv::Mat solid(300, 300, CV_8UC3, cv::Scalar(255, 255, 255));
    cv::imwrite(solid_path, solid);

    // 4. Document image with text (600x800 white background with black text)
    cv::Mat doc(600, 800, CV_8UC3, cv::Scalar(255, 255, 255));
    cv::putText(doc, "Snowrevery AI OCR Engine 2026", cv::Point(50, 120), cv::FONT_HERSHEY_SIMPLEX, 1.0,
                cv::Scalar(0, 0, 0), 2);
    cv::putText(doc, "Natural Language Processing", cv::Point(50, 240), cv::FONT_HERSHEY_SIMPLEX, 1.0,
                cv::Scalar(0, 0, 0), 2);
    cv::imwrite(doc_png_path, doc);
    cv::imwrite(doc_jpg_path, doc);

    // 5. SVG
    std::ofstream ofs(svg_path);
    ofs << "<svg xmlns=\"http://www.w3.org/2000/svg\"><text x=\"20\" y=\"35\">统一社会信用代码 财务报销审批单</text></svg>";
    ofs.close();

    // 6. Single character BMP (simulates noise image with only 1 effective char)
    noise_bmp_path = (std::filesystem::path(dir) / "single_char.bmp").string();
    cv::Mat noise(300, 300, CV_8UC3, cv::Scalar(255, 255, 255));
    cv::putText(noise, "A", cv::Point(100, 200), cv::FONT_HERSHEY_SIMPLEX, 3.0, cv::Scalar(0, 0, 0), 4);
    cv::imwrite(noise_bmp_path, noise);
  }

  ~SyntheticDataset() {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
  }
};

void TestImageFilter() {
  std::cout << "\n======================================================\n";
  std::cout << "[Test 1/4] Testing Scientific Image Filter Rules...\n";
  std::cout << "======================================================\n";

  ImageFilter filter;
  SyntheticDataset syn;
  std::string img_dataset = snowrevery::test::FindTestDatasetDir() + "/img";

  // 1. Test icon filtering
  std::string icon_path = img_dataset + "/icon_small_121.png";
  if (!std::filesystem::exists(icon_path)) {
    icon_path = syn.icon_path;
  }
  auto dec_icon = filter.PrecheckFile(icon_path);
  std::cout << "  Icon filter check (" << icon_path
            << "): " << (dec_icon == FilterDecision::kTooSmallIconOrThumbnail ? "PASS (Filtered as Icon)" : "FAIL")
            << "\n";
  assert(dec_icon == FilterDecision::kTooSmallIconOrThumbnail);

  // 2. Test divider stripe filtering
  std::string stripe_path = img_dataset + "/divider_stripe_161.png";
  if (!std::filesystem::exists(stripe_path)) {
    stripe_path = syn.stripe_path;
  }
  auto dec_stripe = filter.PrecheckFile(stripe_path);
  std::cout << "  Stripe filter check (" << stripe_path
            << "): " << (dec_stripe == FilterDecision::kExtremeAspectRatioStrip ? "PASS (Filtered as Stripe)" : "FAIL")
            << "\n";
  assert(dec_stripe == FilterDecision::kExtremeAspectRatioStrip);

  // 3. Test solid color / blank filtering
  std::string solid_path = img_dataset + "/solid_color_163.jpg";
  if (!std::filesystem::exists(solid_path)) {
    solid_path = syn.solid_path;
  }
  cv::Mat img = cv::imread(solid_path);
  auto dec_solid = filter.CheckDecodedImage(img);
  std::cout << "  Solid color check (" << solid_path
            << "): " << (dec_solid == FilterDecision::kSolidColorOrBlank ? "PASS (Filtered as Solid Color)" : "FAIL")
            << "\n";
  assert(dec_solid == FilterDecision::kSolidColorOrBlank);

  // 4. Test real document/screenshot must PASS
  std::string real_screenshot = img_dataset + "/doc_standard_013.png";
  if (!std::filesystem::exists(real_screenshot)) {
    real_screenshot = syn.doc_png_path;
  }
  auto dec_real = filter.PrecheckFile(real_screenshot);
  std::cout << "  Real screenshot check (" << real_screenshot
            << "): " << (dec_real == FilterDecision::kPass ? "PASS (Preserved for OCR)" : "FAIL") << "\n";
  assert(dec_real == FilterDecision::kPass);

  // 5. Test path precheck for cache & thumbnails (POSIX & Windows separators)
  assert(ImageFilter::IsCacheOrThumbnailPath("/tmp/cache/WeAppIcon/123.jpg"));
  assert(ImageFilter::IsCacheOrThumbnailPath("C:\\Users\\demo\\Thumb\\574_1788.jpg"));
  assert(ImageFilter::IsCacheOrThumbnailPath("/tmp/msg/Thumb/574_1788_thumb.jpg"));
  assert(!ImageFilter::IsCacheOrThumbnailPath("/tmp/work/invoice_2026.png"));
  std::cout << "  Path-based cache & thumbnail filter check: PASS\n";

  // 5b. Test long-image aspect ratio rejection, panoramic acceptance, pixel ceiling, and RGBA normalization
  assert(filter.CheckDimensions(1080, 10000) == FilterDecision::kExtremeAspectRatioStrip);
  assert(filter.CheckDimensions(1080, 4000) == FilterDecision::kPass);
  assert(filter.CheckDimensions(10000, 10000) == FilterDecision::kTooManyPixels);
  {
    // Transparent BGRA image with dark pixels on transparent (0,0,0,0) canvas
    cv::Mat rgba(200, 500, CV_8UC4, cv::Scalar(0, 0, 0, 0));
    cv::putText(rgba, "Invoice 2026", cv::Point(30, 120), cv::FONT_HERSHEY_SIMPLEX, 1.5, cv::Scalar(0, 0, 0, 255), 3);
    cv::Mat bgr = ImageFilter::NormalizeToBgr(rgba);
    assert(bgr.channels() == 3);
    assert(filter.CheckDecodedImage(bgr) == FilterDecision::kPass);
  }
  std::cout << "  Long-strip, pixel-cap & RGBA white-composite check: PASS\n";

  // 6. Test CountEffectiveChars
  assert(ImageFilter::CountEffectiveChars("福") == 1);
  assert(ImageFilter::CountEffectiveChars("哈哈哈") == 3);
  assert(ImageFilter::CountEffectiveChars("3.0") == 2);
  assert(ImageFilter::CountEffectiveChars("《走线》") == 2);
  assert(ImageFilter::CountEffectiveChars("辽宁人社") == 4);
  assert(ImageFilter::CountEffectiveChars("统一社会信用代码") == 8);
  std::cout << "  Effective character count validation: PASS\n";

  // 7. Test ProbeBufferDimensions (in-memory zero-allocation dimension probe)
  std::string probe_png = std::filesystem::exists(img_dataset + "/doc_standard_013.png")
                              ? (img_dataset + "/doc_standard_013.png")
                              : syn.doc_png_path;
  std::ifstream f_png(probe_png, std::ios::binary);
  if (f_png.is_open()) {
    std::vector<uint8_t> png_buf((std::istreambuf_iterator<char>(f_png)), std::istreambuf_iterator<char>());
    auto dim = ImageFilter::ProbeBufferDimensions(png_buf.data(), png_buf.size());
    assert(dim.valid && dim.width > 0 && dim.height > 0);
    std::cout << "  ProbeBufferDimensions (PNG: " << dim.width << "x" << dim.height << "): PASS\n";
  }

  std::string probe_jpg = std::filesystem::exists(img_dataset + "/doc_standard_003.jpg")
                              ? (img_dataset + "/doc_standard_003.jpg")
                              : syn.doc_jpg_path;
  std::ifstream f_jpg(probe_jpg, std::ios::binary);
  if (f_jpg.is_open()) {
    std::vector<uint8_t> jpg_buf((std::istreambuf_iterator<char>(f_jpg)), std::istreambuf_iterator<char>());
    auto dim = ImageFilter::ProbeBufferDimensions(jpg_buf.data(), jpg_buf.size());
    assert(dim.valid && dim.width > 0 && dim.height > 0);
    std::cout << "  ProbeBufferDimensions (JPEG: " << dim.width << "x" << dim.height << "): PASS\n";
  }

  // 8. Test headerless DIB ProbeBufferDimensions & StandaloneDefaults policy
  {
    std::vector<uint8_t> dib(40, 0);
    dib[0] = 40;
    dib[4] = 0x40;
    dib[5] = 0x01;  // width = 320
    dib[8] = 0xF0;
    dib[9] = 0x00;  // height = 240
    dib[12] = 1;    // planes
    dib[14] = 32;   // bpp
    auto require_true = [](bool cond, const char *msg) {
      if (!cond) {
        throw std::runtime_error(std::string("Assertion failed: ") + msg);
      }
    };
    auto dim = ImageFilter::ProbeBufferDimensions(dib.data(), dib.size());
    require_true(dim.valid && dim.width == 320 && dim.height == 240, "DIB 320x240 probe");

    dib[12] = 2;  // invalid planes
    require_true(!ImageFilter::ProbeBufferDimensions(dib.data(), dib.size()).valid, "invalid DIB planes rejected");

    ImageFilter standalone(FilterOptions::StandaloneDefaults());
    require_true(standalone.CheckDimensions(48, 48) == FilterDecision::kPass, "Standalone 48x48 allowed");
    require_true(standalone.CheckDimensions(1080, 12000) == FilterDecision::kPass, "Standalone long strip allowed");
    require_true(standalone.CheckDimensions(10000, 10000) == FilterDecision::kTooManyPixels,
                 "Standalone 100MP rejected");

    // 9. Test FITS & Alias PIX header dimension probing
    std::vector<uint8_t> fits(2880, ' ');
    auto set_card = [&](size_t idx, const std::string &text) {
      std::memcpy(fits.data() + idx * 80, text.data(), (std::min)(size_t{80}, text.size()));
    };
    set_card(0, "SIMPLE  =                    T");
    set_card(1, "BITPIX  =                    8");
    set_card(2, "NAXIS   =                    3");
    set_card(3, "NAXIS1  =                  826");
    set_card(4, "NAXIS2  =                 1169");
    set_card(5, "NAXIS3  =                    3");
    set_card(6, "END");
    auto fdim = ImageFilter::ProbeBufferDimensions(fits.data(), fits.size());
    require_true(fdim.valid && fdim.width == 826 && fdim.height == 1169, "FITS 826x1169 probe");

    std::vector<uint8_t> pix_tiny = {0, 16, 0, 16, 0, 0, 0, 0, 0, 24};
    require_true(filter.PrecheckBuffer("small.pix", pix_tiny.data(), pix_tiny.size()) ==
                     FilterDecision::kTooSmallIconOrThumbnail,
                 "Embedded 16x16 .pix rejected");
    require_true(standalone.PrecheckBuffer("small.pix", pix_tiny.data(), pix_tiny.size()) == FilterDecision::kPass,
                 "Standalone 16x16 .pix allowed");
  }
  std::cout << "  Headerless DIB, FITS, Alias PIX & StandaloneDefaults check: PASS\n";

  std::cout << ">>> Test 1 (Scientific Image Filter): SUCCESS!\n";
}

void TestPPOCRv6Engine() {
  std::cout << "\n======================================================\n";
  std::cout << "[Test 2/4] Testing PP-OCRv6 Engine (Normal & HighPerf)...\n";
  std::cout << "======================================================\n";

  auto engine = OcrEngineFactory::CreateDefaultEngine(snowrevery::test::FindModelsDir(), OcrMode::kNormal);
  assert(engine != nullptr);
  std::cout << "  PP-OCRv6 Engine instantiated and initialized successfully.\n";

  SyntheticDataset syn;
  std::string img_dataset = snowrevery::test::FindTestDatasetDir() + "/img";
  std::string test_img = img_dataset + "/doc_standard_025.jpg";
  bool is_synthetic = false;
  if (!std::filesystem::exists(test_img)) {
    test_img = syn.doc_jpg_path;
    is_synthetic = true;
  }

  // Normal mode (1 thread)
  engine->SetMode(OcrMode::kNormal);
  auto res_normal = engine->RecognizeFile(test_img);
  std::cout << "  [Normal Mode (1 core)] Det: " << res_normal.det_ms << "ms | Rec: " << res_normal.rec_ms
            << "ms | Total: " << res_normal.total_ms << "ms\n";
  std::cout << "  Extracted Text snippet: " << res_normal.full_text.substr(0, 60) << "...\n";
  assert(res_normal.success);
  assert(!res_normal.lines.empty());
  const bool matched_ocr_text = is_synthetic ? (res_normal.full_text.find("Snowrevery") != std::string::npos ||
                                                res_normal.full_text.find("Engine") != std::string::npos ||
                                                res_normal.full_text.find("Language") != std::string::npos)
                                             : (res_normal.full_text.find("自然语言处理") != std::string::npos ||
                                                res_normal.full_text.find("文档编号") != std::string::npos);
  if (!matched_ocr_text) {
    throw std::runtime_error("Expected OCR snippet not found in res_normal");
  }

  // High performance mode (multi-thread)
  engine->SetMode(OcrMode::kHighPerformance);
  auto res_hp = engine->RecognizeFile(test_img);
  std::cout << "  [HighPerf Mode (multi)] Det: " << res_hp.det_ms << "ms | Rec: " << res_hp.rec_ms
            << "ms | Total: " << res_hp.total_ms << "ms\n";
  assert(res_hp.success);

  // Verify DetResize strategies: empty guard, kMax(960) downscale/no-upscale, and strict kMin cap
  {
    cv::Mat empty_mat;
    assert(PPOCRv6Engine::DetResize(empty_mat).empty());

    cv::Mat shot4k(2160, 3840, CV_8UC3, cv::Scalar(255, 255, 255));
    PPOCRv6Engine::DetResize(shot4k, 960, 2048, 32, DetLimitType::kMax);
    assert(shot4k.cols == 960 && shot4k.rows == 544);

    cv::Mat small_ui(140, 260, CV_8UC3, cv::Scalar(255, 255, 255));
    PPOCRv6Engine::DetResize(small_ui, 960, 2048, 32, DetLimitType::kMax);
    assert(small_ui.cols == 256 && small_ui.rows == 128);

    cv::Mat narrow_kmin(2000, 200, CV_8UC3, cv::Scalar(255, 255, 255));
    PPOCRv6Engine::DetResize(narrow_kmin, 736, 2000, 32, DetLimitType::kMin);
    assert(std::max(narrow_kmin.cols, narrow_kmin.rows) <= 2000);
  }
  std::cout << "  DetResize kMax(960) & kMin clamp checks: PASS\n";

  // Verify vertical 90-degree rotated text crop support
  {
    cv::Mat horiz(160, 560, CV_8UC3, cv::Scalar(255, 255, 255));
    cv::putText(horiz, "VERTICAL HEADER 2026", cv::Point(24, 100), cv::FONT_HERSHEY_SIMPLEX, 1.1,
                cv::Scalar(0, 0, 0), 2);
    cv::Mat vert;
    cv::rotate(horiz, vert, cv::ROTATE_90_COUNTERCLOCKWISE);
    auto vres = engine->Recognize(vert);
    assert(vres.success);
    assert(vres.full_text.find("VERTICAL") != std::string::npos ||
           vres.full_text.find("HEADER") != std::string::npos || vres.full_text.find("2026") != std::string::npos);
  }
  std::cout << "  Vertical text crop 90-deg rotation check: PASS\n";

  // Verify XY-Cut two-column reading order (left column precedes right column)
  {
    cv::Mat two_col(360, 820, CV_8UC3, cv::Scalar(255, 255, 255));
    cv::putText(two_col, "MAIN DOCUMENT HEADER", cv::Point(180, 48), cv::FONT_HERSHEY_SIMPLEX, 1.0, cv::Scalar(0, 0, 0),
                2, cv::LINE_AA);
    cv::putText(two_col, "Left column alpha", cv::Point(30, 120), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2,
                cv::LINE_AA);
    cv::putText(two_col, "Left column beta", cv::Point(30, 180), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2,
                cv::LINE_AA);
    cv::putText(two_col, "Left column gamma", cv::Point(30, 240), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0), 2,
                cv::LINE_AA);
    cv::putText(two_col, "Right column first", cv::Point(470, 120), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0),
                2, cv::LINE_AA);
    cv::putText(two_col, "Right column second", cv::Point(470, 180), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0),
                2, cv::LINE_AA);
    cv::putText(two_col, "Right column third", cv::Point(470, 240), cv::FONT_HERSHEY_SIMPLEX, 0.8, cv::Scalar(0, 0, 0),
                2, cv::LINE_AA);
    auto col_res = engine->Recognize(two_col);
    const size_t pos_left_gamma = col_res.full_text.find("gamma");
    const size_t pos_right_first = col_res.full_text.find("first");
    if (!col_res.success || pos_left_gamma == std::string::npos || pos_right_first == std::string::npos ||
        !(pos_left_gamma < pos_right_first)) {
      throw std::runtime_error("Two-column XY-Cut check failed: " + col_res.full_text);
    }
  }
  std::cout << "  Two-column XY-Cut reading order check: PASS\n";

  // Verify 360-degree orientation detection (90 / 180 / 270 deg) + mixed-180 retry + opt-out
  {
    // Deterministic synthetic target (runs in both CI and local environments)
    cv::Mat src = cv::imread(syn.doc_png_path);
    if (src.empty()) {
      throw std::runtime_error("Failed to read synthetic image for orientation tests: " + syn.doc_png_path);
    }
    for (int deg : {cv::ROTATE_180, cv::ROTATE_90_CLOCKWISE, cv::ROTATE_90_COUNTERCLOCKWISE}) {
      cv::Mat rimg;
      cv::rotate(src, rimg, deg);
      auto rres = engine->Recognize(rimg);
      if (!rres.success || rres.full_text.find("Processing") == std::string::npos) {
        throw std::runtime_error("360-deg auto_rotate check failed for cv::RotateCode=" + std::to_string(deg) + ": " +
                                 rres.full_text);
      }
    }

    // Optional real Chinese document 180-deg check when external test_dataset is available
    const std::string real_img_path = img_dataset + "/doc_standard_013.png";
    if (std::filesystem::exists(real_img_path)) {
      cv::Mat real_src = cv::imread(real_img_path);
      if (!real_src.empty()) {
        cv::Mat real_180;
        cv::rotate(real_src, real_180, cv::ROTATE_180);
        auto real_res = engine->Recognize(real_180);
        if (!real_res.success || real_res.full_text.find("文档编号") == std::string::npos) {
          throw std::runtime_error("Real doc 180-deg auto_rotate check failed: " + real_res.full_text);
        }
      }
    }

    // Per-box low-confidence 180-deg retry for mixed-orientation boxes
    cv::Mat mixed_180(280, 520, CV_8UC3, cv::Scalar(255, 255, 255));
    cv::putText(mixed_180, "TOP HEADER", cv::Point(40, 55), cv::FONT_HERSHEY_SIMPLEX, 0.9, cv::Scalar(0, 0, 0), 2,
                cv::LINE_AA);
    cv::Mat mid_box(64, 340, CV_8UC3, cv::Scalar(255, 255, 255));
    cv::putText(mid_box, "UPSIDE LINE", cv::Point(30, 44), cv::FONT_HERSHEY_SIMPLEX, 0.9, cv::Scalar(0, 0, 0), 2,
                cv::LINE_AA);
    cv::rotate(mid_box, mid_box, cv::ROTATE_180);
    mid_box.copyTo(mixed_180(cv::Rect(40, 95, mid_box.cols, mid_box.rows)));
    cv::putText(mixed_180, "BOTTOM FOOTER", cv::Point(40, 225), cv::FONT_HERSHEY_SIMPLEX, 0.9, cv::Scalar(0, 0, 0), 2,
                cv::LINE_AA);
    auto mres = engine->Recognize(mixed_180);
    if (!mres.success || mres.full_text.find("TOP HEADER") == std::string::npos ||
        mres.full_text.find("UPSIDE LINE") == std::string::npos ||
        mres.full_text.find("BOTTOM FOOTER") == std::string::npos) {
      throw std::runtime_error("Mixed-180 orientation check failed: " + mres.full_text);
    }

    // Explicit opt-out (auto_rotate = false) preserves raw 180-deg behavior
    OcrConfig no_rot_cfg;
    std::string models_dir = snowrevery::test::FindModelsDir();
    no_rot_cfg.det_model_path = models_dir + "/PP-OCRv6_tiny_det_onnx/inference.onnx";
    no_rot_cfg.rec_model_path = models_dir + "/PP-OCRv6_tiny_rec_onnx/inference.onnx";
    no_rot_cfg.dict_path = models_dir + "/PP-OCRv6_tiny_rec_onnx/chars.txt";
    no_rot_cfg.auto_rotate = false;
    PPOCRv6Engine no_rot_eng;
    if (!no_rot_eng.Initialize(no_rot_cfg)) {
      throw std::runtime_error("Failed to initialize no-auto-rotate PPOCRv6Engine");
    }
    cv::Mat r180;
    cv::rotate(src, r180, cv::ROTATE_180);
    auto nres = no_rot_eng.Recognize(r180);
    if (!nres.success || nres.full_text.find("Processing") != std::string::npos) {
      throw std::runtime_error("Expected 180-deg opt-out NOT to recognize upright text");
    }
  }
  std::cout << "  360-deg orientation & mixed-180 auto-correction check: PASS\n";

  std::cout << ">>> Test 2 (PP-OCRv6 Engine): SUCCESS!\n";
}

void TestL3ImageParser() {
  std::cout << "\n======================================================\n";
  std::cout << "[Test 3/4] Testing L3 Image Parser & Diverse Formats...\n";
  std::cout << "======================================================\n";

  L3ImageParser parser(OcrMode::kNormal, snowrevery::test::FindModelsDir());

  // Check supported extensions
  std::vector<std::string> exts = {"png", "jpg", "jpeg", "jfif", "bmp", "dib", "webp", "tiff",
                                   "tif", "gif", "fit",  "fits", "pix", "pnm", "svg"};
  for (const auto &e : exts) {
    if (!parser.IsSupported(e)) {
      throw std::runtime_error("Expected image extension supported: " + e);
    }
  }
  if (parser.IsSupported("tga")) {
    throw std::runtime_error("Unexpectedly supported extension: tga");
  }
  std::cout << "  Format support validated: png, jpg, jpeg, jfif, bmp, dib, webp, tiff, tif, gif, fit, fits, pix, pnm, "
               "svg.\n";

  SyntheticDataset syn;
  std::string img_dataset = snowrevery::test::FindTestDatasetDir() + "/img";

  // Test SVG text extraction (0 OCR overhead)
  std::string svg_path = img_dataset + "/vector_badge_181.svg";
  if (!std::filesystem::exists(svg_path)) {
    svg_path = syn.svg_path;
  }
  std::string svg_text;
  bool ok = parser.Parse(svg_path, "svg", &svg_text);
  std::cout << "  SVG parsing (" << svg_path << "): ok=" << ok << " | text: '" << svg_text << "'\n";
  assert(ok);
  assert(!svg_text.empty());

  // Test PNG and JPG parsing
  std::vector<std::pair<std::string, std::string>> sample_files = {{img_dataset + "/doc_standard_013.png", "png"},
                                                                   {img_dataset + "/receipt_angled_093.png", "png"},
                                                                   {img_dataset + "/dark_code_085.jpg", "jpg"}};
  bool tested_any_image = false;
  for (const auto &[path, ext] : sample_files) {
    if (!std::filesystem::exists(path)) continue;
    std::string text;
    bool ok_parse = parser.Parse(path, ext, &text);
    (void)ok_parse;
    std::cout << "  Parsed " << path << " -> " << text.size() << " bytes text\n";
    assert(ok_parse);
    assert(!text.empty());
    tested_any_image = true;
  }
  if (!tested_any_image) {
    std::string text;
    bool ok_syn = parser.Parse(syn.doc_png_path, "png", &text);
    (void)ok_syn;
    std::cout << "  Parsed synthetic doc PNG -> " << text.size() << " bytes text\n";
    assert(ok_syn);
    assert(!text.empty());
  }

  // Test noise image with only 1 char (simulating noise image with min_chars filter)
  std::string noise_bmp = syn.noise_bmp_path;
  std::string noise_text;
  parser.set_min_effective_chars(4);
  bool ok_noise = parser.Parse(noise_bmp, "bmp", &noise_text);
  (void)ok_noise;
  std::cout << "  Noise image check (" << noise_bmp << ") with min_chars=4: text length=" << noise_text.size()
            << " (Expected 0/skipped)\n";
  assert(ok_noise);
  assert(noise_text.empty());

  // When threshold is 0, text is preserved
  parser.set_min_effective_chars(0);
  parser.Parse(noise_bmp, "bmp", &noise_text);
  std::cout << "  Noise image check (" << noise_bmp << ") with min_chars=0: text='" << noise_text << "'\n";
  assert(!noise_text.empty());

  // Test DIB (both BM-wrapped and headerless BITMAPINFOHEADER) via file & buffer
  {
    parser.set_min_effective_chars(4);
    cv::Mat dib_img(240, 640, CV_8UC3, cv::Scalar(255, 255, 255));
    cv::putText(dib_img, "Snowrevery DIB Format 2026", cv::Point(30, 140), cv::FONT_HERSHEY_SIMPLEX, 1.1,
                cv::Scalar(0, 0, 0), 2);
    std::vector<uchar> bmp_bytes;
    auto require_true = [](bool cond, const char *msg) {
      if (!cond) {
        throw std::runtime_error(std::string("DIB test failed: ") + msg);
      }
    };
    require_true(cv::imencode(".bmp", dib_img, bmp_bytes), "imencode .bmp");
    require_true(bmp_bytes.size() > 54 && bmp_bytes[0] == 'B' && bmp_bytes[1] == 'M', "BMP header check");

    std::string bm_dib_path = (std::filesystem::path(syn.dir) / "sample_bm.dib").string();
    {
      std::ofstream ofs(bm_dib_path, std::ios::binary);
      ofs.write(reinterpret_cast<const char *>(bmp_bytes.data()), static_cast<std::streamsize>(bmp_bytes.size()));
    }
    std::string raw_dib_path = (std::filesystem::path(syn.dir) / "sample_headerless.dib").string();
    {
      std::ofstream ofs(raw_dib_path, std::ios::binary);
      ofs.write(reinterpret_cast<const char *>(bmp_bytes.data() + 14),
                static_cast<std::streamsize>(bmp_bytes.size() - 14));
    }

    std::string bm_text;
    require_true(parser.Parse(bm_dib_path, "dib", &bm_text), "Parse BM .dib");
    require_true(bm_text.find("DIB") != std::string::npos || bm_text.find("2026") != std::string::npos,
                 "BM .dib OCR content");

    std::string raw_text;
    require_true(parser.Parse(raw_dib_path, "dib", &raw_text), "Parse headerless .dib");
    require_true(raw_text.find("DIB") != std::string::npos || raw_text.find("2026") != std::string::npos,
                 "Headerless .dib OCR content");

    ExtractedDocument buf_doc;
    ParseContext buf_ctx;
    buf_ctx.file_path = "archive.zip#sample_headerless.dib";
    buf_ctx.ext = "dib";
    require_true(parser.ParseBuffer(reinterpret_cast<const char *>(bmp_bytes.data() + 14), bmp_bytes.size() - 14,
                                    buf_ctx, &buf_doc),
                 "ParseBuffer headerless .dib");
    require_true(
        buf_doc.utf8_text.find("DIB") != std::string::npos || buf_doc.utf8_text.find("2026") != std::string::npos,
        "ParseBuffer headerless .dib OCR content");
    std::cout << "  DIB (BM + headerless BITMAPINFOHEADER, file + buffer) check: PASS\n";
  }

  // Test animated multi-frame GIF89a with cross-frame deduplication
  {
    auto encode_lzw_frame_pixels = [](const cv::Mat &gray) -> std::vector<uint8_t> {
      std::vector<uint8_t> bits_bytes;
      uint32_t acc = 0;
      int acc_bits = 0;
      auto push_code = [&](uint32_t code) {
        acc |= (code << acc_bits);
        acc_bits += 3;
        while (acc_bits >= 8) {
          bits_bytes.push_back(static_cast<uint8_t>(acc & 0xFF));
          acc >>= 8;
          acc_bits -= 8;
        }
      };
      const size_t total = static_cast<size_t>(gray.rows) * static_cast<size_t>(gray.cols);
      push_code(4);
      size_t pair_cnt = 0;
      for (size_t idx = 0; idx < total; ++idx) {
        const uint8_t px = gray.data[idx] < 128 ? 1 : 0;
        push_code(px);
        ++pair_cnt;
        if (pair_cnt == 2 && idx + 1 < total) {
          push_code(4);
          pair_cnt = 0;
        }
      }
      push_code(5);
      if (acc_bits > 0) {
        bits_bytes.push_back(static_cast<uint8_t>(acc & 0xFF));
      }
      return bits_bytes;
    };

    auto make_animated_gif = [&](const std::vector<cv::Mat> &grays) -> std::vector<uint8_t> {
      std::vector<uint8_t> out;
      const uint16_t w = static_cast<uint16_t>(grays[0].cols);
      const uint16_t h = static_cast<uint16_t>(grays[0].rows);
      auto push_u16 = [&](uint16_t v) {
        out.push_back(static_cast<uint8_t>(v & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
      };
      const char *hdr = "GIF89a";
      out.insert(out.end(), hdr, hdr + 6);
      push_u16(w);
      push_u16(h);
      out.push_back(0x91);
      out.push_back(0x00);
      out.push_back(0x00);
      const uint8_t gct[12] = {255, 255, 255, 0, 0, 0, 255, 255, 255, 255, 255, 255};
      out.insert(out.end(), gct, gct + 12);
      const uint8_t netscape[] = {0x21, 0xFF, 0x0B, 'N', 'E',  'T',  'S',  'C',  'A', 'P',
                                  'E',  '2',  '.',  '0', 0x03, 0x01, 0x00, 0x00, 0x00};
      out.insert(out.end(), netscape, netscape + sizeof(netscape));
      for (const auto &g : grays) {
        const uint8_t gce[] = {0x21, 0xF9, 0x04, 0x04, 0x14, 0x00, 0x00, 0x00};
        out.insert(out.end(), gce, gce + sizeof(gce));
        out.push_back(0x2C);
        push_u16(0);
        push_u16(0);
        push_u16(w);
        push_u16(h);
        out.push_back(0x00);
        out.push_back(0x02);
        const auto lzw = encode_lzw_frame_pixels(g);
        for (size_t off = 0; off < lzw.size(); off += 255) {
          const uint8_t chunk = static_cast<uint8_t>(std::min<size_t>(255, lzw.size() - off));
          out.push_back(chunk);
          out.insert(out.end(), lzw.begin() + static_cast<ptrdiff_t>(off),
                     lzw.begin() + static_cast<ptrdiff_t>(off + chunk));
        }
        out.push_back(0x00);
      }
      out.push_back(0x3B);
      return out;
    };

    cv::Mat f0(180, 420, CV_8UC1, cv::Scalar(255));
    cv::putText(f0, "HELLO 2025", cv::Point(30, 65), cv::FONT_HERSHEY_SIMPLEX, 1.3, cv::Scalar(0), 3, cv::LINE_AA);
    cv::Mat f1 = f0.clone();
    cv::Mat f2 = f0.clone();
    cv::putText(f2, "FRAME TWO", cv::Point(30, 140), cv::FONT_HERSHEY_SIMPLEX, 1.3, cv::Scalar(0), 3, cv::LINE_AA);
    const auto gif_bytes = make_animated_gif({f0, f1, f2});

    std::string gif_path = (std::filesystem::path(syn.dir) / "animated.gif").string();
    {
      std::ofstream ofs(gif_path, std::ios::binary);
      ofs.write(reinterpret_cast<const char *>(gif_bytes.data()), static_cast<std::streamsize>(gif_bytes.size()));
    }
    std::string gif_text;
    if (!parser.Parse(gif_path, "gif", &gif_text)) {
      throw std::runtime_error("Animated GIF Parse failed");
    }
    const size_t first_hello = gif_text.find("HELLO 2025");
    if (first_hello == std::string::npos || gif_text.find("HELLO 2025", first_hello + 1) != std::string::npos ||
        gif_text.find("FRAME TWO") == std::string::npos) {
      throw std::runtime_error("Animated GIF dedup/content check failed: " + gif_text);
    }
    std::cout << "  Animated GIF89a keyframe & deduplication check: PASS\n";
  }

  // Test FITS (.fit) and Alias PIX (.pix) file + buffer parsing
  {
    cv::Mat canvas(180, 520, CV_8UC3, cv::Scalar(255, 255, 255));
    cv::putText(canvas, "FITS PIX TEST 2026", cv::Point(30, 110), cv::FONT_HERSHEY_SIMPLEX, 1.1, cv::Scalar(0, 0, 0), 2,
                cv::LINE_AA);

    // 1. FITS (BITPIX=8, NAXIS=3, flipped bottom-up)
    cv::Mat flipped;
    cv::flip(canvas, flipped, 0);
    const size_t plane_sz = static_cast<size_t>(flipped.rows) * static_cast<size_t>(flipped.cols);
    std::vector<uint8_t> fits_bytes(2880 + plane_sz * 3, ' ');
    auto set_card = [&](size_t idx, const std::string &text) {
      std::memcpy(fits_bytes.data() + idx * 80, text.data(), (std::min)(size_t{80}, text.size()));
    };
    set_card(0, "SIMPLE  =                    T");
    set_card(1, "BITPIX  =                    8");
    set_card(2, "NAXIS   =                    3");
    set_card(3, "NAXIS1  =                  520");
    set_card(4, "NAXIS2  =                  180");
    set_card(5, "NAXIS3  =                    3");
    set_card(6, "END");
    std::vector<cv::Mat> ch;
    cv::split(flipped, ch);  // B, G, R
    std::memcpy(fits_bytes.data() + 2880 + 0 * plane_sz, ch[2].data, plane_sz);
    std::memcpy(fits_bytes.data() + 2880 + 1 * plane_sz, ch[1].data, plane_sz);
    std::memcpy(fits_bytes.data() + 2880 + 2 * plane_sz, ch[0].data, plane_sz);

    std::string fit_path = (std::filesystem::path(syn.dir) / "sample.fit").string();
    {
      std::ofstream ofs(fit_path, std::ios::binary);
      ofs.write(reinterpret_cast<const char *>(fits_bytes.data()), static_cast<std::streamsize>(fits_bytes.size()));
    }
    std::string fit_text;
    if (!parser.Parse(fit_path, "fit", &fit_text) || fit_text.find("FITS") == std::string::npos) {
      throw std::runtime_error("FITS file Parse check failed: " + fit_text);
    }
    ExtractedDocument fit_buf_doc;
    ParseContext fit_ctx;
    fit_ctx.file_path = "archive.zip#sample.fit";
    fit_ctx.ext = "fit";
    if (!parser.ParseBuffer(reinterpret_cast<const char *>(fits_bytes.data()), fits_bytes.size(), fit_ctx,
                            &fit_buf_doc) ||
        fit_buf_doc.utf8_text.find("FITS") == std::string::npos) {
      throw std::runtime_error("FITS ParseBuffer check failed: " + fit_buf_doc.utf8_text);
    }

    // 2. Alias PIX (24bpp RLE BGR)
    std::vector<uint8_t> pix_bytes;
    auto push_u16_be = [&](uint16_t v) {
      pix_bytes.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
      pix_bytes.push_back(static_cast<uint8_t>(v & 0xFFU));
    };
    push_u16_be(static_cast<uint16_t>(canvas.cols));
    push_u16_be(static_cast<uint16_t>(canvas.rows));
    push_u16_be(0);
    push_u16_be(0);
    push_u16_be(24);
    const cv::Vec3b *px = canvas.ptr<cv::Vec3b>(0);
    const size_t total = static_cast<size_t>(canvas.rows) * static_cast<size_t>(canvas.cols);
    size_t idx = 0;
    while (idx < total) {
      uint8_t run = 1;
      while (run < 255 && idx + run < total && px[idx + run] == px[idx]) {
        ++run;
      }
      pix_bytes.push_back(run);
      pix_bytes.push_back(px[idx][0]);
      pix_bytes.push_back(px[idx][1]);
      pix_bytes.push_back(px[idx][2]);
      idx += run;
    }

    std::string pix_path = (std::filesystem::path(syn.dir) / "sample.pix").string();
    {
      std::ofstream ofs(pix_path, std::ios::binary);
      ofs.write(reinterpret_cast<const char *>(pix_bytes.data()), static_cast<std::streamsize>(pix_bytes.size()));
    }
    std::string pix_text;
    if (!parser.Parse(pix_path, "pix", &pix_text) || pix_text.find("PIX") == std::string::npos) {
      throw std::runtime_error("Alias PIX file Parse check failed: " + pix_text);
    }
    ExtractedDocument pix_buf_doc;
    ParseContext pix_ctx;
    pix_ctx.file_path = "archive.zip#sample.pix";
    pix_ctx.ext = "pix";
    if (!parser.ParseBuffer(reinterpret_cast<const char *>(pix_bytes.data()), pix_bytes.size(), pix_ctx,
                            &pix_buf_doc) ||
        pix_buf_doc.utf8_text.find("PIX") == std::string::npos) {
      throw std::runtime_error("Alias PIX ParseBuffer check failed: " + pix_buf_doc.utf8_text);
    }
    std::cout << "  FITS (.fit) & Alias PIX (.pix) file + buffer check: PASS\n";
  }

  // Test OCR Engine Lazy Loading and Idle Unload / Reload
  {
    std::cout << "  Testing OCR Lazy Loading & Idle Eviction...\n";
    L3ImageParser lazy_parser(OcrMode::kNormal, snowrevery::test::FindModelsDir());
    assert(!lazy_parser.is_ocr_loaded());
    std::cout << "    • Lazy state before parse: is_ocr_loaded = false (0 MB overhead)\n";

    std::string sample_img = img_dataset + "/doc_standard_013.png";
    if (std::filesystem::exists(sample_img)) {
      std::string out_text;
      lazy_parser.Parse(sample_img, "png", &out_text);
      assert(lazy_parser.is_ocr_loaded());
      std::cout << "    • After first image task: is_ocr_loaded = true (dynamically loaded)\n";

      // Test idle unload
      lazy_parser.CheckIdleUnload(0.0);
      assert(!lazy_parser.is_ocr_loaded());
      std::cout << "    • After CheckIdleUnload(0.0): is_ocr_loaded = false (RAM reclaimed)\n";

      // Test seamless reload on subsequent task
      lazy_parser.Parse(sample_img, "png", &out_text);
      assert(lazy_parser.is_ocr_loaded());
      std::cout << "    • After subsequent image task: is_ocr_loaded = true (transparently reloaded)\n";
    }
  }

  std::cout << ">>> Test 3 (L3 Image Parser): SUCCESS!\n";
}

void TestStorageFts5ImageSearch() {
  std::cout << "\n======================================================\n";
  std::cout << "[Test 4/4] End-to-End Image OCR + FTS5 Full-Text Search\n";
  std::cout << "======================================================\n";

  std::string test_db = (std::filesystem::temp_directory_path() /
                         ("test_image_ocr_fts_" + std::to_string(snowrevery::test::GetProcessIdCompat()) + "_" +
                          std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) + ".db"))
                            .string();
  std::filesystem::remove(test_db);

  const std::string dict_dir = snowrevery::test::FindDictDir();
  snowrevery::storage::StorageEngine storage;
  bool open_ok = storage.Open(test_db, "test_password", dict_dir);
  if (!open_ok) {
    throw std::runtime_error("Failed to open StorageEngine: " + storage.GetLastError());
  }
  std::cout << "  StorageEngine opened encrypted DB with FTS5 jieba tokenizer.\n";

  L3ImageParser parser(OcrMode::kNormal, snowrevery::test::FindModelsDir());

  std::string img_dataset = snowrevery::test::FindTestDatasetDir() + "/img";
  std::vector<std::pair<std::string, std::string>> test_docs = {{img_dataset + "/doc_standard_013.png", "png"},
                                                                {img_dataset + "/receipt_angled_093.png", "png"},
                                                                {img_dataset + "/vector_badge_181.svg", "svg"}};

  // If local dataset does not exist, synthesize test SVG so the test is self-contained
  bool has_any_dataset = false;
  for (const auto &[p, _] : test_docs) {
    if (std::filesystem::exists(p)) {
      has_any_dataset = true;
      break;
    }
  }
  if (!has_any_dataset) {
    std::string mock_svg = (std::filesystem::temp_directory_path() / "test_ocr_mock.svg").string();
    std::ofstream ofs(mock_svg);
    ofs << "<svg><text>统一社会信用代码 财务报销审批单</text></svg>";
    ofs.close();
    test_docs.push_back({mock_svg, "svg"});
  }

  int64_t doc_id = 1000;
  for (const auto &[path, ext] : test_docs) {
    if (!std::filesystem::exists(path)) continue;
    std::string extracted;
    bool ok = parser.Parse(path, ext, &extracted);
    if (!ok) {
      throw std::runtime_error("Failed to parse " + path);
    }

    int64_t cur_id = ++doc_id;
    std::string filename = std::filesystem::path(path).filename().string();
    uint64_t file_size = std::filesystem::file_size(path);
    int64_t mtime = 1700000000;

    bool idx_ok = storage.IndexDocument(cur_id, path, filename, ext, file_size, mtime, 3, extracted);
    if (!idx_ok) {
      throw std::runtime_error("Failed to index " + filename + ": " + storage.GetLastError());
    }
    std::cout << "  Indexed OCR text for: " << filename << " (" << extracted.size() << " chars)\n";
  }

  // Test full text search
  auto res1 = storage.Search("统一社会信用代码", 10);
  std::cout << "  Search '统一社会信用代码': found " << res1.size() << " match(es)\n";
  if (res1.empty()) {
    throw std::runtime_error("Expected match for '统一社会信用代码'");
  }

  auto res2 = storage.Search("财务报销", 10);
  std::cout << "  Search '财务报销': found " << res2.size() << " match(es)\n";
  if (res2.empty()) {
    throw std::runtime_error("Expected match for '财务报销'");
  }

  storage.Close();
  std::filesystem::remove(test_db);
  std::cout << ">>> Test 4 (FTS5 Image Search): SUCCESS!\n";
}

int main() {
  try {
    std::string log_file = (std::filesystem::temp_directory_path() / "test_image_ocr.log").string();
    snowrevery::common::Logger::Init(log_file, size_t{10} * 1024 * 1024, 1, false);

    TestImageFilter();
    TestPPOCRv6Engine();
    TestL3ImageParser();
    TestStorageFts5ImageSearch();

    std::cout << "\n======================================================\n";
    std::cout << "  ALL 4 OCR INTEGRATION TESTS PASSED SUCCESSFULLY!    \n";
    std::cout << "======================================================\n";
    return 0;
  } catch (const std::exception &ex) {
    std::cerr << "[-] Test failed: " << ex.what() << "\n";
    return 1;
  }
}
