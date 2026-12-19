#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "common/format_categories.h"
#include "service/index_config.h"
#include "service/index_pipeline.h"
#include "service/name_index.h"
#include "service/worker_guard.h"
#include "storage/storage_engine.h"
#include "tests/test_helper.h"

namespace snowrevery {
namespace service {
namespace {

void WriteFile(const std::filesystem::path &path, const std::string &content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
}

std::string BuildTinyValidPdf(const std::string &text_token) {
  std::string body = "BT\n/F1 12 Tf\n72 720 Td\n(" + text_token + ") Tj\nET\n";
  std::string pdf =
      "%PDF-1.4\n"
      "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n"
      "2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n"
      "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] /Contents 4 0 R "
      "/Resources << /Font << /F1 5 0 R >> >> >>\nendobj\n"
      "4 0 obj\n<< /Length " +
      std::to_string(body.size()) + " >>\nstream\n" + body +
      "endstream\nendobj\n"
      "5 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>\nendobj\n";
  const size_t o1 = pdf.find("1 0 obj");
  const size_t o2 = pdf.find("2 0 obj");
  const size_t o3 = pdf.find("3 0 obj");
  const size_t o4 = pdf.find("4 0 obj");
  const size_t o5 = pdf.find("5 0 obj");
  const size_t xref = pdf.size();
  std::ostringstream oss;
  oss << pdf << "xref\n0 6\n0000000000 65535 f \n";
  char line[32];
  for (size_t off : {o1, o2, o3, o4, o5}) {
    std::snprintf(line, sizeof(line), "%010zu 00000 n \n", off);
    oss << line;
  }
  oss << "trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n" << xref << "\n%%EOF\n";
  return oss.str();
}

bool WaitUntil(const std::function<bool()> &pred, std::chrono::milliseconds timeout = std::chrono::milliseconds(8000)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  return pred();
}

class IndexStateMachineTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto stamp = std::to_string(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
    root_ = snowrevery::test::GetTestTempPath("snowrevery_sm_test_" + stamp);
    dir_a_ = root_ / "dir_a";
    dir_b_ = root_ / "dir_b";
    outside_dir_ = root_ / "outside";
    db_path_ = root_ / "test.db";

    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
    std::filesystem::create_directories(dir_a_);
    std::filesystem::create_directories(dir_b_);
    std::filesystem::create_directories(outside_dir_);
  }

  void TearDown() override {
    if (pipeline_) {
      pipeline_->StopLiveWatch();
    }
    if (worker_guard_) {
      worker_guard_->Shutdown();
    }
    pipeline_.reset();
    worker_guard_.reset();
    if (storage_) {
      storage_->Close();
      storage_.reset();
    }
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  void InitPipeline(uint32_t debounce_ms = 60) {
    storage_ = std::make_shared<storage::StorageEngine>();
    ASSERT_TRUE(storage_->Open(db_path_.string(), "Snowrevery_SM_Test_Passphrase!", snowrevery::test::FindDictDir()));

    worker_guard_ = std::make_shared<WorkerGuard>();
    ASSERT_TRUE(worker_guard_->Init(snowrevery::test::FindWorkerBin(), 2, 5000));

    config_ = std::make_shared<IndexConfig>();
    config_->set_debounce_ms(debounce_ms);

    pipeline_ = std::make_shared<IndexPipeline>(config_, worker_guard_, storage_);
    ASSERT_TRUE(pipeline_->Init());
  }

  std::filesystem::path root_;
  std::filesystem::path dir_a_;
  std::filesystem::path dir_b_;
  std::filesystem::path outside_dir_;
  std::filesystem::path db_path_;

  std::shared_ptr<storage::StorageEngine> storage_;
  std::shared_ptr<WorkerGuard> worker_guard_;
  std::shared_ptr<IndexConfig> config_;
  std::shared_ptr<IndexPipeline> pipeline_;
};

TEST_F(IndexStateMachineTest, DiffIndexConfigDetectsAllTransitions) {
  IndexConfig cfg;
  cfg.SetIndexedDirectories({"/tmp/dir_a", "/tmp/dir_b/"});
  cfg.SetExcludedPatterns({".git", "node_modules"});
  cfg.SetSupportedExtensions({"txt", "md", "cpp"});
  cfg.set_max_file_size(10 * 1024 * 1024);
  cfg.set_filter_cache_thumbnails(true);
  cfg.set_debounce_ms(300);
  cfg.set_ui_language("zh");

  const IndexConfigSnapshot before = cfg.CaptureSnapshot();

  // Trailing slash normalization & reordering should not register structural changes.
  cfg.SetIndexedDirectories({"/tmp/dir_b", "/tmp/dir_a/"});
  {
    const auto d = DiffIndexConfig(before, cfg.CaptureSnapshot());
    EXPECT_FALSE(d.HasStructuralChanges());
    EXPECT_FALSE(d.HasAnyChanges());
  }

  // Runtime-only changes.
  cfg.set_ui_language("en");
  cfg.set_debounce_ms(120);
  {
    const auto d = DiffIndexConfig(before, cfg.CaptureSnapshot());
    EXPECT_TRUE(d.runtime_changed);
    EXPECT_TRUE(d.debounce_changed);
    EXPECT_FALSE(d.worker_count_changed);
    EXPECT_FALSE(d.HasStructuralChanges());
  }

  // Worker count change triggers runtime + worker_count_changed (restart-required notification).
  const IndexConfigSnapshot base_workers = cfg.CaptureSnapshot();
  cfg.set_worker_count(base_workers.worker_count + 2);
  {
    const auto d = DiffIndexConfig(base_workers, cfg.CaptureSnapshot());
    EXPECT_TRUE(d.runtime_changed);
    EXPECT_TRUE(d.worker_count_changed);
    EXPECT_FALSE(d.HasStructuralChanges());
  }

  // Directory add + remove, extension narrow.
  const IndexConfigSnapshot base2 = cfg.CaptureSnapshot();
  cfg.SetIndexedDirectories({"/tmp/dir_a", "/tmp/dir_c"});
  cfg.SetSupportedExtensions({"txt", "cpp"});
  {
    const auto d = DiffIndexConfig(base2, cfg.CaptureSnapshot());
    EXPECT_TRUE(d.HasStructuralChanges());
    ASSERT_EQ(d.removed_dirs.size(), 1u);
    EXPECT_EQ(d.removed_dirs[0], "/tmp/dir_b");
    ASSERT_EQ(d.added_dirs.size(), 1u);
    EXPECT_EQ(d.added_dirs[0], "/tmp/dir_c");
    EXPECT_TRUE(d.rules_narrowed);
    EXPECT_FALSE(d.rules_expanded);
  }

  // Adding exclusion shrinks size, disabling thumbnail filter expands rules, toggling OCR expands rules.
  const IndexConfigSnapshot base3 = cfg.CaptureSnapshot();
  cfg.AddExcludedPattern(".cache");
  {
    const auto d = DiffIndexConfig(base3, cfg.CaptureSnapshot());
    EXPECT_TRUE(d.rules_narrowed);
  }

  const IndexConfigSnapshot base4 = cfg.CaptureSnapshot();
  cfg.set_filter_cache_thumbnails(false);
  {
    const auto d = DiffIndexConfig(base4, cfg.CaptureSnapshot());
    EXPECT_TRUE(d.rules_expanded);
    EXPECT_FALSE(d.ocr_expanded);
  }

  const IndexConfigSnapshot base5 = cfg.CaptureSnapshot();
  cfg.set_enable_embedded_image_ocr(true);
  {
    const auto d = DiffIndexConfig(base5, cfg.CaptureSnapshot());
    EXPECT_TRUE(d.runtime_changed);
    EXPECT_TRUE(d.rules_expanded);
    EXPECT_TRUE(d.ocr_expanded);
    EXPECT_FALSE(d.embedded_files_expanded);
  }

  const IndexConfigSnapshot base6 = cfg.CaptureSnapshot();
  cfg.set_enable_embedded_files(false);
  {
    const auto d = DiffIndexConfig(base6, cfg.CaptureSnapshot());
    EXPECT_TRUE(d.runtime_changed);
    EXPECT_FALSE(d.rules_expanded);
    EXPECT_FALSE(d.embedded_files_expanded);
  }

  const IndexConfigSnapshot base7 = cfg.CaptureSnapshot();
  cfg.set_enable_embedded_files(true);
  {
    const auto d = DiffIndexConfig(base7, cfg.CaptureSnapshot());
    EXPECT_TRUE(d.runtime_changed);
    EXPECT_TRUE(d.rules_expanded);
    EXPECT_TRUE(d.embedded_files_expanded);
  }
}

TEST_F(IndexStateMachineTest, IdleNarrowingDirectoryRemovalAndOfflineMarkAndSweep) {
  InitPipeline();

  WriteFile(dir_a_ / "keep.txt", "alpha_keep_token");
  WriteFile(dir_a_ / "prune.md", "markdown_prune_token");
  WriteFile(dir_a_ / "offline_victim.txt", "offline_victim_token");
  WriteFile(dir_b_ / "other_dir.txt", "dir_b_removed_token");

  config_->SetIndexedDirectories({dir_a_.string(), dir_b_.string()});
  config_->SetSupportedExtensions({"txt", "md"});
  ASSERT_EQ(pipeline_->PerformInitialScan(), 4u);
  EXPECT_EQ(pipeline_->IndexedFileCount(), 4u);

  // 1. Narrow extension (.md unchecked) and remove dir_b via ApplyConfigChanges.
  const IndexConfigSnapshot before = config_->CaptureSnapshot();
  config_->SetIndexedDirectories({dir_a_.string()});
  config_->SetSupportedExtensions({"txt"});
  const ConfigChangeSummary diff = DiffIndexConfig(before, config_->CaptureSnapshot());
  ASSERT_TRUE(diff.rules_narrowed);
  ASSERT_FALSE(diff.rules_expanded);
  ASSERT_EQ(diff.removed_dirs.size(), 1u);

  std::mutex fin_mu;
  std::condition_variable fin_cv;
  bool finished = false;
  BackgroundIndexCallbacks cb;
  cb.on_finished = [&](const IndexTaskResult &) {
    std::lock_guard<std::mutex> lk(fin_mu);
    finished = true;
    fin_cv.notify_one();
  };
  pipeline_->ApplyConfigChanges(diff, cb);
  {
    std::unique_lock<std::mutex> lk(fin_mu);
    ASSERT_TRUE(fin_cv.wait_for(lk, std::chrono::seconds(8), [&]() { return finished; }));
  }

  EXPECT_EQ(pipeline_->IndexedFileCount(), 2u);
  EXPECT_TRUE(pipeline_->SearchFilename("keep.txt", 10).size() == 1);
  EXPECT_TRUE(pipeline_->SearchFilename("prune.md", 10).empty());
  EXPECT_TRUE(pipeline_->SearchFilename("other_dir.txt", 10).empty());
  EXPECT_TRUE(pipeline_->SearchFulltext("markdown_prune_token", 10, 0).empty());
  EXPECT_TRUE(pipeline_->SearchFulltext("dir_b_removed_token", 10, 0).empty());

  // 2. Delete offline_victim.txt on disk while watch is stopped, then run PerformInitialScan Mark-and-Sweep.
  std::filesystem::remove(dir_a_ / "offline_victim.txt");
  pipeline_->PerformInitialScan();
  EXPECT_EQ(pipeline_->IndexedFileCount(), 1u);
  EXPECT_TRUE(pipeline_->SearchFilename("offline_victim.txt", 10).empty());
  EXPECT_TRUE(pipeline_->SearchFulltext("offline_victim_token", 10, 0).empty());
  EXPECT_EQ(pipeline_->SearchFilename("keep.txt", 10).size(), 1u);
}

TEST_F(IndexStateMachineTest, WatchExtensionlessDirectoryMoveExcludeAndDelete) {
  InitPipeline(/*debounce_ms=*/60);

  std::filesystem::create_directories(dir_a_ / "node_modules");
  WriteFile(dir_a_ / "stay.txt", "stay_token");
  WriteFile(dir_a_ / "sub" / "nested.txt", "nested_alpha_token");
  WriteFile(outside_dir_ / "fresh.txt", "moved_in_fresh_token");

  config_->SetIndexedDirectories({dir_a_.string()});
  config_->SetSupportedExtensions({"txt"});
  ASSERT_EQ(pipeline_->PerformInitialScan(), 2u);
  ASSERT_TRUE(pipeline_->StartLiveWatch());

  // Move extensionless sub/ -> sub_renamed/ inside watched dir.
  std::filesystem::rename(dir_a_ / "sub", dir_a_ / "sub_renamed");
  ASSERT_TRUE(WaitUntil([&]() {
    auto old_hits = pipeline_->SearchFilename("nested.txt", 10);
    bool has_new = false;
    bool has_old = false;
    for (const auto &h : old_hits) {
      if (h.file_path.find("sub_renamed") != std::string::npos) has_new = true;
      if (h.file_path.find("/sub/") != std::string::npos) has_old = true;
    }
    return has_new && !has_old;
  }));

  // Move sub_renamed/ into excluded folder node_modules/sub_renamed -> old subtree must be deleted.
  std::filesystem::rename(dir_a_ / "sub_renamed", dir_a_ / "node_modules" / "sub_renamed");
  ASSERT_TRUE(WaitUntil([&]() { return pipeline_->SearchFilename("nested.txt", 10).empty(); }));
  EXPECT_TRUE(pipeline_->SearchFulltext("nested_alpha_token", 10, 0).empty());

  // Move pre-populated directory from outside_dir_ into dir_a_/incoming -> files inside must be indexed.
  std::filesystem::rename(outside_dir_, dir_a_ / "incoming");
  ASSERT_TRUE(WaitUntil([&]() { return pipeline_->SearchFilename("fresh.txt", 10).size() == 1; }));
  ASSERT_TRUE(WaitUntil([&]() { return pipeline_->SearchFulltext("moved_in_fresh_token", 10, 0).size() == 1; }));

  // Delete entire extensionless directory incoming/ -> files inside must be removed.
  std::error_code del_ec;
  std::filesystem::remove_all(dir_a_ / "incoming", del_ec);
  ASSERT_TRUE(WaitUntil([&]() { return pipeline_->SearchFilename("fresh.txt", 10).empty(); }));
  EXPECT_TRUE(pipeline_->SearchFulltext("moved_in_fresh_token", 10, 0).empty());
  EXPECT_EQ(pipeline_->SearchFilename("stay.txt", 10).size(), 1u);
}

TEST_F(IndexStateMachineTest, RebuildWatchFirstReconcileNoDowngradeAndIncompleteMeta) {
  InitPipeline(/*debounce_ms=*/60);

  WriteFile(dir_a_ / "keep.txt", "initial_keep_token");
  WriteFile(dir_a_ / "modify_me.txt", "before_reconcile_token");
  WriteFile(dir_a_ / "delete_me.txt", "delete_during_rebuild_token");
  for (int i = 0; i < 12; ++i) {
    WriteFile(dir_a_ / ("bulk_" + std::to_string(i) + ".txt"), "bulk_payload_" + std::to_string(i));
  }

  config_->SetIndexedDirectories({dir_a_.string()});
  config_->SetSupportedExtensions({"txt"});
  ASSERT_EQ(pipeline_->PerformInitialScan(), 15u);
  ASSERT_TRUE(pipeline_->StartLiveWatch());

  // Part 1: RebuildIndex with live Watch-First + buffered edits reconciled even within same-second mtime.
  std::atomic<bool> injected_edits{false};
  const bool rebuild_ok = pipeline_->RebuildIndex([&](size_t, size_t, const std::string &) {
    if (!injected_edits.exchange(true)) {
      WriteFile(dir_a_ / "modify_me.txt", "RECONCILE_ALPHA_TOKEN");
      WriteFile(dir_a_ / "created_during_rebuild.txt", "RECONCILE_BETA_TOKEN");
      std::filesystem::remove(dir_a_ / "delete_me.txt");
      // Give efsw + debouncer enough time to deliver events into buffered_watch_events_ while RebuildIndex runs.
      std::this_thread::sleep_for(std::chrono::milliseconds(220));
    }
  });
  ASSERT_TRUE(rebuild_ok);

  EXPECT_TRUE(pipeline_->SearchFulltext("RECONCILE_ALPHA_TOKEN", 10, 0).size() == 1);
  EXPECT_TRUE(pipeline_->SearchFulltext("RECONCILE_BETA_TOKEN", 10, 0).size() == 1);
  EXPECT_TRUE(pipeline_->SearchFilename("delete_me.txt", 10).empty());
  EXPECT_TRUE(pipeline_->SearchFulltext("delete_during_rebuild_token", 10, 0).empty());

  // Part 2: kRebuild is never cancelled or downgraded by kIncremental / runtime ApplyConfigChanges,
  // and cancelled kRebuild sets HasIncompleteRebuild() + DB meta until recovery completes.
  std::mutex mu;
  std::condition_variable cv;
  std::vector<IndexTaskResult> results;
  std::atomic<bool> in_progress{false};
  std::atomic<bool> slow_progress_once{false};

  BackgroundIndexCallbacks cb;
  cb.on_progress = [&](IndexTaskKind kind, uint64_t, size_t, size_t, const std::string &) {
    if (kind == IndexTaskKind::kRebuild) {
      in_progress.store(true);
      if (!slow_progress_once.exchange(true)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(180));
      }
    }
  };
  cb.on_finished = [&](const IndexTaskResult &res) {
    std::lock_guard<std::mutex> lk(mu);
    results.push_back(res);
    cv.notify_all();
  };

  pipeline_->StartBackgroundTask(/*rebuild=*/true, /*force_incremental=*/false, cb);
  ASSERT_TRUE(WaitUntil([&]() { return in_progress.load(); }));

  // Attempt to issue incremental scan and runtime config apply while rebuild is active:
  // active rebuild must NOT be cancelled or downgraded.
  pipeline_->StartBackgroundTask(/*rebuild=*/false, /*force_incremental=*/true, cb);
  {
    const auto before = config_->CaptureSnapshot();
    config_->set_ui_language("en");
    pipeline_->ApplyConfigChanges(DiffIndexConfig(before, config_->CaptureSnapshot()), cb);
  }

  {
    std::unique_lock<std::mutex> lk(mu);
    ASSERT_TRUE(cv.wait_for(lk, std::chrono::seconds(10), [&]() { return !results.empty(); }));
  }
  ASSERT_EQ(results[0].kind, IndexTaskKind::kRebuild);
  EXPECT_FALSE(results[0].cancelled);
  EXPECT_TRUE(results[0].success);

  // Wait for any follow-up incremental task to drain.
  ASSERT_TRUE(WaitUntil([&]() { return !pipeline_->IsIndexing(); }));

  // Part 3: Cancel an active kRebuild -> HasIncompleteRebuild() & DB meta must be true; full recovery clears it.
  {
    std::lock_guard<std::mutex> lk(mu);
    results.clear();
  }
  in_progress.store(false);
  slow_progress_once.store(false);

  BackgroundIndexCallbacks cancel_cb;
  cancel_cb.on_progress = [&](IndexTaskKind kind, uint64_t, size_t, size_t, const std::string &) {
    if (kind == IndexTaskKind::kRebuild) {
      in_progress.store(true);
      std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }
  };
  cancel_cb.on_finished = [&](const IndexTaskResult &res) {
    std::lock_guard<std::mutex> lk(mu);
    results.push_back(res);
    cv.notify_all();
  };

  pipeline_->StartBackgroundTask(/*rebuild=*/true, /*force_incremental=*/false, cancel_cb);
  ASSERT_TRUE(WaitUntil([&]() { return in_progress.load(); }));
  pipeline_->CancelScan();

  {
    std::unique_lock<std::mutex> lk(mu);
    ASSERT_TRUE(cv.wait_for(lk, std::chrono::seconds(10), [&]() { return !results.empty(); }));
  }
  EXPECT_TRUE(results.back().cancelled);
  EXPECT_TRUE(pipeline_->HasIncompleteRebuild());
  EXPECT_EQ(pipeline_->GetPersistedIndexState(), PersistedIndexState::kRebuildingIncomplete);

  std::string meta_val;
  ASSERT_TRUE(storage_->GetMetaValue("rebuild_incomplete", &meta_val));
  EXPECT_EQ(meta_val, "1");
  ASSERT_TRUE(storage_->GetMetaValue("index_state", &meta_val));
  EXPECT_EQ(meta_val, "rebuilding_incomplete");

  // Completing a clean scan resets rebuild_incomplete to 0, index_state to ready, and returns phase to kIdle.
  pipeline_->PerformInitialScan();
  EXPECT_EQ(pipeline_->GetPhase(), OrchestratorPhase::kIdle);
  EXPECT_FALSE(pipeline_->HasIncompleteRebuild());
  EXPECT_EQ(pipeline_->GetPersistedIndexState(), PersistedIndexState::kReady);
  ASSERT_TRUE(storage_->GetMetaValue("rebuild_incomplete", &meta_val));
  EXPECT_EQ(meta_val, "0");
  ASSERT_TRUE(storage_->GetMetaValue("index_state", &meta_val));
  EXPECT_EQ(meta_val, "ready");
}

TEST_F(IndexStateMachineTest, InterruptedInitialScanResumesAfterNarrowingConfigSync) {
  InitPipeline();

  for (int i = 0; i < 5; ++i) {
    WriteFile(dir_a_ / ("doc_" + std::to_string(i) + ".txt"), "batch_txt_token_" + std::to_string(i));
  }
  WriteFile(dir_a_ / "drop_me.md", "narrow_drop_md_token");
  config_->SetIndexedDirectories({dir_a_.string()});
  config_->SetSupportedExtensions({"txt", "md"});

  std::mutex mu;
  std::condition_variable cv;
  bool in_initial = false;
  bool narrow_applied = false;
  bool initial_was_cancelled = false;
  std::atomic<bool> paused_once{false};

  BackgroundIndexCallbacks cb;
  cb.on_started = [&](IndexTaskKind kind, uint64_t) {
    if (kind == IndexTaskKind::kInitial && !paused_once.exchange(true)) {
      std::unique_lock<std::mutex> lk(mu);
      in_initial = true;
      cv.notify_all();
      cv.wait_for(lk, std::chrono::seconds(3), [&]() { return narrow_applied; });
    }
  };
  cb.on_finished = [&](const IndexTaskResult &res) {
    if (res.kind == IndexTaskKind::kInitial && res.cancelled) {
      std::lock_guard<std::mutex> lk(mu);
      initial_was_cancelled = true;
    }
  };

  pipeline_->StartBackgroundTask(/*rebuild=*/false, /*force_incremental=*/false, cb);
  {
    std::unique_lock<std::mutex> lk(mu);
    ASSERT_TRUE(cv.wait_for(lk, std::chrono::seconds(5), [&]() { return in_initial; }));
  }

  const IndexConfigSnapshot before_narrow = config_->CaptureSnapshot();
  config_->SetSupportedExtensions({"txt"});  // narrowing only (removes md)
  const ConfigChangeSummary narrow_diff = DiffIndexConfig(before_narrow, config_->CaptureSnapshot());
  ASSERT_TRUE(narrow_diff.rules_narrowed);
  ASSERT_FALSE(narrow_diff.rules_expanded);
  pipeline_->ApplyConfigChanges(narrow_diff, cb);

  {
    std::lock_guard<std::mutex> lk(mu);
    narrow_applied = true;
  }
  cv.notify_all();

  ASSERT_TRUE(WaitUntil([&]() { return !pipeline_->IsIndexing(); }));
  EXPECT_TRUE(initial_was_cancelled);
  EXPECT_EQ(pipeline_->GetPhase(), OrchestratorPhase::kIdle);
  EXPECT_TRUE(pipeline_->SearchFilename("drop_me.md", 10).empty());
  EXPECT_EQ(pipeline_->IndexedFileCount(), 5u);
  EXPECT_EQ(pipeline_->SearchFilename("doc_4.txt", 10).size(), 1u);
}

TEST_F(IndexStateMachineTest, DirectSyncResetsPhaseAndOcrExpandedReindexes) {
  InitPipeline();

  // 1. Direct synchronous PerformInitialScan() and RebuildIndex() must always restore kIdle phase.
  WriteFile(dir_a_ / "sync_check.txt", "sync_phase_reset_token");
  WriteFile(dir_a_ / "ocr_candidate.pdf", "%PDF-1.4\n" + std::string(1500, 'A') + "\n%%EOF\n");
  config_->SetIndexedDirectories({dir_a_.string()});
  config_->SetSupportedExtensions({"txt", "pdf"});
  config_->set_enable_embedded_image_ocr(false);

  ASSERT_GE(pipeline_->PerformInitialScan(), 1u);
  EXPECT_EQ(pipeline_->GetPhase(), OrchestratorPhase::kIdle);
  ASSERT_TRUE(pipeline_->RebuildIndex());
  EXPECT_EQ(pipeline_->GetPhase(), OrchestratorPhase::kIdle);

  const PipelineStats baseline_stats = pipeline_->GetStats();
  ASSERT_GE(baseline_stats.total_parse_failures, 1u);

  // 2. Normal incremental rescan skips unchanged .txt and already-failed .pdf.
  pipeline_->StartBackgroundTask(/*rebuild=*/false, /*force_incremental=*/true, {});
  ASSERT_TRUE(WaitUntil([&]() { return !pipeline_->IsIndexing(); }));
  const PipelineStats after_normal_inc = pipeline_->GetStats();
  EXPECT_EQ(after_normal_inc.total_files_indexed, baseline_stats.total_files_indexed);
  EXPECT_EQ(after_normal_inc.total_parse_failures, baseline_stats.total_parse_failures);

  // 3. Enabling OCR sets ocr_expanded = true: ocr_candidate.pdf is re-dispatched, .txt stays skipped.
  const IndexConfigSnapshot before_ocr = config_->CaptureSnapshot();
  config_->set_enable_embedded_image_ocr(true);
  const ConfigChangeSummary ocr_diff = DiffIndexConfig(before_ocr, config_->CaptureSnapshot());
  ASSERT_TRUE(ocr_diff.ocr_expanded);
  pipeline_->ApplyConfigChanges(ocr_diff, {});
  ASSERT_TRUE(WaitUntil([&]() { return !pipeline_->IsIndexing(); }));
  EXPECT_EQ(pipeline_->GetPhase(), OrchestratorPhase::kIdle);

  const PipelineStats after_ocr = pipeline_->GetStats();
  EXPECT_EQ(after_ocr.total_files_indexed, baseline_stats.total_files_indexed);
  EXPECT_EQ(after_ocr.total_parse_failures, baseline_stats.total_parse_failures + 1);
}

TEST_F(IndexStateMachineTest, PersistedIndexStateCrashRecoveryAndColdBoot) {
  InitPipeline();
  WriteFile(dir_a_ / "recover.txt", "crash_recovery_token");
  config_->SetIndexedDirectories({dir_a_.string()});
  config_->SetSupportedExtensions({"txt"});

  // 1. Simulate process crash mid-scan ('scanning' persisted in index_meta).
  ASSERT_TRUE(storage_->SetMetaValue("index_state", "scanning"));
  auto rebooted_scan_pipe = std::make_shared<IndexPipeline>(config_, worker_guard_, storage_);
  ASSERT_TRUE(rebooted_scan_pipe->Init());
  EXPECT_EQ(rebooted_scan_pipe->GetPersistedIndexState(), PersistedIndexState::kScanning);
  EXPECT_FALSE(rebooted_scan_pipe->HasIncompleteRebuild());

  // Clean scan heals 'scanning' -> 'ready'.
  ASSERT_EQ(rebooted_scan_pipe->PerformInitialScan(), 1u);
  EXPECT_EQ(rebooted_scan_pipe->GetPersistedIndexState(), PersistedIndexState::kReady);
  std::string state_val;
  ASSERT_TRUE(storage_->GetMetaValue("index_state", &state_val));
  EXPECT_EQ(state_val, "ready");
  rebooted_scan_pipe.reset();

  // 2. Simulate process crash mid-rebuild ('rebuilding_incomplete' persisted in index_meta).
  ASSERT_TRUE(storage_->SetMetaValue("index_state", "rebuilding_incomplete"));
  ASSERT_TRUE(storage_->SetMetaValue("rebuild_incomplete", "1"));
  auto rebooted_rebuild_pipe = std::make_shared<IndexPipeline>(config_, worker_guard_, storage_);
  ASSERT_TRUE(rebooted_rebuild_pipe->Init());
  EXPECT_EQ(rebooted_rebuild_pipe->GetPersistedIndexState(), PersistedIndexState::kRebuildingIncomplete);
  EXPECT_TRUE(rebooted_rebuild_pipe->HasIncompleteRebuild());

  // Clean background incremental scan heals 'rebuilding_incomplete' -> 'ready'.
  rebooted_rebuild_pipe->StartBackgroundTask(/*rebuild=*/false, /*force_incremental=*/true, {});
  ASSERT_TRUE(WaitUntil([&]() { return !rebooted_rebuild_pipe->IsIndexing(); }));
  EXPECT_EQ(rebooted_rebuild_pipe->GetPersistedIndexState(), PersistedIndexState::kReady);
  EXPECT_FALSE(rebooted_rebuild_pipe->HasIncompleteRebuild());
  ASSERT_TRUE(storage_->GetMetaValue("index_state", &state_val));
  EXPECT_EQ(state_val, "ready");
}

TEST_F(IndexStateMachineTest, SmallPdfIndexedAndFailureReasonsSurviveColdRestart) {
  InitPipeline();

  const std::string tiny_pdf = BuildTinyValidPdf("TinyPdfSearchableToken");
  ASSERT_LT(tiny_pdf.size(), 1024u);  // Regression check: < 1KB PDF must NOT be skipped by precheck!
  WriteFile(dir_a_ / "tiny_valid.pdf", tiny_pdf);
  WriteFile(dir_a_ / "broken_doc.pdf", "%PDF-1.4\ncorrupt_payload_without_xref\n%%EOF\n");
  WriteFile(dir_a_ / "note_TEST_TRIGGER_CRASH.txt", "triggers worker SIGSEGV");

  config_->SetIndexedDirectories({dir_a_.string()});
  config_->SetSupportedExtensions({"pdf", "txt"});

  const size_t indexed = pipeline_->PerformInitialScan();
  EXPECT_EQ(indexed, 1u);

  const auto hits = pipeline_->SearchFulltext("TinyPdfSearchableToken", 10);
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(hits[0].file_name, "tiny_valid.pdf");

  const auto summary = pipeline_->GetParseStatusSummary();
  EXPECT_EQ(summary.total_files, 3u);
  EXPECT_EQ(summary.ok_count, 1u);
  EXPECT_EQ(summary.crashed_count, 1u);
  EXPECT_EQ(summary.failed_count, 1u);

  const auto crash_issues = pipeline_->GetParseIssues(common::ParseStatus::kCrashed);
  ASSERT_EQ(crash_issues.size(), 1u);
  EXPECT_EQ(crash_issues[0].file_name, "note_TEST_TRIGGER_CRASH.txt");
  EXPECT_FALSE(crash_issues[0].reason.empty());

  const auto fail_issues = pipeline_->GetParseIssues(common::ParseStatus::kFailed);
  ASSERT_EQ(fail_issues.size(), 1u);
  EXPECT_EQ(fail_issues[0].file_name, "broken_doc.pdf");
  EXPECT_FALSE(fail_issues[0].reason.empty());

  // Cold restart on the same storage must preserve summary counts and reasons
  pipeline_.reset();
  auto rebooted = std::make_shared<IndexPipeline>(config_, worker_guard_, storage_);
  ASSERT_TRUE(rebooted->Init());
  const auto persisted_summary = rebooted->GetParseStatusSummary();
  EXPECT_EQ(persisted_summary.total_files, 3u);
  EXPECT_EQ(persisted_summary.ok_count, 1u);
  EXPECT_EQ(persisted_summary.crashed_count, 1u);
  EXPECT_EQ(persisted_summary.failed_count, 1u);
  EXPECT_EQ(rebooted->GetParseIssues(std::nullopt).size(), 2u);
}

TEST_F(IndexStateMachineTest, CollidingHashPathsDoNotBlockAndHeartbeatReportsSlowInFlight) {
  InitPipeline();

  // Construct two completely distinct file paths whose normalized hashes collide mod 64 (the old bucket count).
  const std::filesystem::path slow_path = dir_a_ / "slow_colliding_TEST_TRIGGER_HANG.txt";
  auto norm_path = [](std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
  };
  const size_t slow_bucket = std::hash<std::string>{}(norm_path(slow_path.string())) % 64;

  std::filesystem::path fast_path;
  for (int i = 0; i < 1000; ++i) {
    const auto cand = dir_a_ / ("fast_colliding_" + std::to_string(i) + ".txt");
    if (std::hash<std::string>{}(norm_path(cand.string())) % 64 == slow_bucket) {
      fast_path = cand;
      break;
    }
  }
  ASSERT_FALSE(fast_path.empty());

  WriteFile(slow_path, "hangs inside worker RPC");
  WriteFile(fast_path, "FastCollidingToken2026");

  config_->SetIndexedDirectories({dir_a_.string()});
  config_->SetSupportedExtensions({"txt"});

  std::mutex cb_mutex;
  bool fast_finished_while_slow_active = false;
  bool heartbeat_reported_slow = false;
  ActiveScanSnapshot observed_snapshot;
  std::condition_variable cb_cv;

  std::thread scan_thread([&]() {
    pipeline_->PerformInitialScan([&](size_t indexed, size_t total, const std::string &path) {
      std::lock_guard<std::mutex> lock(cb_mutex);
      if (indexed >= 1 && path.find("slow_colliding_TEST_TRIGGER_HANG") != std::string::npos) {
        heartbeat_reported_slow = true;
      }
      if (indexed >= 1) {
        fast_finished_while_slow_active = true;
      }
      cb_cv.notify_all();
    });
  });

  // 1. Even though slow_path and fast_path collide mod 64, fast_path MUST complete quickly on Worker 2,
  //    AND the 250ms stall heartbeat must report the active slow_path, AND GetActiveScanSnapshot must expose it.
  {
    std::unique_lock<std::mutex> lock(cb_mutex);
    ASSERT_TRUE(cb_cv.wait_for(lock, std::chrono::seconds(5),
                               [&]() { return fast_finished_while_slow_active && heartbeat_reported_slow; }));
  }

  observed_snapshot = pipeline_->GetActiveScanSnapshot();
  EXPECT_TRUE(observed_snapshot.active);
  EXPECT_EQ(observed_snapshot.total_files, 2u);
  EXPECT_EQ(observed_snapshot.indexed_count, 1u);
  EXPECT_EQ(observed_snapshot.workers.size(), 2u);
  bool found_slow_worker = false;
  for (const auto &ws : observed_snapshot.workers) {
    if (ws.active && norm_path(ws.file_path) == norm_path(slow_path.string())) {
      found_slow_worker = true;
    }
  }
  EXPECT_TRUE(found_slow_worker);

  // Stop scan & hung worker cleanly without waiting 60s timeout
  pipeline_->CancelScan();
  if (worker_guard_) {
    worker_guard_->Shutdown();
  }
  scan_thread.join();

  // After scan exits, GetActiveScanSnapshot must revert to inactive
  EXPECT_FALSE(pipeline_->GetActiveScanSnapshot().active);

  // fast_colliding file must already be searchable in storage
  const auto hits = pipeline_->SearchFulltext("FastCollidingToken2026", 10);
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(hits[0].file_path, norm_path(fast_path.string()));
}

TEST_F(IndexStateMachineTest, EmptyScanLeavesSnapshotInactiveAndSamePathSerializes) {
  InitPipeline();

  // 1. Empty directory scan (total_files == 0) completes cleanly without hanging or leaving active snapshot
  config_->SetIndexedDirectories({dir_b_.string()});
  config_->SetSupportedExtensions({"txt"});
  EXPECT_EQ(pipeline_->PerformInitialScan(), 0u);
  EXPECT_FALSE(pipeline_->GetActiveScanSnapshot().active);

  // 2. Concurrent initial scan + live watch event on the exact same normalized path must serialize cleanly
  const std::filesystem::path target = dir_b_ / "same_path_target.txt";
  WriteFile(target, "InitialVersionAlpha");
  EXPECT_EQ(pipeline_->PerformInitialScan(), 1u);

  WriteFile(target, "UpdatedVersionBeta");
  DebouncedEvent ev;
#ifdef _WIN32
  std::string win_variant = target.string();
  std::replace(win_variant.begin(), win_variant.end(), '/', '\\');
  ev.file_path = win_variant;
#else
  ev.file_path = target.string();
#endif
  ev.action = FileChangeAction::kModified;

  std::thread t_live([&]() { pipeline_->HandleFileChange(ev); });
  std::thread t_scan([&]() { pipeline_->PerformInitialScan(); });
  t_live.join();
  t_scan.join();

  pipeline_->FlushWriteQueue();
  const auto updated_hits = pipeline_->SearchFulltext("UpdatedVersionBeta", 10);
  EXPECT_EQ(updated_hits.size(), 1u);

  // 3. Empty scan AFTER a non-empty scan must return 0 (no stale active_scan_indexed_ carry-over)
  config_->SetIndexedDirectories({outside_dir_.string()});
  size_t empty_cb_indexed = 999;
  size_t empty_cb_total = 999;
  EXPECT_EQ(pipeline_->PerformInitialScan([&](size_t indexed, size_t total, const std::string &) {
    empty_cb_indexed = indexed;
    empty_cb_total = total;
  }),
            0u);
  EXPECT_EQ(empty_cb_indexed, 0u);
  EXPECT_EQ(empty_cb_total, 0u);
  EXPECT_FALSE(pipeline_->GetActiveScanSnapshot().active);
}

TEST_F(IndexStateMachineTest, ProgressReportsProcessedCountWhenFilesFail) {
  InitPipeline();

  WriteFile(dir_b_ / "valid.txt", "HealthyFileContentForProgress");
  WriteFile(dir_b_ / "corrupt.docx", "NOT_A_VALID_ZIP_ARCHIVE");

  config_->SetIndexedDirectories({dir_b_.string()});
  config_->SetSupportedExtensions({"txt", "docx"});

  size_t last_processed = 0;
  size_t last_total = 0;
  const size_t indexed = pipeline_->PerformInitialScan([&](size_t processed, size_t total, const std::string &) {
    last_processed = processed;
    last_total = total;
  });

  EXPECT_EQ(indexed, 1u);
  EXPECT_EQ(last_total, 2u);
  EXPECT_EQ(last_processed, 2u);
}

TEST_F(IndexStateMachineTest, WpsPresetExtensionsDefaultEnabled) {
  const auto defaults = IndexConfig::GetDefaultSupportedExtensions();
  EXPECT_TRUE(defaults.count("wps") > 0u);
  EXPECT_TRUE(defaults.count("et") > 0u);
  EXPECT_TRUE(defaults.count("dps") > 0u);
  EXPECT_TRUE(defaults.count("rtf") > 0u);

  IndexConfig cfg;
  EXPECT_TRUE(cfg.IsExtensionSupported("wps"));
  EXPECT_TRUE(cfg.IsExtensionSupported("et"));
  EXPECT_TRUE(cfg.IsExtensionSupported("dps"));
  EXPECT_TRUE(cfg.IsFileSupported("report.wps"));
  EXPECT_TRUE(cfg.IsFileSupported("sheet.et"));
  EXPECT_TRUE(cfg.IsFileSupported("slides.dps"));
}

TEST_F(IndexStateMachineTest, DerivativeOfficeWpsOdfExtensionsDefaultEnabled) {
  const auto defaults = IndexConfig::GetDefaultSupportedExtensions();
  const std::vector<std::string> derivative_exts = {
      "docm", "dotx", "dotm", "xlsm", "xltx", "xltm", "pptm", "ppsx", "ppsm", "potx", "potm", "dot",
      "xlt",  "pot",  "pps",  "ott",  "ots",  "otp",  "wpt",  "ett",  "dpt",  "eid",  "eis",  "eip",
      "ofd",  "xps",  "oxps", "cebx", "uof",  "uot",  "uott", "uos",  "uost", "uop",  "uopt",
  };
  IndexConfig cfg;
  for (const auto &ext : derivative_exts) {
    EXPECT_TRUE(defaults.count(ext) > 0u) << "Missing default ext: " << ext;
    EXPECT_TRUE(cfg.IsExtensionSupported(ext)) << "Config should support ext: " << ext;
    EXPECT_TRUE(cfg.IsFileSupported("sample." + ext)) << "File check failed for ." << ext;
    EXPECT_TRUE(common::IsOfficeDocumentExtension(ext)) << "Office doc helper missing: " << ext;
  }
}

}  // namespace
}  // namespace service
}  // namespace snowrevery
