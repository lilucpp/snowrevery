#include <archive.h>
#include <archive_entry.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/encoding_utils.h"
#include "common/format_categories.h"
#include "common/parse_status.h"
#include "service/index_config.h"
#include "service/index_pipeline.h"
#include "service/worker_guard.h"
#include "storage/storage_engine.h"
#include "subprocess.h"
#include "tests/test_helper.h"
#include "worker/archive_reader.h"
#include "worker/l2_office_parser.h"
#include "worker/parser_registry.h"

namespace {

void WriteBinaryFile(const std::filesystem::path &path, const std::string &content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
}

std::string RunPythonScript(const std::string &script) {
  const std::filesystem::path tmp = snowrevery::test::GetTestTempPath("gen_archive_script.py");
  WriteBinaryFile(tmp, script);
  const std::string tmp_utf8 = tmp.string();
  const char *argv[] = {"python3", tmp_utf8.c_str(), nullptr};
  subprocess_s proc{};
  int rc = -1;
  if (subprocess_create(
          argv,
          subprocess_option_inherit_environment | subprocess_option_search_user_path | subprocess_option_no_window,
          &proc) == 0) {
    int exit_code = -1;
    if (subprocess_join(&proc, &exit_code) == 0) {
      rc = exit_code;
    }
    subprocess_destroy(&proc);
  }
  std::error_code ec;
  std::filesystem::remove(tmp, ec);
  return rc == 0 ? "" : ("python3 failed rc=" + std::to_string(rc));
}

class ArchiveReaderIntegrationTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto stamp = std::to_string(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
    root_ = snowrevery::test::GetTestTempPath("snowrevery_arch_test_" + stamp);
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
    std::filesystem::create_directories(root_);
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  std::filesystem::path root_;
};

TEST_F(ArchiveReaderIntegrationTest, ExtractsAllSupportedFormatsAndNestedContainers) {
  const std::string py = R"PY(
import bz2, gzip, lzma, os, subprocess, tarfile, zipfile
root = r""")PY" + root_.string() +
                         R"PY("""

def write_tar(path, mode, arc_name, data):
    raw_src = os.path.join(root, "_tmp_src.bin")
    with open(raw_src, "wb") as f:
        f.write(data)
    with tarfile.open(path, mode) as tf:
        tf.add(raw_src, arcname=arc_name)
    os.remove(raw_src)

# 1. ZIP with Chinese names + unselected ext + oversized ext
with zipfile.ZipFile(os.path.join(root, "sample.zip"), "w", zipfile.ZIP_DEFLATED) as zf:
    zf.writestr("中文目录/合同正文.txt", "SnowreveryArchiveZipToken 中文归档".encode("utf-8"))
    zf.writestr("ignored.exe", b"MZ\x90\x00skip_me")
    zf.writestr("oversized.txt", b"X" * 4096)

# 2. TAR / TGZ / TBZ2 / TXZ
write_tar(os.path.join(root, "sample.tar"), "w", "notes.txt", b"TarTokenAlpha")
write_tar(os.path.join(root, "sample.tgz"), "w:gz", "sub/notes.md", b"TgzTokenBeta")
write_tar(os.path.join(root, "sample.tbz2"), "w:bz2", "notes.txt", b"Tbz2TokenGamma")
write_tar(os.path.join(root, "sample.txz"), "w:xz", "notes.txt", b"TxzTokenDelta")

# 3. Single-file GZ / BZ2 / XZ / LZMA
with gzip.open(os.path.join(root, "single.txt.gz"), "wb") as f:
    f.write(b"SingleGzTokenOne")
with open(os.path.join(root, "single.txt.bz2"), "wb") as f:
    f.write(bz2.compress(b"SingleBz2TokenTwo"))
with open(os.path.join(root, "single.txt.xz"), "wb") as f:
    f.write(lzma.compress(b"SingleXzTokenThree", format=lzma.FORMAT_XZ))
with open(os.path.join(root, "single.txt.lzma"), "wb") as f:
    f.write(lzma.compress(b"SingleLzmaTokenFour", format=lzma.FORMAT_ALONE))

# 4. 3-layer nested: inner.7z (if 7z exists) -> mid.tar.gz -> outer.zip
deep_leaf = os.path.join(root, "deep_leaf.txt")
with open(deep_leaf, "wb") as f:
    f.write(b"Nested3LayerTokenDeep")
inner_7z = os.path.join(root, "inner.7z")
subprocess.check_call(["7z", "a", "-y", inner_7z, deep_leaf], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
mid_tgz = os.path.join(root, "mid.tar.gz")
with tarfile.open(mid_tgz, "w:gz") as tf:
    tf.add(inner_7z, arcname="inner.7z")
with zipfile.ZipFile(os.path.join(root, "nested_3layer.zip"), "w") as zf:
    zf.write(mid_tgz, arcname="layer1/mid.tar.gz")
    zf.writestr("top.txt", b"TopLevelAlongsideNested")
)PY";
  ASSERT_EQ(RunPythonScript(py), "");

  snowrevery::worker::ArchiveReader reader;
  snowrevery::worker::ArchiveExtractOptions opts;
  opts.enabled_exts = {"txt", "md"};
  opts.max_entry_bytes = 2048;

  struct Case {
    std::string file;
    std::string expected_substr;
    bool expect_skipped_large = false;
  };
  const std::vector<Case> cases = {
      {"sample.zip", "SnowreveryArchiveZipToken", true},
      {"sample.tar", "TarTokenAlpha", false},
      {"sample.tgz", "TgzTokenBeta", false},
      {"sample.tbz2", "Tbz2TokenGamma", false},
      {"sample.txz", "TxzTokenDelta", false},
      {"single.txt.gz", "SingleGzTokenOne", false},
      {"single.txt.bz2", "SingleBz2TokenTwo", false},
      {"single.txt.xz", "SingleXzTokenThree", false},
      {"single.txt.lzma", "SingleLzmaTokenFour", false},
      {"nested_3layer.zip", "Nested3LayerTokenDeep", false},
  };

  for (const auto &c : cases) {
    bool found_expected = false;
    bool saw_skipped_large = false;
    bool saw_ignored_exe = false;
    std::string err;
    const std::string arch_path = (root_ / c.file).string();
    EXPECT_TRUE(reader.Extract(
        arch_path, opts,
        [&](const snowrevery::worker::ArchiveItem &item) {
          if (item.ext == "exe") {
            saw_ignored_exe = true;
          }
          if (item.event == snowrevery::worker::ArchiveItemEvent::kSkippedTooLarge) {
            saw_skipped_large = true;
          }
          if (item.event == snowrevery::worker::ArchiveItemEvent::kData && item.raw_data != nullptr) {
            std::string body(item.raw_data, item.raw_size);
            if (body.find(c.expected_substr) != std::string::npos) {
              found_expected = true;
            }
          }
          return true;
        },
        &err))
        << "Failed for " << c.file << ": " << err;
    EXPECT_TRUE(found_expected) << "Missing payload in " << c.file;
    EXPECT_FALSE(saw_ignored_exe) << "Selected filter leaked .exe in " << c.file;
    EXPECT_EQ(saw_skipped_large, c.expect_skipped_large) << "Large skip mismatch in " << c.file;
  }
}

TEST_F(ArchiveReaderIntegrationTest, DetectsEncryptedZipEntryCleanly) {
  const std::filesystem::path src = root_ / "secret.txt";
  WriteBinaryFile(src, "TopSecretPayload");
  const std::filesystem::path enc_zip = root_ / "encrypted.zip";
  const std::string py = R"PY(
import subprocess
subprocess.check_call(
    ["7z", "a", "-y", "-tzip", "-pSnowreveryPass123", r")PY" +
                         enc_zip.generic_string() + R"PY(", r")PY" + src.generic_string() +
                         R"PY("],
    stdout=subprocess.DEVNULL,
    stderr=subprocess.DEVNULL,
)
)PY";
  ASSERT_EQ(RunPythonScript(py), "");

  snowrevery::worker::ArchiveReader reader;
  snowrevery::worker::ArchiveExtractOptions opts;
  opts.enabled_exts = {"txt"};

  bool saw_encrypted = false;
  std::string err;
  reader.Extract(
      enc_zip.string(), opts,
      [&](const snowrevery::worker::ArchiveItem &item) {
        if (item.event == snowrevery::worker::ArchiveItemEvent::kEncrypted) {
          saw_encrypted = true;
        }
        return true;
      },
      &err);
  EXPECT_TRUE(saw_encrypted);
}

TEST_F(ArchiveReaderIntegrationTest, WorkerGuardUnpackerIsIndependentOfSingleParserPoolAndIsolatesFailures) {
  const std::string py = R"PY(
import zipfile, os
root = r""")PY" + root_.string() +
                         R"PY("""
with zipfile.ZipFile(os.path.join(root, "mixed.zip"), "w") as zf:
    zf.writestr("bad.pdf", b"%PDF-1.4 CORRUPTED_GARBAGE_WITHOUT_XREF_OR_EOF")
    zf.writestr("TEST_TRIGGER_CRASH_leaf.txt", b"Triggers SIGSEGV in parser worker")
    zf.writestr("good.txt", b"GoodArchiveSiblingToken")
)PY";
  ASSERT_EQ(RunPythonScript(py), "");

  snowrevery::service::WorkerGuard guard;
  ASSERT_TRUE(guard.Init(snowrevery::test::FindWorkerBin(), /*worker_count=*/1, /*timeout_ms=*/5000));

  snowrevery::service::ArchiveExtractTask task;
  task.archive_path = (root_ / "mixed.zip").string();
  task.enabled_exts = {"pdf", "txt"};
  task.max_entry_bytes = 1024 * 1024;
  task.idle_heartbeat_timeout_ms = 5000;

  bool parsed_good = false;
  bool saw_bad_pdf_failure = false;
  bool saw_leaf_crash_isolated = false;
  snowrevery::service::ArchiveExtractResult extract_res;
  ASSERT_TRUE(guard.ExecuteArchiveStream(
      task,
      [&](snowrevery::service::ArchiveStreamItem &&item) {
        EXPECT_EQ(guard.worker_count(), 1u);
        if (item.event != snowrevery::service::ArchiveStreamEvent::kData) {
          return true;
        }
        snowrevery::service::ParseTask parse_task;
        parse_task.doc_id =
            (item.ext == "pdf") ? 101 : ((item.file_name.find("CRASH") != std::string::npos) ? 103 : 102);
        parse_task.file_path = item.virtual_path;
        parse_task.ext = item.ext;
        parse_task.parse_level = 1;
        parse_task.timeout_ms = 5000;
        parse_task.raw_bytes = std::make_shared<const std::string>(std::move(item.raw_bytes));

        snowrevery::service::ParseTaskResult parse_res;
        EXPECT_TRUE(guard.ExecuteTask(parse_task, &parse_res));
        if (item.ext == "pdf" && parse_res.status != snowrevery::service::TaskStatus::kSuccess) {
          saw_bad_pdf_failure = true;
        }
        if (item.file_name.find("TEST_TRIGGER_CRASH") != std::string::npos &&
            parse_res.status == snowrevery::service::TaskStatus::kCrashed) {
          saw_leaf_crash_isolated = true;
        }
        if (item.file_name == "good.txt" && parse_res.status == snowrevery::service::TaskStatus::kSuccess &&
            parse_res.extracted_text.find("GoodArchiveSiblingToken") != std::string::npos) {
          parsed_good = true;
        }
        return true;
      },
      &extract_res));

  EXPECT_EQ(extract_res.status, snowrevery::service::TaskStatus::kSuccess) << "msg=" << extract_res.error_message;
  EXPECT_TRUE(saw_bad_pdf_failure);
  EXPECT_TRUE(saw_leaf_crash_isolated);
  EXPECT_TRUE(parsed_good);
  guard.Shutdown();
}

TEST_F(ArchiveReaderIntegrationTest, EndToEndOrchestratorLifecycleSearchUpdateDeleteAndConfigPrune) {
  const std::filesystem::path docs_dir = root_ / "docs";
  const std::filesystem::path db_path = root_ / "archive_e2e.db";
  std::filesystem::create_directories(docs_dir);

  const std::string py_create = R"PY(
import tarfile, zipfile, os
docs = r""")PY" + docs_dir.string() +
                                R"PY("""
with tarfile.open(os.path.join(docs, "_inner.tar.gz"), "w:gz") as tf:
    p = os.path.join(docs, "_leaf.txt")
    with open(p, "wb") as f:
        f.write(b"AlphaArchiveDeepLeafToken_2026 nested archive body\n")
    tf.add(p, arcname="sub/contract_alpha.txt")
    os.remove(p)

with zipfile.ZipFile(os.path.join(docs, "bundle.zip"), "w", zipfile.ZIP_DEFLATED) as zf:
    zf.write(os.path.join(docs, "_inner.tar.gz"), arcname="nested/inner.tar.gz")
    zf.writestr("top_notes.md", b"TopMarkdownArchiveToken\n")
    zf.writestr("oversized_leaf.txt", b"OversizedArchiveLeafShouldBeSkipped " * 40)
    zf.writestr("padding.bin", os.urandom(2048))
os.remove(os.path.join(docs, "_inner.tar.gz"))
)PY";
  ASSERT_EQ(RunPythonScript(py_create), "");
  ASSERT_GT(std::filesystem::file_size(docs_dir / "bundle.zip"), 1500u);

  auto storage = std::make_shared<snowrevery::storage::StorageEngine>();
  ASSERT_TRUE(storage->Open(db_path.string(), "Snowrevery_Archive_E2E_Pass!", snowrevery::test::FindDictDir()));

  auto guard = std::make_shared<snowrevery::service::WorkerGuard>();
  ASSERT_TRUE(guard->Init(snowrevery::test::FindWorkerBin(), 2, 5000));

  auto config = std::make_shared<snowrevery::service::IndexConfig>();
  config->SetIndexedDirectories({docs_dir.string()});
  // Container file (~2KB+) exceeds max_file_size (600B) and MUST still be traversed;
  // oversized_leaf.txt (>600B) MUST be skipped; contract_alpha.txt (~50B) MUST be indexed.
  config->set_max_file_size(600);

  auto exts_set = config->GetSupportedExtensions();
  for (const auto &aext : snowrevery::common::GetSupportedArchiveExtensions()) {
    exts_set.insert(aext);
  }
  std::vector<std::string> enabled_exts(exts_set.begin(), exts_set.end());
  config->SetSupportedExtensions(enabled_exts);

  auto pipeline = std::make_shared<snowrevery::service::IndexPipeline>(config, guard, storage);
  ASSERT_TRUE(pipeline->Init());

  pipeline->PerformInitialScan();
  pipeline->FlushWriteQueue();

  // 1. Fulltext search hits nested leaf and returns host container_path; oversized leaf is NOT content-indexed!
  const auto ft_hits = pipeline->SearchFulltext("AlphaArchiveDeepLeafToken_2026", 10, 0);
  ASSERT_EQ(ft_hits.size(), 1u);
  EXPECT_EQ(ft_hits[0].file_name, "contract_alpha.txt");
  EXPECT_EQ(ft_hits[0].container_path, (docs_dir / "bundle.zip").generic_string());
  EXPECT_TRUE(pipeline->SearchFulltext("OversizedArchiveLeafShouldBeSkipped", 10, 0).empty());
  EXPECT_EQ(storage->GetParseStatusSummary().failed_count, 0u);
  EXPECT_TRUE(storage->GetParseIssues().empty());

  // 2. Filename search hits both leaf (with container_path) and container bundle.zip itself (empty container_path)!
  const auto leaf_name_hits = pipeline->SearchFilename("contract_alpha", 10, 0);
  ASSERT_EQ(leaf_name_hits.size(), 1u);
  EXPECT_EQ(leaf_name_hits[0].container_path, (docs_dir / "bundle.zip").generic_string());

  const auto hybrid_hits = pipeline->search_coordinator()->SearchHybrid("AlphaArchiveDeepLeafToken_2026", 10, 0);
  ASSERT_EQ(hybrid_hits.size(), 1u);
  EXPECT_EQ(hybrid_hits[0].container_path, (docs_dir / "bundle.zip").generic_string());

  const auto zip_name_hits = pipeline->SearchFilename("bundle.zip", 10, 0);
  ASSERT_EQ(zip_name_hits.size(), 1u);
  EXPECT_TRUE(zip_name_hits[0].container_path.empty());

  // 3. Re-running PerformInitialScan invokes SweepOfflineDeletedFiles and MUST preserve archive children!
  pipeline->PerformInitialScan();
  pipeline->FlushWriteQueue();
  EXPECT_EQ(pipeline->SearchFulltext("AlphaArchiveDeepLeafToken_2026", 10, 0).size(), 1u);

  // 4. Modify bundle.zip: remove contract_alpha.txt & add contract_beta.txt -> re-index cleans stale child!
  const std::string py_update = R"PY(
import zipfile, os
docs = r""")PY" + docs_dir.string() +
                                R"PY("""
with zipfile.ZipFile(os.path.join(docs, "bundle.zip"), "w", zipfile.ZIP_DEFLATED) as zf:
    zf.writestr("contract_beta.txt", b"BetaUpdatedArchiveLeafToken_2026")
)PY";
  ASSERT_EQ(RunPythonScript(py_update), "");
  std::filesystem::last_write_time(docs_dir / "bundle.zip",
                                   std::filesystem::file_time_type::clock::now() + std::chrono::seconds(2));

  pipeline->PerformInitialScan();
  pipeline->FlushWriteQueue();
  EXPECT_TRUE(pipeline->SearchFulltext("AlphaArchiveDeepLeafToken_2026", 10, 0).empty());
  const auto beta_hits = pipeline->SearchFulltext("BetaUpdatedArchiveLeafToken_2026", 10, 0);
  ASSERT_EQ(beta_hits.size(), 1u);
  EXPECT_EQ(beta_hits[0].container_path, (docs_dir / "bundle.zip").generic_string());

  // 5. Disable archive extensions and prune -> removes both bundle.zip and its children!
  for (const auto &aext : snowrevery::common::GetSupportedArchiveExtensions()) {
    exts_set.erase(aext);
  }
  config->SetSupportedExtensions(std::vector<std::string>(exts_set.begin(), exts_set.end()));
  const auto stats_before_prune = pipeline->GetStats();
  const size_t pruned_count = pipeline->PruneStaleEntriesByConfig();
  EXPECT_GE(pruned_count, 2u);
  EXPECT_EQ(pipeline->GetStats().total_files_deleted, stats_before_prune.total_files_deleted + pruned_count);
  EXPECT_TRUE(pipeline->SearchFulltext("BetaUpdatedArchiveLeafToken_2026", 10, 0).empty());
  EXPECT_TRUE(pipeline->SearchFilename("bundle.zip", 10, 0).empty());
  EXPECT_TRUE(storage->ListArchiveContainers().empty());

  guard->Shutdown();
  storage->Close();
}

TEST_F(ArchiveReaderIntegrationTest, MigratesLegacyFilesTableMissingParentId) {
  const std::filesystem::path work_dir = snowrevery::test::GetTestTempPath("legacy_schema_upgrade");
  std::filesystem::remove_all(work_dir);
  std::filesystem::create_directories(work_dir);
  const std::filesystem::path db_path = work_dir / "legacy.db";

  const std::string py =
      "import sqlite3\n"
      "conn = sqlite3.connect(r'" +
      db_path.string() +
      "')\n"
      "conn.executescript('''\n"
      "  CREATE TABLE files (\n"
      "    doc_id INTEGER PRIMARY KEY,\n"
      "    file_name TEXT NOT NULL,\n"
      "    file_path TEXT NOT NULL UNIQUE,\n"
      "    ext TEXT NOT NULL,\n"
      "    file_size INTEGER NOT NULL DEFAULT 0,\n"
      "    mtime INTEGER NOT NULL DEFAULT 0,\n"
      "    parse_level INTEGER NOT NULL DEFAULT 0,\n"
      "    parse_stat INTEGER NOT NULL DEFAULT 0\n"
      "  );\n"
      "  CREATE TABLE doc_contents (doc_id INTEGER PRIMARY KEY, raw_size INTEGER NOT NULL, "
      "summary TEXT, zstd_body BLOB NOT NULL);\n"
      "  CREATE TABLE ext_stats (ext TEXT PRIMARY KEY NOT NULL, active_count INTEGER NOT NULL DEFAULT 0);\n"
      "  CREATE TABLE index_meta (key TEXT PRIMARY KEY NOT NULL, value TEXT NOT NULL);\n"
      "  INSERT INTO files (doc_id, file_name, file_path, ext, file_size, mtime, parse_level, parse_stat) "
      "VALUES (42, 'old.txt', '/tmp/old.txt', 'txt', 10, 100, 1, 1);\n"
      "''')\n"
      "conn.commit()\n"
      "conn.close()\n";
  ASSERT_EQ(RunPythonScript(py), "");

  auto storage = std::make_shared<snowrevery::storage::StorageEngine>();
  ASSERT_TRUE(storage->Open(db_path.string(), "", snowrevery::test::FindDictDir())) << storage->GetLastError();

  snowrevery::storage::ArchiveContainerMeta meta;
  meta.container_id = 7001;
  meta.container_path = "/tmp/migrated.zip";
  meta.file_size = 512;
  meta.mtime = 1000;
  meta.status = static_cast<int>(snowrevery::common::ParseStatus::kOk);
  meta.item_count = 1;
  ASSERT_TRUE(storage->UpsertArchiveContainer(meta));

  snowrevery::storage::DocumentIndexEntry child;
  child.doc_id = 7002;
  child.parent_id = 7001;
  child.file_path = "/tmp/migrated.zip!/inside.txt";
  child.file_name = "inside.txt";
  child.ext = "txt";
  child.file_size = 24;
  child.mtime = 1000;
  child.parse_level = 1;
  child.utf8_content = "LegacyMigrationArchiveToken_2026";
  child.parse_stat = static_cast<int>(snowrevery::common::ParseStatus::kOk);
  ASSERT_TRUE(storage->IndexDocument(child));

  const auto parent_map = storage->GetContainerPathsByDocIds({7002, 42});
  ASSERT_EQ(parent_map.size(), 1u);
  EXPECT_EQ(parent_map.at(7002), "/tmp/migrated.zip");

  storage->Close();
  std::filesystem::remove_all(work_dir);
}

TEST_F(ArchiveReaderIntegrationTest, ReindexesInterruptedArchiveWithUnknownStatus) {
  const std::filesystem::path work_dir = snowrevery::test::GetTestTempPath("cancelled_archive_rescan");
  std::filesystem::remove_all(work_dir);
  const std::filesystem::path docs_dir = work_dir / "docs";
  std::filesystem::create_directories(docs_dir);

  const std::string py =
      "import os, zipfile\n"
      "docs = r'" +
      docs_dir.string() +
      "'\n"
      "with zipfile.ZipFile(os.path.join(docs, 'partial.zip'), 'w', zipfile.ZIP_DEFLATED) as zf:\n"
      "    zf.writestr('recovered.txt', b'RecoveredCancelledArchiveToken_2026')\n";
  ASSERT_EQ(RunPythonScript(py), "");

  const std::string db_path = (work_dir / "index.db").string();
  auto storage = std::make_shared<snowrevery::storage::StorageEngine>();
  ASSERT_TRUE(storage->Open(db_path, "", snowrevery::test::FindDictDir())) << storage->GetLastError();

  auto config = std::make_shared<snowrevery::service::IndexConfig>();
  config->SetIndexedDirectories({docs_dir.string()});
  config->SetSupportedExtensions({"txt", "zip"});

  auto guard = std::make_shared<snowrevery::service::WorkerGuard>();
  ASSERT_TRUE(guard->Init(snowrevery::test::FindWorkerBin(), 1, 15000));

  auto pipeline = std::make_shared<snowrevery::service::IndexPipeline>(config, guard, storage);
  ASSERT_TRUE(pipeline->Init());

  // Seed container row with kUnknown (0) at matching size/mtime, simulating an aborted mid-archive scan.
  const std::filesystem::path archive_path = docs_dir / "partial.zip";
  uint64_t fsize = 0;
  int64_t fmtime = 0;
  ASSERT_TRUE(snowrevery::common::EncodingUtils::GetFileStat(archive_path.string(), &fsize, &fmtime));
  snowrevery::storage::ArchiveContainerMeta partial_meta;
  partial_meta.container_id = snowrevery::service::IndexPipeline::GenerateDocId(archive_path.generic_string());
  partial_meta.container_path = archive_path.generic_string();
  partial_meta.file_size = fsize;
  partial_meta.mtime = fmtime;
  partial_meta.status = static_cast<int>(snowrevery::common::ParseStatus::kUnknown);
  partial_meta.item_count = 0;
  ASSERT_TRUE(storage->UpsertArchiveContainer(partial_meta));

  pipeline->PerformInitialScan();
  pipeline->FlushWriteQueue();

  const auto hits = pipeline->SearchFulltext("RecoveredCancelledArchiveToken_2026", 10, 0);
  ASSERT_EQ(hits.size(), 1u);
  snowrevery::storage::ArchiveContainerMeta updated_meta;
  ASSERT_TRUE(storage->GetArchiveContainerMeta(partial_meta.container_id, &updated_meta));
  EXPECT_EQ(updated_meta.status, static_cast<int>(snowrevery::common::ParseStatus::kOk));
  EXPECT_EQ(updated_meta.item_count, 1);

  guard->Shutdown();
  storage->Close();
  std::filesystem::remove_all(work_dir);
}

TEST_F(ArchiveReaderIntegrationTest, StreamsArchiveLeafLargerThan64MiBWithoutError) {
  const std::filesystem::path work_dir = snowrevery::test::GetTestTempPath("chunked_over_64mib");
  std::filesystem::remove_all(work_dir);
  const std::filesystem::path docs_dir = work_dir / "docs";
  std::filesystem::create_directories(docs_dir);

  const std::string py =
      "import os, zipfile\n"
      "docs = r'" +
      docs_dir.string() +
      "'\n"
      "huge_html = b'<div data=\"' + (b'A' * (68 * 1024 * 1024)) + "
      "b'\">Over64MiBChunkedArchiveLeafToken_2026</div>\\n'\n"
      "too_big_html = b'<div data=\"' + (b'B' * (85 * 1024 * 1024)) + b'\">TooBigLeafShouldBeSkippedToken</div>\\n'\n"
      "with zipfile.ZipFile(os.path.join(docs, 'large_leaves.zip'), 'w', zipfile.ZIP_DEFLATED) as zf:\n"
      "    zf.writestr('big_ok.html', huge_html)\n"
      "    zf.writestr('too_big.html', too_big_html)\n";
  ASSERT_EQ(RunPythonScript(py), "");

  const std::string db_path = (work_dir / "index.db").string();
  auto storage = std::make_shared<snowrevery::storage::StorageEngine>();
  ASSERT_TRUE(storage->Open(db_path, "", snowrevery::test::FindDictDir())) << storage->GetLastError();

  auto config = std::make_shared<snowrevery::service::IndexConfig>();
  config->SetIndexedDirectories({docs_dir.string()});
  config->SetSupportedExtensions({"html", "txt", "zip"});
  config->set_max_file_size(80ULL * 1024ULL * 1024ULL);

  auto guard = std::make_shared<snowrevery::service::WorkerGuard>();
  ASSERT_TRUE(guard->Init(snowrevery::test::FindWorkerBin(), 1, 30000));

  auto pipeline = std::make_shared<snowrevery::service::IndexPipeline>(config, guard, storage);
  ASSERT_TRUE(pipeline->Init());

  pipeline->PerformInitialScan();
  pipeline->FlushWriteQueue();

  const auto hits = pipeline->SearchFulltext("Over64MiBChunkedArchiveLeafToken_2026", 10, 0);
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(hits[0].file_name, "big_ok.html");
  EXPECT_GT(hits[0].file_size, 64ULL * 1024ULL * 1024ULL);
  EXPECT_TRUE(pipeline->SearchFulltext("TooBigLeafShouldBeSkippedToken", 10, 0).empty());
  EXPECT_EQ(storage->GetParseStatusSummary().failed_count, 0u);
  EXPECT_TRUE(storage->GetParseIssues().empty());

  // Also verify > 64 MiB extracted text returning from Worker via chunked TextStreamReceiver.
  auto big_txt = std::make_shared<std::string>(66ULL * 1024ULL * 1024ULL, 'C');
  snowrevery::service::ParseTask big_task{99001, "/virtual/big_out.txt", "txt", 1, 30000, big_txt};
  snowrevery::service::ParseTaskResult big_res;
  ASSERT_TRUE(guard->ExecuteTask(big_task, &big_res));
  EXPECT_EQ(big_res.status, snowrevery::service::TaskStatus::kSuccess) << big_res.error_message;
  EXPECT_EQ(big_res.extracted_text.size(), 66ULL * 1024ULL * 1024ULL);
  EXPECT_GT(big_res.stream_chunk_count, 256u);

  guard->Shutdown();
  storage->Close();
  std::filesystem::remove_all(work_dir);
}

TEST_F(ArchiveReaderIntegrationTest, InspectsRealTestDatasetIfPresent) {
  const std::filesystem::path dataset_dir = "test_dataset";
  if (!std::filesystem::exists(dataset_dir) || !std::filesystem::is_directory(dataset_dir)) {
    GTEST_SKIP() << "test_dataset directory not present";
  }

  snowrevery::worker::ArchiveReader reader;
  snowrevery::worker::ArchiveExtractOptions opts;
  opts.enabled_exts = {"txt", "md", "doc", "docx", "pdf", "xlsx", "pptx"};

  size_t found_archives = 0;
  for (const auto &entry : std::filesystem::recursive_directory_iterator(dataset_dir)) {
    if (!entry.is_regular_file()) continue;
    std::string ext = entry.path().extension().string();
    if (!ext.empty() && ext.front() == '.') ext.erase(0, 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    if (!snowrevery::common::IsSupportedArchiveExtension(ext)) continue;
    ++found_archives;
    reader.Extract(entry.path().string(), opts, [](const snowrevery::worker::ArchiveItem &) { return true; });
  }
  if (found_archives == 0) {
    GTEST_SKIP() << "No archive fixtures inside test_dataset";
  }
}

TEST_F(ArchiveReaderIntegrationTest, SupportsAliasArchivesOptionalPackagesAndOfdInRawStream) {
  const auto defaults = snowrevery::common::GetDefaultSupportedExtensions();
  for (const char *opt : {"jar", "war", "ear", "a", "ar"}) {
    EXPECT_TRUE(snowrevery::common::IsSupportedArchiveExtension(opt));
    EXPECT_TRUE(snowrevery::common::IsOptionalArchiveExtension(opt));
    EXPECT_EQ(defaults.count(opt), 0u) << "Optional archive should be disabled by default: " << opt;
  }
  for (const char *reg : {"iso", "tbz", "bz", "tlz", "lz", "tzma", "z"}) {
    EXPECT_TRUE(snowrevery::common::IsSupportedArchiveExtension(reg));
    EXPECT_FALSE(snowrevery::common::IsOptionalArchiveExtension(reg));
  }

  const std::string py = R"PY(
import bz2, io, lzma, os, tarfile, zipfile

root = r""")PY" + root_.string() +
                         R"PY("""

def make_tar_bytes(arcname, content):
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w") as tf:
        info = tarfile.TarInfo(name=arcname)
        info.size = len(content)
        tf.addfile(info, io.BytesIO(content))
    return buf.getvalue()

def write_file(name, data):
    with open(os.path.join(root, name), "wb") as f:
        f.write(data)

# 1. Alias tar archives: .tbz, .tar.bz, .tzma
write_file("alias.tbz", bz2.compress(make_tar_bytes("tbz_doc.txt", b"TbzAliasToken2026")))
write_file("alias.tar.bz", bz2.compress(make_tar_bytes("tarbz_doc.txt", b"TarBzAliasToken2026")))
write_file("alias.tzma", lzma.compress(make_tar_bytes("tzma_doc.txt", b"TzmaAliasToken2026"), format=lzma.FORMAT_ALONE))

# 2. Unix ar archives (.ar and .a)
def make_ar(arcname, payload):
    hdr_name = (arcname[:15] + "/").encode("ascii").ljust(16, b" ")
    hdr = hdr_name + b"0           0     0     100644  " + f"{len(payload):<10d}".encode("ascii") + b"`\n"
    out = b"!<arch>\n" + hdr + payload
    if len(payload) % 2 == 1:
        out += b"\n"
    return out

write_file("libsample.a", make_ar("a_doc.txt", b"ArLibToken2026"))
write_file("pkg.ar", make_ar("ar_doc.txt", b"ArPkgToken2026"))

# 3. Java archives (.jar, .war, .ear) nested inside outer bundle.zip
def make_zip_bytes(arcname, payload):
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as zf:
        zf.writestr(arcname, payload)
    return buf.getvalue()

with zipfile.ZipFile(os.path.join(root, "outer_bundle.zip"), "w", zipfile.ZIP_DEFLATED) as zf:
    zf.writestr("app.jar", make_zip_bytes("jar_note.txt", b"JarOptionalToken2026"))
    zf.writestr("web.war", make_zip_bytes("war_note.txt", b"WarOptionalToken2026"))
    zf.writestr("ent.ear", make_zip_bytes("ear_note.txt", b"EarOptionalToken2026"))
    zf.writestr("inner.a", make_ar("nested_a.txt", b"NestedArLibToken2026"))
    zf.writestr("inner.tbz", bz2.compress(make_tar_bytes("nested_tbz.txt", b"NestedTbzToken2026")))
)PY";
  ASSERT_EQ(RunPythonScript(py), "");

  snowrevery::worker::ArchiveReader reader;

  // Verify alias containers (.tbz, .tar.bz, .tzma) work out-of-the-box
  {
    snowrevery::worker::ArchiveExtractOptions opts;
    opts.enabled_exts = {"txt"};
    const std::vector<std::pair<std::string, std::string>> alias_cases = {
        {"alias.tbz", "TbzAliasToken2026"},
        {"alias.tar.bz", "TarBzAliasToken2026"},
        {"alias.tzma", "TzmaAliasToken2026"},
    };
    for (const auto &c : alias_cases) {
      std::string combined;
      std::string err;
      EXPECT_TRUE(reader.Extract((root_ / c.first).string(), opts,
                                 [&](const snowrevery::worker::ArchiveItem &item) {
                                   if (item.event == snowrevery::worker::ArchiveItemEvent::kData && item.raw_data) {
                                     combined.append(item.raw_data, item.raw_size);
                                   }
                                   return true;
                                 },
                                 &err))
          << c.first << ": " << err;
      EXPECT_NE(combined.find(c.second), std::string::npos) << c.first;
    }
  }

  // Verify optional gating: outer_bundle.zip skips .jar/.war/.ear/.a when disabled, unpacks when enabled
  {
    snowrevery::worker::ArchiveExtractOptions opts_disabled;
    opts_disabled.enabled_exts = {"txt"};
    std::string body_disabled;
    ASSERT_TRUE(reader.Extract((root_ / "outer_bundle.zip").string(), opts_disabled,
                               [&](const snowrevery::worker::ArchiveItem &item) {
                                 if (item.event == snowrevery::worker::ArchiveItemEvent::kData && item.raw_data) {
                                   body_disabled.append(item.raw_data, item.raw_size);
                                 }
                                 return true;
                               }));
    EXPECT_NE(body_disabled.find("NestedTbzToken2026"), std::string::npos);
    EXPECT_EQ(body_disabled.find("JarOptionalToken2026"), std::string::npos);
    EXPECT_EQ(body_disabled.find("WarOptionalToken2026"), std::string::npos);
    EXPECT_EQ(body_disabled.find("EarOptionalToken2026"), std::string::npos);
    EXPECT_EQ(body_disabled.find("NestedArLibToken2026"), std::string::npos);

    snowrevery::worker::ArchiveExtractOptions opts_enabled;
    opts_enabled.enabled_exts = {"txt", "jar", "war", "ear", "a", "ar"};
    std::string body_enabled;
    ASSERT_TRUE(reader.Extract((root_ / "outer_bundle.zip").string(), opts_enabled,
                               [&](const snowrevery::worker::ArchiveItem &item) {
                                 if (item.event == snowrevery::worker::ArchiveItemEvent::kData && item.raw_data) {
                                   body_enabled.append(item.raw_data, item.raw_size);
                                 }
                                 return true;
                               }));
    EXPECT_NE(body_enabled.find("NestedTbzToken2026"), std::string::npos);
    EXPECT_NE(body_enabled.find("JarOptionalToken2026"), std::string::npos);
    EXPECT_NE(body_enabled.find("WarOptionalToken2026"), std::string::npos);
    EXPECT_NE(body_enabled.find("EarOptionalToken2026"), std::string::npos);
    EXPECT_NE(body_enabled.find("NestedArLibToken2026"), std::string::npos);
  }

  // Verify top-level .a and .ar extract cleanly when enabled
  for (const auto &c : std::vector<std::pair<std::string, std::string>>{{"libsample.a", "ArLibToken2026"},
                                                                        {"pkg.ar", "ArPkgToken2026"}}) {
    snowrevery::worker::ArchiveExtractOptions opts;
    opts.enabled_exts = {"txt", "a", "ar"};
    std::string body;
    ASSERT_TRUE(reader.Extract((root_ / c.first).string(), opts, [&](const snowrevery::worker::ArchiveItem &item) {
      if (item.event == snowrevery::worker::ArchiveItemEvent::kData && item.raw_data) {
        body.append(item.raw_data, item.raw_size);
      }
      return true;
    }));
    EXPECT_NE(body.find(c.second), std::string::npos) << c.first;
  }

  // Build a completely self-contained multi-layer archive matrix via libarchive (no external private fixtures):
  // synthetic_matrix.tar.gz -> mid.7z -> inner.zip -> base.tar -> 25 regular + 5 optional formats + boundary cases
  {
    enum class MemFmt { kTar, kZip, k7z, kIso, kAr, kRaw };
    enum class MemFlt { kNone, kGzip, kBzip2, kXz, kLzma, kLzip, kCompress };

    auto build_mem = [](MemFmt fmt, MemFlt flt, const std::vector<std::pair<std::string, std::string>> &entries) {
      struct archive *a = archive_write_new();
      EXPECT_NE(a, nullptr);
      switch (flt) {
        case MemFlt::kNone:
          EXPECT_EQ(archive_write_add_filter_none(a), ARCHIVE_OK);
          break;
        case MemFlt::kGzip:
          EXPECT_EQ(archive_write_add_filter_gzip(a), ARCHIVE_OK);
          break;
        case MemFlt::kBzip2:
          EXPECT_EQ(archive_write_add_filter_bzip2(a), ARCHIVE_OK);
          break;
        case MemFlt::kXz:
          EXPECT_EQ(archive_write_add_filter_xz(a), ARCHIVE_OK);
          break;
        case MemFlt::kLzma:
          EXPECT_EQ(archive_write_add_filter_lzma(a), ARCHIVE_OK);
          break;
        case MemFlt::kLzip:
          EXPECT_EQ(archive_write_add_filter_lzip(a), ARCHIVE_OK);
          break;
        case MemFlt::kCompress:
          EXPECT_EQ(archive_write_add_filter_compress(a), ARCHIVE_OK);
          break;
      }
      switch (fmt) {
        case MemFmt::kTar:
          EXPECT_EQ(archive_write_set_format_pax_restricted(a), ARCHIVE_OK);
          break;
        case MemFmt::kZip:
          EXPECT_EQ(archive_write_set_format_zip(a), ARCHIVE_OK);
          break;
        case MemFmt::k7z:
          EXPECT_EQ(archive_write_set_format_7zip(a), ARCHIVE_OK);
          break;
        case MemFmt::kIso:
          EXPECT_EQ(archive_write_set_format_iso9660(a), ARCHIVE_OK);
          break;
        case MemFmt::kAr:
          EXPECT_EQ(archive_write_set_format_ar_svr4(a), ARCHIVE_OK);
          break;
        case MemFmt::kRaw:
          EXPECT_EQ(archive_write_set_format_raw(a), ARCHIVE_OK);
          break;
      }

      std::vector<char> buf(1024u * 1024u);
      size_t used = 0;
      EXPECT_EQ(archive_write_open_memory(a, buf.data(), buf.size(), &used), ARCHIVE_OK);
      for (const auto &kv : entries) {
        struct archive_entry *e = archive_entry_new();
        archive_entry_set_pathname(e, kv.first.c_str());
        archive_entry_set_size(e, static_cast<la_int64_t>(kv.second.size()));
        archive_entry_set_filetype(e, AE_IFREG);
        archive_entry_set_perm(e, 0644);
        EXPECT_EQ(archive_write_header(a, e), ARCHIVE_OK);
        if (!kv.second.empty()) {
          EXPECT_EQ(archive_write_data(a, kv.second.data(), kv.second.size()),
                    static_cast<la_ssize_t>(kv.second.size()));
        }
        archive_entry_free(e);
      }
      EXPECT_EQ(archive_write_close(a), ARCHIVE_OK);
      EXPECT_EQ(archive_write_free(a), ARCHIVE_OK);
      return std::string(buf.data(), used);
    };

    std::vector<std::pair<std::string, std::string>> base_entries;
    std::vector<std::string> expected_regular_tokens;
    std::vector<std::string> expected_optional_tokens;

    auto add_reg = [&](const std::string &name, MemFmt fmt, MemFlt flt) {
      const std::string token = "MatrixToken_" + name + "_End";
      if (fmt == MemFmt::kTar && flt == MemFlt::kNone && name == "empty.tar") {
        base_entries.emplace_back(name, build_mem(fmt, flt, {}));
        return;
      }
      base_entries.emplace_back(name, build_mem(fmt, flt, {{"leaf_" + name + ".txt", token}}));
      expected_regular_tokens.push_back(token);
    };

    add_reg("t.zip", MemFmt::kZip, MemFlt::kNone);
    add_reg("t.tar", MemFmt::kTar, MemFlt::kNone);
    add_reg("t.7z", MemFmt::k7z, MemFlt::kNone);
    {
      const std::string tok = "MatrixToken_t.tar.7z_End";
      const std::string inner_tar = build_mem(MemFmt::kTar, MemFlt::kNone, {{"leaf_tar7z.txt", tok}});
      base_entries.emplace_back("t.tar.7z", build_mem(MemFmt::k7z, MemFlt::kNone, {{"inner.tar", inner_tar}}));
      expected_regular_tokens.push_back(tok);
    }
    add_reg("t.gz", MemFmt::kRaw, MemFlt::kGzip);
    add_reg("t.tgz", MemFmt::kTar, MemFlt::kGzip);
    add_reg("t.tar.gz", MemFmt::kTar, MemFlt::kGzip);
    add_reg("t.bz2", MemFmt::kRaw, MemFlt::kBzip2);
    add_reg("t.tbz2", MemFmt::kTar, MemFlt::kBzip2);
    add_reg("t.tar.bz2", MemFmt::kTar, MemFlt::kBzip2);
    add_reg("t.bz", MemFmt::kRaw, MemFlt::kBzip2);
    add_reg("t.tbz", MemFmt::kTar, MemFlt::kBzip2);
    add_reg("t.tar.bz", MemFmt::kTar, MemFlt::kBzip2);
    add_reg("t.xz", MemFmt::kRaw, MemFlt::kXz);
    add_reg("t.txz", MemFmt::kTar, MemFlt::kXz);
    add_reg("t.tar.xz", MemFmt::kTar, MemFlt::kXz);
    add_reg("t.lzma", MemFmt::kRaw, MemFlt::kLzma);
    add_reg("t.tar.lzma", MemFmt::kTar, MemFlt::kLzma);
    add_reg("t.tzma", MemFmt::kTar, MemFlt::kLzma);
    add_reg("t.lz", MemFmt::kRaw, MemFlt::kLzip);
    add_reg("t.tar.lz", MemFmt::kTar, MemFlt::kLzip);
    add_reg("t.tlz", MemFmt::kTar, MemFlt::kLzip);
    add_reg("t.Z", MemFmt::kRaw, MemFlt::kCompress);
    add_reg("t.tar.Z", MemFmt::kTar, MemFlt::kCompress);
    add_reg("UPPER.TBZ", MemFmt::kTar, MemFlt::kBzip2);
    add_reg("t.iso", MemFmt::kIso, MemFlt::kNone);
    add_reg("empty.tar", MemFmt::kTar, MemFlt::kNone);

    // Raw .gz holding invalid .Z magic header (max-bits 0x00) -> must NOT recurse or crash
    const std::string bad_z_payload("\x1F\x9D\x00\x50\x01\x02", 6);
    base_entries.emplace_back("bad_z_magic.gz", build_mem(MemFmt::kRaw, MemFlt::kGzip, {{"data", bad_z_payload}}));

    // Optional package & Unix ar formats
    for (const auto &opt : std::vector<std::pair<std::string, MemFmt>>{{"t.jar", MemFmt::kZip},
                                                                       {"t.war", MemFmt::kZip},
                                                                       {"t.ear", MemFmt::kZip},
                                                                       {"t.a", MemFmt::kAr},
                                                                       {"t.ar", MemFmt::kAr}}) {
      const std::string tok = "OptionalToken_" + opt.first + "_End";
      base_entries.emplace_back(opt.first, build_mem(opt.second, MemFlt::kNone, {{"opt_" + opt.first + ".txt", tok}}));
      expected_optional_tokens.push_back(tok);
    }

    const std::string base_tar = build_mem(MemFmt::kTar, MemFlt::kNone, base_entries);
    const std::string inner_zip = build_mem(MemFmt::kZip, MemFlt::kNone, {{"base.tar", base_tar}});
    const std::string mid_7z = build_mem(MemFmt::k7z, MemFlt::kNone, {{"inner.zip", inner_zip}});
    const std::string outer_tgz = build_mem(MemFmt::kTar, MemFlt::kGzip, {{"mid.7z", mid_7z}});
    const std::filesystem::path matrix_path = root_ / "synthetic_matrix.tar.gz";
    WriteBinaryFile(matrix_path, outer_tgz);

    // 1. Default regular archive scan: extracts all 25 regular archive variants, skips all 5 optional formats
    snowrevery::worker::ArchiveExtractOptions opts_reg;
    opts_reg.enabled_exts = {"txt"};
    std::string reg_body;
    ASSERT_TRUE(reader.Extract(matrix_path.string(), opts_reg, [&](const snowrevery::worker::ArchiveItem &item) {
      if (item.event == snowrevery::worker::ArchiveItemEvent::kData && item.raw_data) {
        reg_body.append(item.raw_data, item.raw_size);
      }
      return true;
    }));
    for (const auto &tok : expected_regular_tokens) {
      EXPECT_NE(reg_body.find(tok), std::string::npos) << "Missing regular token: " << tok;
    }
    for (const auto &tok : expected_optional_tokens) {
      EXPECT_EQ(reg_body.find(tok), std::string::npos) << "Optional token leaked while disabled: " << tok;
    }

    // 2. With optional archive formats enabled: extracts all 25 regular + 5 optional = 30 payloads
    snowrevery::worker::ArchiveExtractOptions opts_all;
    opts_all.enabled_exts = {"txt", "jar", "war", "ear", "a", "ar"};
    std::string all_body;
    ASSERT_TRUE(reader.Extract(matrix_path.string(), opts_all, [&](const snowrevery::worker::ArchiveItem &item) {
      if (item.event == snowrevery::worker::ArchiveItemEvent::kData && item.raw_data) {
        all_body.append(item.raw_data, item.raw_size);
      }
      return true;
    }));
    for (const auto &tok : expected_regular_tokens) {
      EXPECT_NE(all_body.find(tok), std::string::npos) << "Missing regular token (all): " << tok;
    }
    for (const auto &tok : expected_optional_tokens) {
      EXPECT_NE(all_body.find(tok), std::string::npos) << "Missing optional token (all): " << tok;
    }
  }

  // Verify default max_depth == 10 allows 10-layer nesting and stops before 12th layer
  {
    snowrevery::worker::ArchiveExtractOptions default_opts;
    EXPECT_EQ(default_opts.max_depth, 10);
    default_opts.enabled_exts = {"txt"};

    const std::string py_depth = R"PY(
import io, os, zipfile

root = r""")PY" + root_.string() +
                                 R"PY("""

def wrap_zip(inner_name, inner_bytes, extra_txt_name=None, extra_txt_body=None):
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as zf:
        zf.writestr(inner_name, inner_bytes)
        if extra_txt_name:
            zf.writestr(extra_txt_name, extra_txt_body)
    return buf.getvalue()

# Build 12 nested zip layers (layer1.zip -> ... -> layer12.zip):
# layer12.txt sits inside layer 12 (depth 11, exceeds max_depth=10); layer10.txt sits inside layer 10 (depth 9).
data = wrap_zip("layer12.txt", b"TooDeepLayer12Token")
for lv in range(11, 0, -1):
    if lv == 10:
        data = wrap_zip(f"layer{lv+1}.zip", data, "layer10.txt", b"Layer10ReachableToken")
    else:
        data = wrap_zip(f"layer{lv+1}.zip", data)

with open(os.path.join(root, "nested_12layers.zip"), "wb") as f:
    f.write(data)
)PY";
    ASSERT_EQ(RunPythonScript(py_depth), "");

    std::string collected;
    ASSERT_TRUE(reader.Extract((root_ / "nested_12layers.zip").string(), default_opts,
                               [&](const snowrevery::worker::ArchiveItem &item) {
                                 if (item.event == snowrevery::worker::ArchiveItemEvent::kData && item.raw_data) {
                                   collected.append(item.raw_data, item.raw_size);
                                 }
                                 return true;
                               }));
    EXPECT_NE(collected.find("Layer10ReachableToken"), std::string::npos);
    EXPECT_EQ(collected.find("TooDeepLayer12Token"), std::string::npos);
  }
}

TEST_F(ArchiveReaderIntegrationTest, ExtractFromBufferAndOfficeEmbeddedBz2) {
  enum class BufFmt { kZip, kRaw };
  enum class BufFlt { kNone, kBzip2 };

  auto build_mem = [](BufFmt fmt, BufFlt flt, const std::vector<std::pair<std::string, std::string>> &entries) {
    struct archive *a = archive_write_new();
    EXPECT_NE(a, nullptr);
    if (flt == BufFlt::kBzip2) {
      EXPECT_EQ(archive_write_add_filter_bzip2(a), ARCHIVE_OK);
    }
    if (fmt == BufFmt::kZip) {
      EXPECT_EQ(archive_write_set_format_zip(a), ARCHIVE_OK);
    } else {
      EXPECT_EQ(archive_write_set_format_raw(a), ARCHIVE_OK);
    }
    std::vector<char> buf(512U * 1024U);
    size_t used = 0;
    EXPECT_EQ(archive_write_open_memory(a, buf.data(), buf.size(), &used), ARCHIVE_OK);
    for (const auto &kv : entries) {
      struct archive_entry *e = archive_entry_new();
      archive_entry_set_pathname(e, kv.first.c_str());
      archive_entry_set_size(e, static_cast<la_int64_t>(kv.second.size()));
      archive_entry_set_filetype(e, AE_IFREG);
      archive_entry_set_perm(e, 0644);
      EXPECT_EQ(archive_write_header(a, e), ARCHIVE_OK);
      if (!kv.second.empty()) {
        EXPECT_EQ(archive_write_data(a, kv.second.data(), kv.second.size()), static_cast<la_ssize_t>(kv.second.size()));
      }
      archive_entry_free(e);
    }
    EXPECT_EQ(archive_write_close(a), ARCHIVE_OK);
    EXPECT_EQ(archive_write_free(a), ARCHIVE_OK);
    return std::string(buf.data(), used);
  };

  snowrevery::worker::ArchiveReader reader;
  snowrevery::worker::ArchiveExtractOptions opts;
  opts.enabled_exts = {"txt", "docx"};

  // 1. Invalid argument guard
  std::string err_msg;
  EXPECT_FALSE(reader.ExtractFromBuffer(
      nullptr, 0, "empty", "", opts, [](const snowrevery::worker::ArchiveItem &) { return true; }, &err_msg));
  EXPECT_FALSE(err_msg.empty());

  // 2. Unnamed raw .bz2 buffer with empty container_ext & extensionless virtual_path -> sniffed as bz2 automatically
  const std::string bz2_txt = build_mem(BufFmt::kRaw, BufFlt::kBzip2, {{"payload", "UnnamedBz2StreamToken2026"}});
  std::string sniffed_collected;
  std::string bz2_err;
  ASSERT_TRUE(reader.ExtractFromBuffer(
      bz2_txt.data(), bz2_txt.size(), "ole_stream", "", opts,
      [&](const snowrevery::worker::ArchiveItem &item) {
        if (item.event == snowrevery::worker::ArchiveItemEvent::kData && item.raw_data) {
          sniffed_collected.append(item.raw_data, item.raw_size);
        }
        return true;
      },
      &bz2_err))
      << bz2_err;
  EXPECT_NE(sniffed_collected.find("UnnamedBz2StreamToken2026"), std::string::npos);

  // 3. Optional .jar gating inside a container applies equally to ExtractFromBuffer
  const std::string jar_inner = build_mem(BufFmt::kZip, BufFlt::kNone, {{"app.txt", "JarHiddenToken2026"}});
  const std::string jar_wrapper = build_mem(BufFmt::kZip, BufFlt::kNone, {{"plugin.jar", jar_inner}});
  std::string jar_disabled;
  ASSERT_TRUE(reader.ExtractFromBuffer(jar_wrapper.data(), jar_wrapper.size(), "wrapper.zip", "zip", opts,
                                       [&](const snowrevery::worker::ArchiveItem &item) {
                                         if (item.event == snowrevery::worker::ArchiveItemEvent::kData &&
                                             item.raw_data) {
                                           jar_disabled.append(item.raw_data, item.raw_size);
                                         }
                                         return true;
                                       }));
  EXPECT_EQ(jar_disabled.find("JarHiddenToken2026"), std::string::npos);

  auto opts_with_jar = opts;
  opts_with_jar.enabled_exts.insert("jar");
  std::string jar_enabled;
  ASSERT_TRUE(reader.ExtractFromBuffer(jar_wrapper.data(), jar_wrapper.size(), "wrapper.zip", "zip", opts_with_jar,
                                       [&](const snowrevery::worker::ArchiveItem &item) {
                                         if (item.event == snowrevery::worker::ArchiveItemEvent::kData &&
                                             item.raw_data) {
                                           jar_enabled.append(item.raw_data, item.raw_size);
                                         }
                                         return true;
                                       }));
  EXPECT_NE(jar_enabled.find("JarHiddenToken2026"), std::string::npos);

  // 4. End-to-end ParserRegistry::ParseDocument on DOCX embedding .bz2(inner.docx) + .zip(inner.txt)
  const std::string inner_docx = build_mem(
      BufFmt::kZip, BufFlt::kNone,
      {{"[Content_Types].xml",
        R"(<?xml version="1.0"?><Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"/>)"},
       {"word/document.xml",
        R"(<?xml version="1.0"?><w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:body><w:p><w:r><w:t>NestedBz2InnerDocxToken2026</w:t></w:r></w:p></w:body></w:document>)"}});
  const std::string inner_bz2 = build_mem(BufFmt::kRaw, BufFlt::kBzip2, {{"data", inner_docx}});
  const std::string outer_docx = build_mem(
      BufFmt::kZip, BufFlt::kNone,
      {{"[Content_Types].xml",
        R"(<?xml version="1.0"?><Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"/>)"},
       {"word/document.xml",
        R"(<?xml version="1.0"?><w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:body><w:p><w:r><w:t>OuterBz2DocxHost2026</w:t></w:r></w:p></w:body></w:document>)"},
       {"word/embeddings/embed1.bz2", inner_bz2}});
  const std::filesystem::path docx_path = root_ / "outer_with_bz2.docx";
  WriteBinaryFile(docx_path, outer_docx);

  const bool prev_embed = snowrevery::worker::L2OfficeParser::parse_embedded_files();
  snowrevery::worker::L2OfficeParser::SetParseEmbeddedFiles(true);
  auto registry = snowrevery::worker::ParserRegistry::CreateDefaultRegistry();
  ASSERT_NE(registry, nullptr);
  snowrevery::worker::ParseContext ctx;
  ctx.file_path = docx_path.string();
  ctx.ext = "docx";
  ctx.file_size = outer_docx.size();
  ctx.timeout_ms = 15000;
  snowrevery::worker::ExtractedDocument out_doc;
  EXPECT_TRUE(registry->ParseDocument(ctx, &out_doc));
  snowrevery::worker::L2OfficeParser::SetParseEmbeddedFiles(prev_embed);
  EXPECT_EQ(out_doc.outcome, snowrevery::worker::ParseOutcome::kOk);
  EXPECT_NE(out_doc.utf8_text.find("OuterBz2DocxHost2026"), std::string::npos);
  EXPECT_NE(out_doc.utf8_text.find("NestedBz2InnerDocxToken2026"), std::string::npos);
}

}  // namespace
