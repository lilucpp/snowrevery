// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGroupBox>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QMouseEvent>
#include <QSpinBox>
#include <QStatusBar>
#include <QTableWidget>
#include <QThreadPool>
#include <QTreeWidget>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "common/format_categories.h"
#include "common/resource_profile.h"
#include "gui/content_preview_dialog.h"
#include "gui/hover_preview_popup.h"
#include "gui/i18n.h"
#include "gui/index_progress_dialog.h"
#include "gui/main_window.h"
#include "gui/parse_issues_dialog.h"
#include "gui/result_view.h"
#include "gui/search_bar.h"
#include "gui/title_bar.h"
#include "gui/settings/extensions_tab.h"
#include "gui/settings/general_tab.h"
#include "gui/settings/performance_tab.h"
#include "gui/settings_dialog.h"
#include "service/async_write_queue.h"
#include "service/index_config.h"
#include "service/index_pipeline.h"
#include "service/worker_guard.h"
#include "storage/storage_engine.h"
#include "tests/test_helper.h"

#define CHECK(expr)                                                                               \
  do {                                                                                            \
    if (!(expr)) {                                                                                \
      std::cerr << "[-] CHECK FAILED: " #expr " at " << __FILE__ << ":" << __LINE__ << std::endl; \
      std::abort();                                                                               \
    }                                                                                             \
  } while (0)

namespace {

void WriteFile(const std::string &path, const std::string &content) {
  QFile f(QString::fromUtf8(path.data(), static_cast<int>(path.size())));
  if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    f.write(content.data(), static_cast<qint64>(content.size()));
  }
}

}  // namespace

int main(int argc, char *argv[]) {
  // Run Qt in headless offscreen mode
  qputenv("QT_QPA_PLATFORM", QByteArray("offscreen"));

  QApplication app(argc, argv);
  app.setApplicationName("Snowrevery-SmokeTest");

  std::cout << "========================================================\n";
  std::cout << "   Snowrevery Qt5 GUI 桌面交互前端全套组件集成验证 (Phase 4)\n";
  std::cout << "   SearchBar + SettingsDialog + HoverPopup + Preview + MainWindow\n";
  std::cout << "========================================================\n\n";

  const std::string test_dir = snowrevery::test::GetTestTempPath("snowrevery_gui_test").string();
  const std::string test_db = snowrevery::test::GetTestTempPath("snowrevery_gui_test.db").string();
  const std::string passphrase = "Snowrevery_Phase4_Passphrase_2026!";
  const std::string dict_dir = snowrevery::test::FindDictDir();

  std::error_code init_ec;
  std::filesystem::remove_all(test_dir, init_ec);
  std::filesystem::create_directories(test_dir);
  std::remove(test_db.c_str());
  std::remove((test_db + "-wal").c_str());
  std::remove((test_db + "-shm").c_str());

  // -------------------------------------------------------------
  // Test 1: SearchBar component signal & state verification
  // -------------------------------------------------------------
  std::cout << "[Step 1] 测试 SearchBar 搜索栏组件交互与信号触发...\n";
  {
    snowrevery::gui::SearchBar bar;
    QString captured_query;
    int captured_mode = -1;
    QString captured_scope;
    bool settings_clicked = false;

    QObject::connect(&bar, &snowrevery::gui::SearchBar::SearchTriggered,
                     [&](const QString &q, int m, const QString &s) {
                       captured_query = q;
                       captured_mode = m;
                       captured_scope = s;
                     });
    QObject::connect(&bar, &snowrevery::gui::SearchBar::SettingsRequested, [&]() { settings_clicked = true; });

    // Simulate user typing query
    bar.SetQuery("人工智能");
    CHECK(bar.query() == "人工智能");
    CHECK(captured_query == "人工智能");
    CHECK(captured_mode == snowrevery::gui::kModeFulltext);

    // Switch mode to filename
    bar.SetMode(snowrevery::gui::kModeFilename);
    CHECK(bar.mode() == snowrevery::gui::kModeFilename);
    CHECK(captured_mode == snowrevery::gui::kModeFilename);

    // Set path scope
    bar.SetPathScope("/home/user/docs");
    CHECK(bar.path_scope() == "/home/user/docs");

    std::cout << "  -> 检索词/模式/路径过滤联动信号测试通过!\n";
  }

  // -------------------------------------------------------------
  // Test 2: SettingsDialog configuration update verification
  // -------------------------------------------------------------
  std::cout << "\n[Step 2] 测试 SettingsDialog 设置中心组件与配置持久化...\n";
  {
    auto config = std::make_shared<snowrevery::service::IndexConfig>();
    size_t default_pats_count = config->GetExcludedPatterns().size();
    config->AddIndexedDirectory(test_dir);
    config->AddExcludedPattern(".custom_cache_dir");

    snowrevery::gui::SettingsDialog dlg(config);

    // Verify initial values
    CHECK(config->GetIndexedDirectories().size() == 1);
    CHECK(config->GetExcludedPatterns().size() == default_pats_count + 1);

    // Add custom extensions
    config->AddSupportedExtension("md");
    config->AddSupportedExtension("rs");
    config->set_max_file_size(32 * 1024 * 1024);

    CHECK(config->ShouldIndex("/tmp/test.rs", "rs", 100));
    CHECK(config->max_file_size() == 32 * 1024 * 1024);

    // Verify ExtensionsTab two independent embedded toggles round-trip cleanly
    snowrevery::gui::ExtensionsTab ext_tab;
    ext_tab.PopulateFromConfig(*config);
    auto checks = ext_tab.findChildren<QCheckBox *>();
    CHECK(checks.size() == 2);
    CHECK(checks[0]->isChecked());
    CHECK(!checks[1]->isChecked());
    checks[0]->setChecked(false);
    checks[1]->setChecked(true);
    ext_tab.ApplyToConfig(config.get());
    CHECK(!config->enable_embedded_files());
    CHECK(config->enable_embedded_image_ocr());
    ext_tab.PopulateFromConfig(*config);
    CHECK(!checks[0]->isChecked());
    CHECK(checks[1]->isChecked());

    std::cout << "  -> 索引目录/排除模式/扩展名扩展配置应用通过!\n";
  }

  // -------------------------------------------------------------
  // Test 2.5: Bilingual UI and Language Switching in Settings
  // -------------------------------------------------------------
  std::cout << "\n[Step 2.5] 测试中英双语国际化 (i18n) 与设置中心语言切换...\n";
  {
    auto config = std::make_shared<snowrevery::service::IndexConfig>();
    CHECK(config->ui_language() == "zh");
    snowrevery::gui::I18n::Instance().SetLanguage("zh");
    CHECK(snowrevery::gui::Tr("app_title") == "Snowrevery | 让电脑没有难搜的文件");
    CHECK(snowrevery::gui::Tr("btn_preview") == "◨ 预览");
    CHECK(snowrevery::gui::Tr("th_filename") == "文件名称");

    // Switch to English
    snowrevery::gui::I18n::Instance().SetLanguage("en");
    CHECK(snowrevery::gui::Tr("app_title") == "Snowrevery | Make Every File Searchable");
    CHECK(snowrevery::gui::Tr("btn_preview") == "◨ Preview");
    CHECK(snowrevery::gui::Tr("th_filename") == "File Name");

    // Verify format categories & format descriptions in English
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(0, "default") == "Microsoft Office OOXML Formats");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(3, "default") == "Kingsoft WPS Office Formats");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(4, "default") == "Yozo Office Formats");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(5, "default") == "Uniform Office Format (UOF)");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(7, "default") == "Comma-Separated Values (CSV)");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(9, "default") == "Open Fixed-layout Document (OFD)");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(13, "default") == "Web Pages & Stylesheets");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(18, "default") ==
          "XML Paper Specification (XPS / OpenXPS)");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(19, "default") == "Founder Apabi CEBX Documents");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(20, "default") ==
          "Package & Library Archives (Java / Unix AR)");
    for (size_t i = 0; i < snowrevery::common::GetPresetCategories().size(); ++i) {
      CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(i, "") != QString("cat_name_%1").arg(i));
      CHECK(snowrevery::gui::I18n::Instance().GetCategoryDesc(i, "") != QString("cat_desc_%1").arg(i));
    }
    for (const auto &cat : snowrevery::common::GetPresetCategories()) {
      for (const auto &fmt : cat.formats) {
        const QString desc = snowrevery::gui::I18n::Instance().GetFormatDesc(fmt.ext, "");
        CHECK(!desc.isEmpty());
      }
    }
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("docx", "default") == "Word 2007+ Document");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("docm", "default") == "Word Macro-Enabled Document");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("wpt", "default") == "WPS Office Writer Template");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("ott", "default") == "OpenDocument Text Template");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("eid", "default") == "Yozo Office Writer Document");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("eis", "default") == "Yozo Office Spreadsheets Workbook");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("eip", "default") == "Yozo Office Presentation");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("uof", "default") ==
          "Uniform Office Format Unified Document");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("uot", "default") == "Uniform Office Format Text Document");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("uos", "default") == "Uniform Office Format Spreadsheet");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("uop", "default") == "Uniform Office Format Presentation");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("ofd", "default") ==
          "Open Fixed-layout Document (GB/T 33190)");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("xps", "default") ==
          "Microsoft XML Paper Specification Document");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("oxps", "default") ==
          "OpenXPS Fixed-layout Document (ECMA-388)");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("cebx", "default") ==
          "Founder Apabi CEBX Fixed-layout Document");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("tbz", "default") == "Bzip2 Compressed TAR Archive (.tbz)");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("jar", "default") == "Java Archive Package (JAR)");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("ar", "default") == "Unix AR Archive (.ar)");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("wps", "default") == "WPS Office Writer Document");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("pdf", "default") == "Adobe PDF Portable Document");
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("cpp", "default") == "C++ Source Code");

    // Verify config persistence for language
    config->set_ui_language("en");
    CHECK(config->ui_language() == "en");

    // Test SettingsDialog rendering in English on Tab 0 (General & Scope) and Tab 1 (File Formats)
    {
      snowrevery::gui::SettingsDialog dlg_en(config);
      dlg_en.resize(860, 600);
      dlg_en.show();
      dlg_en.SetCurrentTab(0);
      app.processEvents();
      dlg_en.grab().save(
          QString::fromStdString(snowrevery::test::GetTestTempPath("snowrevery_settings_tab0_en.png").string()));
      dlg_en.SetCurrentTab(1);
      app.processEvents();
      QPixmap pix = dlg_en.grab();
      bool ok = pix.save(
          QString::fromStdString(snowrevery::test::GetTestTempPath("snowrevery_settings_dlg_en.png").string()));
      std::cout << "  -> dlg_en save ok: " << ok << ", isNull: " << pix.isNull() << ", size: " << pix.width() << "x"
                << pix.height() << "\n";
    }

    // Verify Tab 2 (Performance & Logs) Combobox and worker restart hint rendering
    {
      snowrevery::gui::SettingsDialog dlg_perf(config);
      dlg_perf.resize(860, 600);
      dlg_perf.show();
      dlg_perf.SetCurrentTab(2);
      app.processEvents();
      auto *hint_en = dlg_perf.findChild<QLabel *>("label_workers_hint");
      CHECK(hint_en != nullptr && hint_en->text().isEmpty());
      dlg_perf.grab().save(QString::fromStdString(snowrevery::test::GetTestTempPath("tab5_combo_fixed.png").string()));
    }

    std::string test_cfg_file = snowrevery::test::GetTestTempPath("snowrevery_i18n_test_config.json").string();
    CHECK(config->SaveToFile(test_cfg_file));

    auto loaded_cfg = std::make_shared<snowrevery::service::IndexConfig>();
    CHECK(loaded_cfg->LoadFromFile(test_cfg_file));
    CHECK(loaded_cfg->ui_language() == "en");
    std::remove(test_cfg_file.c_str());

    // Switch back to Chinese
    snowrevery::gui::I18n::Instance().SetLanguage("zh");
    config->set_ui_language("zh");
    CHECK(snowrevery::gui::Tr("hint_workers_restart").isEmpty());
    CHECK(!snowrevery::gui::Tr("guide_tips_title").contains(QString::fromUtf8("\xF0\x9F\x92\xA1")));
    CHECK(snowrevery::gui::Tr("guide_tips_title").contains("★"));
    CHECK(snowrevery::gui::Tr("guide_tips_html").contains("NEAR("));
    CHECK(snowrevery::gui::Tr("guide_tips_html").contains("file_name:"));
    CHECK(snowrevery::gui::Tr("guide_tips_html").contains("body:"));
    CHECK(snowrevery::gui::Tr("app_title") == "Snowrevery | 让电脑没有难搜的文件");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(0, "default") == "Microsoft Office 新版格式 (OOXML)");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(3, "default") == "金山办公格式 (WPS Office)");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(4, "default") == "永中办公格式 (Yozo Office)");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(5, "default") == "中文办公文档标准 (UOF)");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(7, "default") == "逗号分隔值表格 (CSV)");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(9, "default") == "开放版式文档 (OFD)");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(13, "default") == "网页与样式表");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(18, "default") == "固定版式文档 (XPS / OpenXPS)");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(19, "default") == "方正版式文档 (CEBX)");
    CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(20, "default") == "开发与软件包归档 (Java / Unix AR)");
    for (size_t i = 0; i < snowrevery::common::GetPresetCategories().size(); ++i) {
      CHECK(snowrevery::gui::I18n::Instance().GetCategoryName(i, "") != QString("cat_name_%1").arg(i));
      CHECK(snowrevery::gui::I18n::Instance().GetCategoryDesc(i, "") != QString("cat_desc_%1").arg(i));
    }
    CHECK(snowrevery::gui::I18n::Instance().GetFormatDesc("docx", "Word 2007+ 文本文档") == "Word 2007+ 文本文档");

    // Test SettingsDialog rendering in Chinese on Tab 0 and Tab 1
    {
      snowrevery::gui::SettingsDialog dlg_zh(config);
      dlg_zh.resize(860, 600);
      dlg_zh.show();
      dlg_zh.SetCurrentTab(0);
      app.processEvents();
      dlg_zh.grab().save(
          QString::fromStdString(snowrevery::test::GetTestTempPath("snowrevery_settings_tab0_zh.png").string()));
      dlg_zh.SetCurrentTab(1);
      app.processEvents();
      QPixmap pix = dlg_zh.grab();
      pix.save(QString::fromStdString(snowrevery::test::GetTestTempPath("snowrevery_settings_dlg_zh.png").string()));
    }

    // Verify consolidated GeneralTab populates and applies directories, patterns, and thumbnail filter
    {
      auto gen_cfg = std::make_shared<snowrevery::service::IndexConfig>();
      gen_cfg->AddIndexedDirectory(test_dir);
      gen_cfg->AddExcludedPattern(".tmp_ignore");
      gen_cfg->set_filter_cache_thumbnails(false);

      snowrevery::gui::GeneralTab gen_tab;
      gen_tab.PopulateFromConfig(*gen_cfg);
      auto lists = gen_tab.findChildren<QListWidget *>();
      auto checks = gen_tab.findChildren<QCheckBox *>();
      CHECK(lists.size() == 2);
      CHECK(lists[0]->count() == 1);
      CHECK(lists[1]->count() == static_cast<int>(gen_cfg->GetExcludedPatterns().size()));
      CHECK(checks.size() == 1);
      CHECK(!checks[0]->isChecked());

      checks[0]->setChecked(true);
      auto apply_cfg = std::make_shared<snowrevery::service::IndexConfig>();
      gen_tab.ApplyToConfig(apply_cfg.get());
      CHECK(apply_cfg->GetIndexedDirectories().size() == 1);
      CHECK(apply_cfg->filter_cache_thumbnails());
    }

    std::cout << "  -> 中英双语即时翻译、文件格式说明、配置持久化与切换验证完全通过!\n";
  }

  // -------------------------------------------------------------
  // Test 3: HoverPreviewPopup floating card verification
  // -------------------------------------------------------------
  std::cout << "\n[Step 3] 测试 HoverPreviewPopup 悬浮摘要卡片渲染...\n";
  {
    snowrevery::gui::HoverPreviewPopup popup;
    popup.ShowSnippet(QPoint(100, 100), "深度学习笔记.md", QString::fromStdString(test_dir + "/深度学习笔记.md"),
                      "这里是正文摘要: <mark>深度学习</mark> 是机器学习的核心分支...", 1024, 1700000000, 0.95);

    CHECK(popup.isVisible());
    popup.HidePopup();
    CHECK(!popup.isVisible());

    std::cout << "  -> 悬浮窗快速显示与自动隐藏逻辑正常!\n";
  }

  // -------------------------------------------------------------
  // Test 4: Pipeline Data Preparation (Storage + Worker + Watcher)
  // -------------------------------------------------------------
  std::cout << "\n[Step 4] 准备后端流水线与测试数据集...\n";
  auto storage = std::make_shared<snowrevery::storage::StorageEngine>();
  bool ok = storage->Open(test_db, passphrase, dict_dir);
  CHECK(ok);

  auto worker_guard = std::make_shared<snowrevery::service::WorkerGuard>();
  std::string worker_bin = snowrevery::test::FindWorkerBin();
  bool worker_ok = worker_guard->Init(worker_bin, 2, 8000);
  CHECK(worker_ok);

  auto config = std::make_shared<snowrevery::service::IndexConfig>();
  config->AddIndexedDirectory(test_dir);
  config->AddSupportedExtension("txt");
  config->AddSupportedExtension("md");
  config->AddSupportedExtension("doc");

  auto pipeline = std::make_shared<snowrevery::service::IndexPipeline>(config, worker_guard, storage);
  bool pipe_ok = pipeline->Init();
  CHECK(pipe_ok);

  // Write sample documents
  std::string doc1 = test_dir + "/chinese_ai.txt";
  WriteFile(doc1,
            "人工智能与深度学习正在深刻变革桌面检索与全文本地知识库检索系统。\n"
            "Snowrevery 采用 SQLite3MC 加密与 FTS5 结巴分词底座，保障高性能与隐私安全。");

  std::string doc2 = test_dir + "/rust_system.md";
  WriteFile(doc2,
            "Rust 拥有内存安全与无畏并发的特性，常用于构建底层系统与沙箱进程。\n"
            "Snowrevery 沙箱使用 C++17 与 POSIX SHM 共享内存进行高速数据交换。");

  std::string doc3 = test_dir + "/sample_specification_016.doc";
  WriteFile(doc3,
            "这是一份关于技术规格说明与办公文档标准规范的测试正文，包含关键字检索与全文字段匹配验证。\n"
            "在右侧预览卡片中检验微软 Word 的蓝色 W 徽章图标是否完整且不被裁切。");

  pipeline->AddAndScanDirectory(test_dir, true);
  pipeline->StartLiveWatch();

  // Wait for indexing to complete
  for (int i = 0; i < 100; ++i) {
    if (pipeline->IndexedFileCount() >= 3) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  pipeline->FlushWriteQueue();
  CHECK(pipeline->IndexedFileCount() >= 2);
  std::cout << "  -> 数据集已完成实时解析与倒排索引构建, 索引文件数: " << pipeline->IndexedFileCount() << "\n";

  // -------------------------------------------------------------
  // Test 5: ContentPreviewDialog with decompressed text & keywords
  // -------------------------------------------------------------
  std::cout << "\n[Step 5] 测试 ContentPreviewDialog 解密预览与关键词高亮定位...\n";
  {
    int64_t doc_id = snowrevery::service::IndexPipeline::GenerateDocId(doc1);
    std::vector<std::string> kws = {"人工智能", "Snowrevery"};

    snowrevery::gui::ContentPreviewDialog preview_dlg(doc_id, "chinese_ai.txt", QString::fromStdString(doc1), kws,
                                                      pipeline->search_coordinator());

    // Verify document loaded and displayed
    CHECK(preview_dlg.windowTitle().contains("chinese_ai.txt"));
    std::cout << "  -> 关键词高亮对话框初始化与全文渲染成功!\n";
  }

  // -------------------------------------------------------------
  // Test 6: MainWindow Integration with live pipeline
  // -------------------------------------------------------------
  std::cout << "\n[Step 6] 测试 MainWindow 主窗口全文检索与列表呈现联动...\n";
  {
    snowrevery::gui::MainWindow main_win(pipeline);
    main_win.show();

    // Trigger full-text search: "人工智能"
    pipeline->FlushWriteQueue();
    std::vector<snowrevery::service::SearchResultItem> results_ai;
    for (int retry = 0; retry < 50; ++retry) {
      results_ai = pipeline->SearchFulltext("人工智能", 10, 0);
      if (!results_ai.empty()) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK(!results_ai.empty());
    CHECK(results_ai[0].file_name == "chinese_ai.txt");
    std::cout << "  -> 全文检索命中: " << results_ai[0].file_name << ", 摘要: " << results_ai[0].snippet << "\n";

    // Trigger filename search: "rust"
    auto results_rust = pipeline->SearchFilename("rust", 10);
    CHECK(!results_rust.empty());
    CHECK(results_rust[0].file_name == "rust_system.md");
    std::cout << "  -> 文件名秒搜命中: " << results_rust[0].file_name << "\n";

    // Path scoped search test
    auto results_scoped = pipeline->SearchFulltext("深度学习", 10, 0, test_dir);
    CHECK(!results_scoped.empty());
    std::cout << "  -> 路径范围限定检索有效, 命中条数: " << results_scoped.size() << "\n";

    main_win.resize(1180, 680);
    app.processEvents();

    QPixmap pix_unselected = main_win.grab();
    const QString unselected_path = QDir::tempPath() + "/snowrevery_unselected_preview_ui.png";
    pix_unselected.save(unselected_path);
    std::cout << "  -> 未选中/初始预览界面截屏已成功保存: " << unselected_path.toStdString() << "\n";

    // Test Master-Detail live preview panel integration
    auto *sbar = main_win.findChild<snowrevery::gui::SearchBar *>();
    if (sbar) {
      sbar->SetQuery("规格说明");
    }
    app.processEvents();

    QPixmap pix = main_win.grab();
    const QString snapshot_path = QDir::tempPath() + "/snowrevery_master_detail_ui.png";
    pix.save(snapshot_path);
    std::cout << "  -> Master-Detail 双栏即时预览界面截屏已成功保存: " << snapshot_path.toStdString() << "\n";

    // Regression: Ultra-long unbroken filename/path/keyword in PreviewPanel must NOT crush ResultView
    auto *rview = main_win.findChild<snowrevery::gui::ResultView *>();
    auto *ppanel = main_win.findChild<snowrevery::gui::PreviewPanel *>();
    CHECK(rview != nullptr);
    CHECK(ppanel != nullptr);
    const int initial_rview_w = rview->width();
    const QString ultra_long_name =
        "上海市市场监督管理局江苏省市场监督管理局浙江省市场监督管理局安徽省市场监督管理局"
        "关于公布2022年长三角产业计量技术创新挑战赛表彰名单的通知_42898.docx";
    const QString ultra_long_path = QString::fromStdString(test_dir) + "/gen_docs/" + ultra_long_name;
    QDir().mkpath(QFileInfo(ultra_long_path).absolutePath());
    WriteFile(ultra_long_path.toStdString(), "正文内容：超长无空格检索关键词用来检验预览工具栏标签...");
    CHECK(QFile::exists(ultra_long_path));
    CHECK(storage->IndexDocument(999999, ultra_long_path.toStdString(), ultra_long_name.toStdString(), "docx", 96,
                                 1700000100, 2, "正文内容：超长无空格检索关键词用来检验预览工具栏标签...",
                                 static_cast<int>(snowrevery::common::ParseStatus::kOk), ""));
    const std::string ultra_long_kw =
        "超长无空格检索关键词用来检验预览工具栏标签在极端窄栏下不会把左侧文件列表撑爆_"
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789";
    ppanel->LoadDocument(999999, ultra_long_name, ultra_long_path, {ultra_long_kw});
    ppanel->WaitForLoadFinished(3000);
    app.processEvents();
    app.processEvents();
    CHECK(rview->width() >= 550);
    CHECK(std::abs(rview->width() - initial_rview_w) <= 20);
    CHECK(ppanel->minimumSizeHint().width() <= 350);
    auto elided_labels = ppanel->findChildren<snowrevery::gui::ElidedLabel *>();
    CHECK(elided_labels.size() >= 3);
    for (auto *lbl : elided_labels) {
      CHECK(lbl->text().size() < lbl->full_text().size());
      CHECK(lbl->toolTip() == lbl->full_text());
    }
    std::cout << "  -> 超长无空格文件名/路径/关键词预览布局防挤压回归通过! (ResultView=" << rview->width()
              << "px, PreviewMinHint=" << ppanel->minimumSizeHint().width() << "px)\n";
  }

  // -------------------------------------------------------------
  // Test 6.5: StatusBar Index Elapsed Telemetry (Transient Banner + Persistent Indicator)
  // -------------------------------------------------------------
  std::cout << "\n[Step 6.5] 测试状态栏索引耗时瞬态横幅、检索联动防覆盖与右侧持久遥测...\n";
  {
    snowrevery::gui::MainWindow main_win(pipeline);
    main_win.show();
    app.processEvents();

    auto *sb = main_win.statusBar();
    auto labels = sb->findChildren<QLabel *>();
    CHECK(labels.size() >= 3);
    QLabel *stats_lbl = labels.front();
    QLabel *latency_lbl = labels.back();

    int finish_count = 0;
    QObject::connect(&main_win, &snowrevery::gui::MainWindow::IndexFinished,
                     [&](int, int, bool, double, bool, quint64) { ++finish_count; });

    auto pump_for = [&](int ms) {
      QElapsedTimer t;
      t.start();
      while (t.elapsed() < ms) {
        app.processEvents(QEventLoop::AllEvents, 20);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    };

    // 1. Trigger rebuild while search bar has an active query: completion banner must NOT be clobbered at 0ms
    auto *sbar = main_win.findChild<snowrevery::gui::SearchBar *>();
    CHECK(sbar != nullptr);
    sbar->SetQuery("Snowrevery");
    pump_for(250);

    CHECK(QMetaObject::invokeMethod(&main_win, "OnRebuildIndexRequested", Qt::DirectConnection));
    while (finish_count < 1) {
      app.processEvents(QEventLoop::AllEvents, 20);
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    pump_for(50);

    CHECK(stats_lbl->text().contains("索引重建完成"));
    CHECK(stats_lbl->text().contains("耗时"));
    CHECK(latency_lbl->text().contains("索引:"));
    CHECK(latency_lbl->text().contains("检索:"));
    CHECK(latency_lbl->toolTip().contains("重建索引"));

    // 2. Wait for 4s banner timer to expire (bounded poll up to 5500ms against CPU scheduling jitter)
    {
      QElapsedTimer banner_wait;
      banner_wait.start();
      while (banner_wait.elapsed() < 5500 && !stats_lbl->text().contains("在索引文件:")) {
        app.processEvents(QEventLoop::AllEvents, 20);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
      }
    }
    CHECK(stats_lbl->text().contains("在索引文件:"));
    CHECK(latency_lbl->text().contains("索引:"));
    CHECK(latency_lbl->text().contains("检索:"));

    // 3. Clear search query: right label keeps persistent rebuild duration instead of degrading to "就绪"
    sbar->SetQuery("");
    pump_for(250);
    CHECK(latency_lbl->text().contains("重建耗时:"));
    CHECK(!latency_lbl->text().contains("就绪"));

    std::cout << "  -> 重建完成瞬态横幅、4s 自动收敛与右侧索引耗时持久遥测验证通过!\n";
  }

  // -------------------------------------------------------------
  // Test 7: ResultView Sequence Number Column & Lazy AppendResults
  // -------------------------------------------------------------
  std::cout << "\n[Step 7] 测试 ResultView 序号列显示与懒加载 AppendResults 追加...\n";
  {
    snowrevery::gui::ResultView rv;
    CHECK(rv.columnCount() == 6);
    CHECK(rv.horizontalHeaderItem(0)->text() == "序号");

    std::vector<snowrevery::gui::DisplayResultItem> batch1;
    for (int i = 1; i <= 100; ++i) {
      snowrevery::gui::DisplayResultItem it;
      it.doc_id = i;
      it.file_name = QString("file_%1.txt").arg(i);
      it.file_path = QString("/path/file_%1.txt").arg(i);
      it.ext = "txt";
      it.file_size = 2048;
      it.mtime = 1700000000;
      it.score = 50.0;
      batch1.push_back(std::move(it));
    }
    rv.SetResults(batch1);
    CHECK(rv.rowCount() == 100);
    CHECK(rv.item(0, 0)->text() == "1");
    CHECK(rv.item(99, 0)->text() == "100");

    // Test Lazy Loading Append next batch (101..150)
    std::vector<snowrevery::gui::DisplayResultItem> batch2;
    for (int i = 101; i <= 150; ++i) {
      snowrevery::gui::DisplayResultItem it;
      it.doc_id = i;
      it.file_name = QString("file_%1.txt").arg(i);
      it.file_path = QString("/path/file_%1.txt").arg(i);
      it.ext = "txt";
      it.file_size = 2048;
      it.mtime = 1700000000;
      it.score = 40.0;
      batch2.push_back(std::move(it));
    }
    rv.AppendResults(batch2);
    CHECK(rv.rowCount() == 150);
    CHECK(rv.item(100, 0)->text() == "101");
    CHECK(rv.item(149, 0)->text() == "150");
    std::cout << "  -> 序号列精准对齐渲染与懒加载数据无缝追加通过 (1..100 -> 101..150)!\n";

    // Test NameIndex pagination with offset
    snowrevery::service::NameIndex name_idx;
    for (int i = 1; i <= 250; ++i) {
      snowrevery::service::NameRecord rec;
      rec.doc_id = i;
      rec.file_name = "doc_" + std::to_string(i) + ".txt";
      rec.file_path = "/path/" + rec.file_name;
      rec.ext = "txt";
      rec.file_size = 1024;
      rec.mtime = 1700000000;
      name_idx.Upsert(rec);
    }
    int total_name_matches = 0;
    auto p1 = name_idx.Search("doc", 100, 0, "", &total_name_matches);
    CHECK(total_name_matches == 250);
    auto p2 = name_idx.Search("doc", 100, 100, "", &total_name_matches);
    CHECK(total_name_matches == 250);
    auto p3 = name_idx.Search("doc", 100, 200, "", &total_name_matches);
    CHECK(total_name_matches == 250);
    auto p4 = name_idx.Search("doc", 100, 250, "", &total_name_matches);
    CHECK(total_name_matches == 250);
    CHECK(p1.size() == 100);
    CHECK(p2.size() == 100);
    CHECK(p3.size() == 50);
    CHECK(p4.empty());
    CHECK(p1[0].doc_id != p2[0].doc_id);

    // Test StorageEngine full-text total_count
    int total_storage_hits = 0;
    auto st_hits = storage->Search("Snowrevery", 10, 0, "", &total_storage_hits);
    CHECK(total_storage_hits > 0);
    CHECK(static_cast<int>(st_hits.size()) <= 10);
    std::cout << "  -> NameIndex 与 StorageEngine 总匹配数与分页逻辑验证完全通过!\n";
  }

  // -------------------------------------------------------------
  // Test 7: Resource Profile Config Persistence, UI Tab & Runtime Apply
  // -------------------------------------------------------------
  std::cout << "\n[Step 7] 测试 ResourceProfile 默认值、JSON 往返、设置页与运行时切换...\n";
  {
    auto prof_cfg = std::make_shared<snowrevery::service::IndexConfig>();
    CHECK(prof_cfg->resource_profile() == snowrevery::common::ResourceProfile::kLowMemory);

    snowrevery::gui::PerformanceTab perf_tab;
    perf_tab.PopulateFromConfig(*prof_cfg);
    auto spins = perf_tab.findChildren<QSpinBox *>();
    CHECK(spins.size() == 3);
    CHECK(spins[0]->suffix() == " 毫秒");
    CHECK(spins[1]->suffix() == " MB");
    CHECK(spins[2]->suffix().isEmpty());
    auto combos = perf_tab.findChildren<QComboBox *>();
    QComboBox *profile_combo = nullptr;
    for (QComboBox *cb : combos) {
      if (cb->findData("low_write") >= 0) {
        profile_combo = cb;
        break;
      }
    }
    CHECK(profile_combo != nullptr);
    CHECK(profile_combo->currentData().toString() == "low_memory");

    int lw_idx = profile_combo->findData("low_write");
    CHECK(lw_idx >= 0);
    profile_combo->setCurrentIndex(lw_idx);
    perf_tab.ApplyToConfig(prof_cfg.get());
    CHECK(prof_cfg->resource_profile() == snowrevery::common::ResourceProfile::kLowWrite);

    const std::string cfg_path = snowrevery::test::GetTestTempPath("snowrevery_resource_profile_cfg.json").string();
    CHECK(prof_cfg->SaveToFile(cfg_path));
    auto loaded = std::make_shared<snowrevery::service::IndexConfig>();
    CHECK(loaded->LoadFromFile(cfg_path));
    CHECK(loaded->resource_profile() == snowrevery::common::ResourceProfile::kLowWrite);

    // Unknown string in JSON falls back safely to kLowMemory
    WriteFile(cfg_path, R"({"resource_profile": "unknown_legacy_mode"})");
    CHECK(loaded->LoadFromFile(cfg_path));
    CHECK(loaded->resource_profile() == snowrevery::common::ResourceProfile::kLowMemory);
    std::remove(cfg_path.c_str());

    // Exercise live pipeline ApplyRuntimeConfig() across both presets
    config->set_resource_profile(snowrevery::common::ResourceProfile::kLowWrite);
    pipeline->ApplyRuntimeConfig();
    config->set_resource_profile(snowrevery::common::ResourceProfile::kLowMemory);
    pipeline->ApplyRuntimeConfig();

    // Verify AsyncWriteQueue byte-pressure wakes worker immediately instead of stalling for batch_timeout
    snowrevery::service::AsyncWriteQueue byte_queue;
    byte_queue.Start(storage, /*batch_size=*/100, std::chrono::milliseconds(5000), /*max_queue_size=*/150,
                     /*max_queue_bytes=*/1024 * 1024);
    const auto t_start = std::chrono::steady_clock::now();
    for (int i = 0; i < 3; ++i) {
      snowrevery::service::WriteOp op;
      op.type = snowrevery::service::WriteOpType::kIndex;
      op.doc_id = 880000 + i;
      op.file_name = "byte_pressure.txt";
      op.file_path = test_dir + "/byte_pressure_" + std::to_string(i) + ".txt";
      op.ext = "txt";
      op.content = std::string(600 * 1024, 'x');  // 600 KiB each: 2 fit, 3rd triggers 1 MiB byte backpressure
      op.file_size = op.content.size();
      op.mtime = 1700000100;
      op.parse_level = 1;
      CHECK(byte_queue.Enqueue(&op));
    }
    const auto enqueue_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t_start).count();
    CHECK(enqueue_ms < 2500);
    byte_queue.Stop();
    std::cout << "  -> ResourceProfile 设置页绑定、配置持久化及字节反压即时唤醒验证通过!\n";
  }

  // -------------------------------------------------------------
  // Test 8: SettingsDialog Structural Read-Only Lock & Stop Button
  // -------------------------------------------------------------
  std::cout << "\n[Step 8] 测试 SettingsDialog 在后台索引期间的结构只读锁定、语言可编辑及停止按钮解锁...\n";
  {
    const std::string lock_dir = snowrevery::test::GetTestTempPath("snowrevery_gui_lock_test").string();
    std::error_code lock_init_ec;
    std::filesystem::remove_all(lock_dir, lock_init_ec);
    std::filesystem::create_directories(lock_dir);
    for (int i = 0; i < 6; ++i) {
      WriteFile(lock_dir + "/doc_" + std::to_string(i) + ".txt", "lock test payload " + std::to_string(i));
    }

    auto lock_cfg = std::make_shared<snowrevery::service::IndexConfig>();
    lock_cfg->SetIndexedDirectories({lock_dir});
    lock_cfg->SetSupportedExtensions({"txt"});
    const std::string lock_cfg_path = snowrevery::test::GetTestTempPath("snowrevery_gui_lock_cfg.json").string();
    lock_cfg->set_config_path(lock_cfg_path);

    auto lock_storage = std::make_shared<snowrevery::storage::StorageEngine>();
    const std::string lock_db = snowrevery::test::GetTestTempPath("snowrevery_gui_lock_test.db").string();
    std::remove(lock_db.c_str());
    CHECK(lock_storage->Open(lock_db, "Snowrevery_GuiLock_Pass!", snowrevery::test::FindDictDir()));

    auto lock_pipeline = std::make_shared<snowrevery::service::IndexPipeline>(lock_cfg, worker_guard, lock_storage);
    CHECK(lock_pipeline->Init());

    std::atomic<bool> progress_entered{false};
    snowrevery::service::BackgroundIndexCallbacks lock_cb;
    lock_cb.on_progress = [&](snowrevery::service::IndexTaskKind, uint64_t, size_t, size_t, const std::string &) {
      progress_entered.store(true);
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
    };

    lock_pipeline->StartBackgroundTask(/*rebuild=*/true, /*force_incremental=*/false, lock_cb);
    const auto wait_start = std::chrono::steady_clock::now();
    while (!progress_entered.load() &&
           std::chrono::steady_clock::now() - wait_start < std::chrono::seconds(5)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(lock_pipeline->IsIndexing());

    snowrevery::gui::SettingsDialog locked_dlg(
        lock_cfg, nullptr,
        snowrevery::gui::SettingsDialog::IndexingControl{
            [&lock_pipeline]() { return lock_pipeline && lock_pipeline->IsIndexing(); },
            [&lock_pipeline]() {
              if (lock_pipeline) {
                lock_pipeline->CancelScan();
              }
            }});
    locked_dlg.show();
    app.processEvents();

    auto *banner = locked_dlg.findChild<QWidget *>("settings_lock_banner");
    auto *stop_btn = locked_dlg.findChild<QPushButton *>("btn_stop_indexing");
    auto *rebuild_btn = locked_dlg.findChild<QPushButton *>("btn_rebuild");
    CHECK(banner != nullptr && !banner->isHidden());
    CHECK(stop_btn != nullptr && stop_btn->isEnabled());
    CHECK(rebuild_btn != nullptr && !rebuild_btn->isEnabled());

    // Language combo in GeneralTab remains enabled while directory/exclusion groups are disabled
    auto *gen_tab = locked_dlg.findChild<snowrevery::gui::GeneralTab *>();
    CHECK(gen_tab != nullptr);
    auto gen_combos = gen_tab->findChildren<QComboBox *>();
    auto gen_groups = gen_tab->findChildren<QGroupBox *>();
    CHECK(gen_combos.size() == 1 && gen_combos[0]->isEnabled());
    CHECK(gen_groups.size() == 3);
    CHECK(gen_groups[0]->isEnabled());   // Appearance / Language
    CHECK(!gen_groups[1]->isEnabled());  // Watched directories locked
    CHECK(!gen_groups[2]->isEnabled());  // Exclusions locked

    // ExtensionsTab tree is disabled while indexing
    auto *exts_tab = locked_dlg.findChild<snowrevery::gui::ExtensionsTab *>();
    CHECK(exts_tab != nullptr);
    auto *tree = exts_tab->findChild<QTreeWidget *>();
    CHECK(tree != nullptr && !tree->isEnabled());

    // Clicking [Stop Indexing] cancels scan and timer unlocks controls automatically
    stop_btn->click();
    const auto unlock_start = std::chrono::steady_clock::now();
    while ((lock_pipeline->IsIndexing() || !banner->isHidden()) &&
           std::chrono::steady_clock::now() - unlock_start < std::chrono::seconds(6)) {
      app.processEvents();
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    app.processEvents();
    CHECK(!lock_pipeline->IsIndexing());
    CHECK(banner->isHidden());
    CHECK(rebuild_btn->isEnabled());
    CHECK(gen_groups[1]->isEnabled());
    CHECK(gen_groups[2]->isEnabled());
    CHECK(tree->isEnabled());
    CHECK(lock_pipeline->GetPersistedIndexState() == snowrevery::service::PersistedIndexState::kRebuildingIncomplete);

    // MainWindow status bar must persistently warn about incomplete index until healed cleanly.
    {
      snowrevery::gui::MainWindow incomplete_win(lock_pipeline);
      incomplete_win.show();
      app.processEvents();
      auto inc_labels = incomplete_win.statusBar()->findChildren<QLabel *>();
      CHECK(inc_labels.size() >= 2);
      CHECK(inc_labels.front()->text().contains("索引未完成"));
      CHECK(inc_labels.back()->text().contains("索引未完成"));
    }
    lock_pipeline->PerformInitialScan();
    CHECK(lock_pipeline->GetPersistedIndexState() == snowrevery::service::PersistedIndexState::kReady);
    {
      snowrevery::gui::MainWindow recovered_win(lock_pipeline);
      recovered_win.show();
      app.processEvents();
      auto rec_labels = recovered_win.statusBar()->findChildren<QLabel *>();
      CHECK(rec_labels.size() >= 2);
      CHECK(!rec_labels.front()->text().contains("索引未完成"));
      CHECK(rec_labels.back()->text().contains("就绪"));
    }

    lock_pipeline.reset();
    lock_storage->Close();
    std::error_code lock_clean_ec;
    std::filesystem::remove_all(lock_dir, lock_clean_ec);
    std::remove(lock_db.c_str());
    std::remove((lock_db + "-wal").c_str());
    std::remove((lock_db + "-shm").c_str());
    std::remove(lock_cfg_path.c_str());
    std::cout << "  -> SettingsDialog 运行期结构只读锁定、语言仍可调及停止后自动解锁验证通过!\n";
  }

  // -------------------------------------------------------------
  // TitleBar drag threshold, system move fallback, and double-click maximize
  // -------------------------------------------------------------
  std::cout << "\n[Step 9] 测试 TitleBar 拖拽阈值防抖、拖动兜底与双击最大化...\n";
  {
    snowrevery::gui::MainWindow drag_win(pipeline);
    drag_win.move(100, 100);
    drag_win.show();
    app.processEvents();

    auto *tb = drag_win.findChild<snowrevery::gui::TitleBar *>();
    CHECK(tb != nullptr);
    const QPoint initial_top_left = drag_win.frameGeometry().topLeft();
    const QPoint local_pt(80, 18);
    const QPoint global_press = tb->mapToGlobal(local_pt);

    QMouseEvent press_ev(QEvent::MouseButtonPress, local_pt, global_press, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(tb, &press_ev);

    // 1. Sub-threshold jitter (< startDragDistance()) must not move window
    const int jitter = std::max(1, QApplication::startDragDistance() - 1);
    QMouseEvent jitter_ev(QEvent::MouseMove, local_pt + QPoint(jitter, 0), global_press + QPoint(jitter, 0),
                          Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(tb, &jitter_ev);
    app.processEvents();
    CHECK(drag_win.frameGeometry().topLeft() == initial_top_left);

    // 2. Exceeding drag threshold moves window (fallback path under offscreen platform)
    const int delta = std::max(20, QApplication::startDragDistance() + 10);
    const QPoint moved_global = global_press + QPoint(delta, delta);
    QMouseEvent move_ev(QEvent::MouseMove, local_pt + QPoint(delta, delta), moved_global, Qt::NoButton, Qt::LeftButton,
                        Qt::NoModifier);
    QApplication::sendEvent(tb, &move_ev);
    app.processEvents();
    CHECK(drag_win.frameGeometry().topLeft() == initial_top_left + QPoint(delta, delta));

    // 2.5 Dragging back near press origin must move smoothly without a threshold deadzone
    const QPoint back_near_origin = global_press + QPoint(2, 0);
    QMouseEvent back_ev(QEvent::MouseMove, tb->mapFromGlobal(back_near_origin), back_near_origin, Qt::NoButton,
                        Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(tb, &back_ev);
    app.processEvents();
    CHECK(drag_win.frameGeometry().topLeft() == initial_top_left + QPoint(2, 0));

    QMouseEvent release_ev(QEvent::MouseButtonRelease, tb->mapFromGlobal(back_near_origin), back_near_origin,
                           Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(tb, &release_ev);

    // 3. Double-click toggles maximize and restores cleanly
    QMouseEvent dbl_ev1(QEvent::MouseButtonDblClick, local_pt, global_press, Qt::LeftButton, Qt::LeftButton,
                        Qt::NoModifier);
    QApplication::sendEvent(tb, &dbl_ev1);
    app.processEvents();
    CHECK(drag_win.isMaximized());

    QMouseEvent dbl_ev2(QEvent::MouseButtonDblClick, local_pt, global_press, Qt::LeftButton, Qt::LeftButton,
                        Qt::NoModifier);
    QApplication::sendEvent(tb, &dbl_ev2);
    app.processEvents();
    CHECK(!drag_win.isMaximized());
    std::cout << "  -> TitleBar 拖拽防误触、移动与双击最大化切换验证通过!\n";
  }

  // -------------------------------------------------------------
  // Test 10: Status Bar Parse Health Badge & ParseIssuesDialog Smoke Check
  // -------------------------------------------------------------
  std::cout << "\n[Step 10] 测试 MainWindow 状态栏解析健康徽章与 ParseIssuesDialog 异常筛选展示...\n";
  {
    CHECK(storage->IndexDocument(990001, test_dir + "/locked.docx", "locked.docx", "docx", 512, 1700000200, 1, "",
                                 static_cast<int>(snowrevery::common::ParseStatus::kEncrypted),
                                 "Document is encrypted and requires a password"));
    CHECK(storage->IndexDocument(990002, test_dir + "/stalled.pdf", "stalled.pdf", "pdf", 4096, 1700000201, 1, "",
                                 static_cast<int>(snowrevery::common::ParseStatus::kTimeout),
                                 "Task timed out after 60000 ms"));

    auto *parse_btn = [&]() -> QPushButton * {
      snowrevery::gui::MainWindow issues_win(pipeline);
      issues_win.show();
      app.processEvents();
      auto *btn = issues_win.findChild<QPushButton *>("statusParseBtn");
      CHECK(btn != nullptr);
      CHECK(!btn->text().isEmpty());
      snowrevery::gui::ParseIssuesDialog issues_dlg(pipeline->search_coordinator(), &issues_win);
      issues_dlg.show();
      app.processEvents();

      auto *table = issues_dlg.findChild<QTableWidget *>();
      CHECK(table != nullptr);
      CHECK(table->rowCount() >= 2);
      auto *filter_box = issues_dlg.findChild<QComboBox *>();
      CHECK(filter_box != nullptr);
      const int enc_idx = filter_box->findData(static_cast<int>(snowrevery::common::ParseStatus::kEncrypted));
      CHECK(enc_idx >= 0);
      filter_box->setCurrentIndex(enc_idx);
      app.processEvents();
      CHECK(table->rowCount() == 1);
      return btn;
    }();
    (void)parse_btn;
    std::cout << "  -> MainWindow 解析健康徽章及 ParseIssuesDialog 分类筛选验证通过!\n";

    // Regression: Encrypted/Blank/Unindexed PDF must NEVER leak raw %PDF- bytes via FallbackReadFromDisk
    const std::string preview_dir = test_dir + "_preview_regression";
    std::error_code prev_init_ec;
    std::filesystem::remove_all(preview_dir, prev_init_ec);
    std::filesystem::create_directories(preview_dir);
    const QString locked_pdf_path = QString::fromStdString(preview_dir) + "/locked_preview.pdf";
    WriteFile(locked_pdf_path.toStdString(), "%PDF-1.4\n1 0 obj\n<< /Encrypt 2 0 R >>\nendobj\n%%EOF\n");
    CHECK(storage->IndexDocument(990003, locked_pdf_path.toStdString(), "locked_preview.pdf", "pdf", 64, 1700000202, 1,
                                 "", static_cast<int>(snowrevery::common::ParseStatus::kEncrypted),
                                 "Document is encrypted and requires a password"));
    auto locked_preview = snowrevery::gui::DocumentViewerWidget::LoadPreviewDocument(990003, locked_pdf_path,
                                                                                     pipeline->search_coordinator());
    CHECK(!locked_preview.has_content);
    CHECK(locked_preview.parse_status == snowrevery::common::ParseStatus::kEncrypted);
    CHECK(locked_preview.content.empty());
    const QString locked_html = snowrevery::gui::DocumentViewerWidget::BuildStatusNoticeHtml(locked_preview);
    CHECK(!locked_html.contains("%PDF-"));

    const QString blank_pdf_path = QString::fromStdString(preview_dir) + "/blank_preview.pdf";
    WriteFile(blank_pdf_path.toStdString(), "%PDF-1.6\n1 0 obj\n<< /Title (Blank Page) >>\nendobj\n%%EOF\n");
    CHECK(storage->IndexDocument(990004, blank_pdf_path.toStdString(), "blank_preview.pdf", "pdf", 68, 1700000203, 1,
                                 "\n\n", static_cast<int>(snowrevery::common::ParseStatus::kOk), ""));
    auto blank_preview = snowrevery::gui::DocumentViewerWidget::LoadPreviewDocument(990004, blank_pdf_path,
                                                                                    pipeline->search_coordinator());
    CHECK(!blank_preview.has_content);
    CHECK(blank_preview.parse_status == snowrevery::common::ParseStatus::kOk);
    CHECK(blank_preview.content.empty());
    const QString blank_html = snowrevery::gui::DocumentViewerWidget::BuildStatusNoticeHtml(blank_preview);
    CHECK(!blank_html.contains("%PDF-"));

    // Partial OCR documents must still allow full text preview + appear in ParseIssuesDialog
    const QString partial_odt_path = QString::fromStdString(preview_dir) + "/partial_ocr_preview.odt";
    WriteFile(partial_odt_path.toStdString(), "dummy odt zip placeholder");
    CHECK(storage->IndexDocument(990005, partial_odt_path.toStdString(), "partial_ocr_preview.odt", "odt", 2048,
                                 1700000204, 1, "PartialOcrExtractedBodyText",
                                 static_cast<int>(snowrevery::common::ParseStatus::kPartialOcr), "OCR budget reached"));
    auto partial_preview = snowrevery::gui::DocumentViewerWidget::LoadPreviewDocument(990005, partial_odt_path,
                                                                                      pipeline->search_coordinator());
    CHECK(partial_preview.has_content);
    CHECK(partial_preview.parse_status == snowrevery::common::ParseStatus::kPartialOcr);
    CHECK(partial_preview.content.find("PartialOcrExtractedBodyText") != std::string::npos);

    {
      snowrevery::gui::ParseIssuesDialog issues_dlg(pipeline->search_coordinator());
      issues_dlg.Reload();
      auto *tbl = issues_dlg.findChild<QTableWidget *>();
      auto *combo = issues_dlg.findChild<QComboBox *>();
      CHECK(tbl != nullptr && combo != nullptr);
      CHECK(tbl->rowCount() >= 1);
      const int partial_idx = combo->findData(static_cast<int>(snowrevery::common::ParseStatus::kPartialOcr));
      CHECK(partial_idx >= 0);
      combo->setCurrentIndex(partial_idx);
      app.processEvents();
      CHECK(tbl->rowCount() == 1);
      CHECK(tbl->item(0, 1)->text() == "partial_ocr_preview.odt");
    }

    // EmptyContent status: neutral non-red notice & non-red status row in ParseIssuesDialog
    const QString empty_docx_path = QString::fromStdString(preview_dir) + "/empty_body_preview.docx";
    WriteFile(empty_docx_path.toStdString(), "dummy empty docx placeholder");
    CHECK(storage->IndexDocument(990006, empty_docx_path.toStdString(), "empty_body_preview.docx", "docx", 1024,
                                 1700000205, 1, "", static_cast<int>(snowrevery::common::ParseStatus::kEmptyContent),
                                 "Document contains no extractable text"));
    auto empty_preview = snowrevery::gui::DocumentViewerWidget::LoadPreviewDocument(990006, empty_docx_path,
                                                                                    pipeline->search_coordinator());
    CHECK(!empty_preview.has_content);
    CHECK(empty_preview.parse_status == snowrevery::common::ParseStatus::kEmptyContent);
    const QString empty_html = snowrevery::gui::DocumentViewerWidget::BuildStatusNoticeHtml(empty_preview);
    CHECK(empty_html.contains("#475569") && !empty_html.contains("#991B1B") && !empty_html.contains("#FEF2F2"));
    {
      snowrevery::gui::ParseIssuesDialog issues_dlg(pipeline->search_coordinator());
      issues_dlg.Reload();
      auto *tbl = issues_dlg.findChild<QTableWidget *>();
      auto *combo = issues_dlg.findChild<QComboBox *>();
      CHECK(tbl != nullptr && combo != nullptr);
      const int empty_idx = combo->findData(static_cast<int>(snowrevery::common::ParseStatus::kEmptyContent));
      CHECK(empty_idx >= 0);
      combo->setCurrentIndex(empty_idx);
      app.processEvents();
      CHECK(tbl->rowCount() == 1);
      CHECK(tbl->item(0, 1)->text() == "empty_body_preview.docx");
      CHECK(tbl->item(0, 0)->foreground().color() == QColor("#64748B"));
    }

    // Status bar badge + [Details] button & IndexProgressDialog lifecycle (cancel sync, RetranslateUi, has_followup, auto-close)
    {
      pipeline->PerformInitialScan();  // Reset any prior CancelScan state from earlier MainWindow teardown
      snowrevery::gui::MainWindow detail_win(pipeline);
      detail_win.show();
      app.processEvents();
      auto *parse_btn = detail_win.findChild<QPushButton *>("statusParseBtn");
      CHECK(parse_btn != nullptr && parse_btn->text().contains("解析详情: 正常 ") &&
            parse_btn->text().contains("· 其他 ") && !parse_btn->text().contains("部分OCR"));
      const QString parse_tip = parse_btn->toolTip();
      CHECK(parse_tip.contains("正常解析:") && parse_tip.contains("加密跳过:") && parse_tip.contains("空正文") &&
            parse_tip.contains("部分OCR") && parse_tip.contains("解析失败:"));
      CHECK(parse_btn->styleSheet().contains("#475569"));
      CHECK(!parse_btn->styleSheet().contains("#B91C1C"));
      CHECK(!parse_btn->styleSheet().contains("#FEF2F2"));
      CHECK(!parse_btn->styleSheet().contains("#B45309"));
      auto *detail_btn = detail_win.findChild<QPushButton *>("statusDetailBtn");
      auto *cancel_btn = detail_win.findChild<QPushButton *>("statusCancelBtn");
      CHECK(detail_btn != nullptr && !detail_btn->isVisible());
      CHECK(QMetaObject::invokeMethod(&detail_win, "OnIndexTaskStarted", Qt::DirectConnection, Q_ARG(int, 1),
                                      Q_ARG(quint64, 42)));
      app.processEvents();
      CHECK(QMetaObject::invokeMethod(&detail_win, "OnIndexProgressUpdated", Qt::DirectConnection, Q_ARG(int, 1),
                                      Q_ARG(int, 379), Q_ARG(int, 380), Q_ARG(QString, "last_file.pdf"),
                                      Q_ARG(quint64, 42)));
      app.processEvents();
      auto *status_prog = detail_win.findChild<QProgressBar *>();
      CHECK(status_prog != nullptr && status_prog->value() == 99);
      CHECK(detail_btn->isVisible());
      detail_btn->click();
      app.processEvents();
      auto *progress_dlg = detail_win.findChild<snowrevery::gui::IndexProgressDialog *>();
      CHECK(progress_dlg != nullptr && progress_dlg->isVisible());
      progress_dlg->Refresh();
      // has_followup = true must keep detail dialog & button active
      CHECK(QMetaObject::invokeMethod(&detail_win, "OnIndexFinished", Qt::DirectConnection, Q_ARG(int, 1),
                                      Q_ARG(int, 5), Q_ARG(bool, false), Q_ARG(double, 0.5),
                                      Q_ARG(bool, true), Q_ARG(quint64, 42)));
      app.processEvents();
      CHECK(progress_dlg->isVisible());

      // Cancel inside IndexProgressDialog must use plain-text cancelling label and disable statusCancelBtn
      auto dlg_btns = progress_dlg->findChildren<QPushButton *>();
      CHECK(dlg_btns.size() >= 2);
      dlg_btns.front()->click();
      app.processEvents();
      CHECK(!dlg_btns.front()->isEnabled());
      CHECK(!dlg_btns.front()->text().contains("<span"));
      CHECK(!cancel_btn->isEnabled());
      progress_dlg->RetranslateUi();
      CHECK(!dlg_btns.front()->text().contains("<span"));

      // has_followup = false must hide [Details] button and auto-close IndexProgressDialog
      CHECK(QMetaObject::invokeMethod(&detail_win, "OnIndexFinished", Qt::DirectConnection, Q_ARG(int, 1),
                                      Q_ARG(int, 10), Q_ARG(bool, true), Q_ARG(double, 1.5),
                                      Q_ARG(bool, false), Q_ARG(quint64, 42)));
      app.processEvents();
      CHECK(!detail_btn->isVisible());
      CHECK(!progress_dlg->isVisible());

      // Reverse sync: clicking statusCancelBtn must disable IndexProgressDialog cancel button as well
      pipeline->PerformInitialScan();
      CHECK(QMetaObject::invokeMethod(&detail_win, "OnIndexTaskStarted", Qt::DirectConnection, Q_ARG(int, 1),
                                      Q_ARG(quint64, 43)));
      app.processEvents();
      detail_btn->click();
      app.processEvents();
      CHECK(cancel_btn->isEnabled() && dlg_btns.front()->isEnabled());
      cancel_btn->click();
      app.processEvents();
      CHECK(!cancel_btn->isEnabled());
      CHECK(!dlg_btns.front()->isEnabled());
      CHECK(!dlg_btns.front()->text().contains("<span"));
      CHECK(QMetaObject::invokeMethod(&detail_win, "OnIndexFinished", Qt::DirectConnection, Q_ARG(int, 1),
                                      Q_ARG(int, 0), Q_ARG(bool, true), Q_ARG(double, 0.2),
                                      Q_ARG(bool, false), Q_ARG(quint64, 43)));
      app.processEvents();
      CHECK(!progress_dlg->isVisible());
    }

    auto unindexed_pdf_preview =
        snowrevery::gui::DocumentViewerWidget::LoadPreviewDocument(0, locked_pdf_path, pipeline->search_coordinator());
    CHECK(!unindexed_pdf_preview.has_content);
    CHECK(unindexed_pdf_preview.content.empty());

    // Unindexed plain-text structured formats (.svg/.eml) and whitespace-prefixed %PDF- must stay blocked
    const QString raw_svg_path = QString::fromStdString(preview_dir) + "/raw_vector.svg";
    WriteFile(raw_svg_path.toStdString(), "<svg xmlns=\"http://www.w3.org/2000/svg\"></svg>");
    auto svg_preview =
        snowrevery::gui::DocumentViewerWidget::LoadPreviewDocument(0, raw_svg_path, pipeline->search_coordinator());
    CHECK(!svg_preview.has_content);
    CHECK(svg_preview.content.empty());

    const QString disguised_pdf_path = QString::fromStdString(preview_dir) + "/disguised_pdf.txt";
    WriteFile(disguised_pdf_path.toStdString(), "  \n%PDF-1.5\n1 0 obj\n<<>>\nendobj\n");
    auto disguised_preview = snowrevery::gui::DocumentViewerWidget::LoadPreviewDocument(0, disguised_pdf_path,
                                                                                        pipeline->search_coordinator());
    CHECK(!disguised_preview.has_content);
    CHECK(disguised_preview.content.empty());

    // Status notice rendering + XSS escaping for timeout/crashed/failed + truncation notice on UI thread
    snowrevery::gui::DocumentPreviewResult xss_fail;
    xss_fail.parse_status = snowrevery::common::ParseStatus::kFailed;
    xss_fail.issue_reason = "<script>alert(1)</script> & broken";
    const QString fail_html = snowrevery::gui::DocumentViewerWidget::BuildStatusNoticeHtml(xss_fail);
    CHECK(!fail_html.contains("<script>"));
    CHECK(fail_html.contains("&lt;script&gt;"));

    snowrevery::gui::DocumentPreviewResult trunc_res;
    trunc_res.has_content = true;
    trunc_res.truncated = true;
    trunc_res.content = "hello";
    CHECK(snowrevery::gui::DocumentViewerWidget::FormatPreviewText(trunc_res).contains("hello"));
    CHECK(snowrevery::gui::DocumentViewerWidget::FormatPreviewText(trunc_res) != "hello");

    // End-to-end PreviewPanel async load of encrypted doc must NOT leak %PDF-
    {
      snowrevery::gui::MainWindow preview_win(pipeline);
      preview_win.show();
      app.processEvents();
      auto *ppanel = preview_win.findChild<snowrevery::gui::PreviewPanel *>();
      auto *viewer = ppanel ? ppanel->findChild<snowrevery::gui::DocumentViewerWidget *>() : nullptr;
      CHECK(ppanel != nullptr && viewer != nullptr);
      ppanel->LoadDocument(990003, "locked_preview.pdf", locked_pdf_path, {});
      ppanel->WaitForLoadFinished(3000);
      app.processEvents();
      const QString preview_txt = viewer->text_viewer()->toPlainText();
      CHECK(!preview_txt.contains("%PDF-"));
      CHECK(preview_txt.contains("encrypted") || preview_txt.contains("加密"));
    }
    // Stop live watch and drain async preview jobs before directly mutating storage in health badge checks
    pipeline->StopLiveWatch();
    QThreadPool::globalInstance()->waitForDone(3000);
    app.processEvents();
    // MainWindow parse health badge in healthy and kEmptyContent-only states MUST stay concise & neutral slate
    CHECK(storage->ClearAll());
    CHECK(storage->IndexDocument(990007, blank_pdf_path.toStdString(), "ok_doc.pdf", "pdf", 68, 1700000206, 1,
                                 "HealthyDocumentText", static_cast<int>(snowrevery::common::ParseStatus::kOk), ""));
    {
      snowrevery::gui::MainWindow healthy_win(pipeline);
      healthy_win.show();
      app.processEvents();
      auto *healthy_btn = healthy_win.findChild<QPushButton *>("statusParseBtn");
      CHECK(healthy_btn != nullptr && healthy_btn->text() == "解析详情: 正常 1");
      CHECK(healthy_btn->styleSheet().contains("#475569") && !healthy_btn->styleSheet().contains("#15803D"));
    }
    CHECK(storage->IndexDocument(990008, empty_docx_path.toStdString(), "empty_only.docx", "docx", 1024, 1700000207, 1,
                                 "", static_cast<int>(snowrevery::common::ParseStatus::kEmptyContent),
                                 "Document contains no extractable text"));
    {
      snowrevery::gui::MainWindow empty_only_win(pipeline);
      empty_only_win.show();
      app.processEvents();
      auto *empty_parse_btn = empty_only_win.findChild<QPushButton *>("statusParseBtn");
      CHECK(empty_parse_btn != nullptr && empty_parse_btn->text() == "解析详情: 正常 1 · 其他 1");
      const QString badge_qss = empty_parse_btn->styleSheet();
      CHECK(badge_qss.contains("#475569"));
      CHECK(badge_qss.contains("#FFFFFF"));
      CHECK(badge_qss.contains("#CBD5E1"));
      CHECK(!badge_qss.contains("#B91C1C"));
      CHECK(!badge_qss.contains("#FEF2F2"));
      CHECK(!badge_qss.contains("#B45309"));
    }

    std::error_code prev_clean_ec;
    std::filesystem::remove_all(preview_dir, prev_clean_ec);
    std::cout << "  -> 加密/空白/未索引(.svg/前导空白PDF)/空正文中性徽章/PreviewPanel异步防泄漏与XSS转义验证通过!\n";
  }

  // -------------------------------------------------------------
  // Test: SearchTableModel & ResultView Chinese Pinyin/Natural Sorting & Strict Weak Ordering
  // -------------------------------------------------------------
  std::cout << "[Step Extra] 测试 SearchTableModel / ResultView 中文拼音+自然数字排序与反复正反排稳定性...\n";
  {
    snowrevery::gui::ResultView sort_view;
    auto *sort_model = sort_view.search_model();
    CHECK(sort_model != nullptr);

    std::vector<snowrevery::gui::DisplayResultItem> items;
    auto push_item = [&](int64_t id, const QString &name, uint64_t size, int64_t mtime, double score) {
      snowrevery::gui::DisplayResultItem it;
      it.doc_id = id;
      it.file_name = name;
      it.file_path = QString("/tmp/sort_%1/%2").arg(id).arg(name);
      it.file_size = size;
      it.mtime = mtime;
      it.score = score;
      items.push_back(std::move(it));
    };

    // 28 duplicate Chinese names to trigger Introsort partitioning (>16 items)
    for (int i = 0; i < 28; ++i) {
      push_item(100 + i, QStringLiteral("测试.txt"), 1024, 1700000100, 80.0);
    }
    push_item(201, QStringLiteral("测试10.txt"), 2048, 1700000200, 90.0);
    push_item(202, QStringLiteral("测试2.txt"), 2048, 1700000200, 90.0);
    push_item(203, QStringLiteral("北极.txt"), 512, 1700000050, std::numeric_limits<double>::quiet_NaN());
    push_item(204, QStringLiteral("安康.txt"), 512, 1700000050, 70.0);
    push_item(205, QStringLiteral("测试1.txt"), 2048, 1700000200, 90.0);
    push_item(206, QStringLiteral("阿爸.txt"), 4096, 1700000300, 95.0);
    push_item(207, QStringLiteral("b10.txt"), 100, 1700000010, 60.0);
    push_item(208, QStringLiteral("B2.txt"), 100, 1700000010, 60.0);

    sort_view.SetResults(items);
    sort_view.selectRow(29);  // doc_id == 202 ("测试2.txt")
    const QModelIndex tracked = sort_model->index(29, snowrevery::gui::SearchTableModel::kColFileName);
    CHECK(sort_model->GetItem(tracked.row())->doc_id == 202);
    const QPersistentModelIndex persistent_idx(tracked);

    // Cycle Ascending -> Descending -> Ascending across every column without crash
    const int cols[] = {
        snowrevery::gui::SearchTableModel::kColFileName, snowrevery::gui::SearchTableModel::kColPath,
        snowrevery::gui::SearchTableModel::kColSize,     snowrevery::gui::SearchTableModel::kColMtime,
        snowrevery::gui::SearchTableModel::kColScore,    snowrevery::gui::SearchTableModel::kColIndex,
    };
    for (int rep = 0; rep < 3; ++rep) {
      for (int col : cols) {
        sort_model->sort(col, Qt::AscendingOrder);
        sort_model->sort(col, Qt::DescendingOrder);
      }
    }

    // Verify persistent index remained attached to doc_id 202 after all sorts
    CHECK(persistent_idx.isValid());
    CHECK(sort_model->GetItem(persistent_idx.row())->doc_id == 202);

    // Verify ascending Chinese Pinyin (zh-CN) + Natural Numeric + Latin Case-Insensitive order
    snowrevery::gui::I18n::Instance().SetLanguage("zh");
    sort_model->sort(snowrevery::gui::SearchTableModel::kColIndex, Qt::AscendingOrder);
    sort_model->sort(snowrevery::gui::SearchTableModel::kColFileName, Qt::AscendingOrder);
    std::vector<QString> distinct_order;
    for (const auto &it : sort_model->items()) {
      if (distinct_order.empty() || distinct_order.back() != it.file_name) {
        distinct_order.push_back(it.file_name);
      }
    }
    auto idx_of = [](const std::vector<QString> &seq, const QString &name) -> int {
      for (size_t k = 0; k < seq.size(); ++k) {
        if (seq[k] == name) return static_cast<int>(k);
      }
      return -1;
    };
    std::cout << "  -> zh-CN sorted order:";
    for (const auto &s : distinct_order) {
      std::cout << " [" << s.toStdString() << "]";
    }
    std::cout << "\n";
    CHECK(distinct_order.size() == 9u);
    CHECK(idx_of(distinct_order, QStringLiteral("阿爸.txt")) >= 0);
    // "安"(U+5B89, 6 strokes) > "北"(U+5317, 5 strokes) in codepoint/stroke, so "安康" < "北极" proves real Pinyin!
    CHECK(idx_of(distinct_order, QStringLiteral("安康.txt")) < idx_of(distinct_order, QStringLiteral("北极.txt")));
    CHECK(idx_of(distinct_order, QStringLiteral("测试.txt")) < idx_of(distinct_order, QStringLiteral("测试1.txt")));
    CHECK(idx_of(distinct_order, QStringLiteral("测试1.txt")) < idx_of(distinct_order, QStringLiteral("测试2.txt")));
    CHECK(idx_of(distinct_order, QStringLiteral("测试2.txt")) < idx_of(distinct_order, QStringLiteral("测试10.txt")));
    CHECK(idx_of(distinct_order, QStringLiteral("B2.txt")) < idx_of(distinct_order, QStringLiteral("b10.txt")));

    // Verify Descending order is exact reverse of Ascending on distinct keys and preserves duplicate stability
    sort_model->sort(snowrevery::gui::SearchTableModel::kColFileName, Qt::DescendingOrder);
    std::vector<QString> desc_distinct;
    for (const auto &it : sort_model->items()) {
      if (desc_distinct.empty() || desc_distinct.back() != it.file_name) {
        desc_distinct.push_back(it.file_name);
      }
    }
    CHECK(desc_distinct.size() == distinct_order.size());
    for (size_t k = 0; k < distinct_order.size(); ++k) {
      CHECK(desc_distinct[k] == distinct_order[distinct_order.size() - 1 - k]);
    }
    int first_dup_row = -1;
    for (int r = 0; r < sort_model->rowCount(); ++r) {
      if (sort_model->GetItem(r)->file_name == QStringLiteral("测试.txt")) {
        first_dup_row = r;
        break;
      }
    }
    CHECK(first_dup_row >= 0 && first_dup_row + 27 < sort_model->rowCount());
    // Duplicates preserve original relative order (100, 101, ..., 127)
    CHECK(sort_model->GetItem(first_dup_row)->doc_id == 100);
    CHECK(sort_model->GetItem(first_dup_row + 27)->doc_id == 127);

    // Verify English UI mode (en-US) Latin + Natural Numeric sorting, then restore zh
    snowrevery::gui::I18n::Instance().SetLanguage("en");
    sort_model->sort(snowrevery::gui::SearchTableModel::kColFileName, Qt::AscendingOrder);
    std::vector<QString> en_distinct;
    for (const auto &it : sort_model->items()) {
      if (en_distinct.empty() || en_distinct.back() != it.file_name) {
        en_distinct.push_back(it.file_name);
      }
    }
    CHECK(idx_of(en_distinct, QStringLiteral("B2.txt")) < idx_of(en_distinct, QStringLiteral("b10.txt")));
    CHECK(idx_of(en_distinct, QStringLiteral("测试.txt")) < idx_of(en_distinct, QStringLiteral("测试1.txt")));
    CHECK(idx_of(en_distinct, QStringLiteral("测试1.txt")) < idx_of(en_distinct, QStringLiteral("测试2.txt")));
    CHECK(idx_of(en_distinct, QStringLiteral("测试2.txt")) < idx_of(en_distinct, QStringLiteral("测试10.txt")));
    snowrevery::gui::I18n::Instance().SetLanguage("zh");

    // Verify ResultView 3-click cycle (Asc -> Desc -> Score Desc) does not crash
    QMetaObject::invokeMethod(sort_view.horizontalHeader(), "sectionClicked", Qt::DirectConnection,
                              Q_ARG(int, snowrevery::gui::SearchTableModel::kColFileName));
    QMetaObject::invokeMethod(sort_view.horizontalHeader(), "sectionClicked", Qt::DirectConnection,
                              Q_ARG(int, snowrevery::gui::SearchTableModel::kColFileName));
    QMetaObject::invokeMethod(sort_view.horizontalHeader(), "sectionClicked", Qt::DirectConnection,
                              Q_ARG(int, snowrevery::gui::SearchTableModel::kColFileName));
    std::cout << "  -> SearchTableModel / ResultView 反复排序稳定性与中文拼音/自然数字顺序验证通过!\n";
  }

  // Cleanup: shut down live watch, drain queued previews, and stop worker pool explicitly while pipeline
  // still holds shared_ptr refs, ensuring all child worker processes exit before removing test_dir.
  pipeline->StopLiveWatch();
  QThreadPool::globalInstance()->waitForDone(3000);
  app.processEvents();
  if (worker_guard) {
    worker_guard->Shutdown();
  }
  pipeline.reset();
  worker_guard.reset();
  storage->Close();

  std::error_code final_clean_ec;
  std::filesystem::remove_all(test_dir, final_clean_ec);
  std::remove(test_db.c_str());
  std::remove((test_db + "-wal").c_str());
  std::remove((test_db + "-shm").c_str());

  std::cout << "\n========================================================\n";
  std::cout << "   [PASS] 全部 Qt5 GUI 交互组件及业务流水线自动化集成验证通过!\n";
  std::cout << "========================================================\n";
  return 0;
}
