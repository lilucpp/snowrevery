#include <atomic>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "common/resource_profile.h"
#include "common/snippet_highlighter.h"
#include "storage/storage_engine.h"
#include "tests/test_helper.h"

namespace {

std::string ReadFileBinary(const std::string &path) {
  std::ifstream file(path, std::ios::binary);
  if (!file.is_open()) return "";
  return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

}  // namespace

int main(int argc, char *argv[]) {
  std::cout << "========================================================\n";
  std::cout << "   Snowrevery 存储与检索底座独立实证 Demo (Phase 1)\n";
  std::cout << "   SQLite3MC (AES-128, kdf_iter=1) + FTS5 (Jieba) + Zstd\n";
  std::cout << "========================================================\n\n";

  const std::string db_path = snowrevery::test::GetTestTempPath("snowrevery_demo_encrypted.db").string();
  const std::string key = "Snowrevery_TopSecret_Passphrase_2026!";
  const std::string dict_dir = snowrevery::test::FindDictDir();

  // Clean up old demo db
  std::remove(db_path.c_str());
  std::remove((db_path + "-wal").c_str());
  std::remove((db_path + "-shm").c_str());

  snowrevery::storage::StorageEngine engine;

  // 1. Open and initialize encrypted database
  std::cout << "[Step 1] 打开并初始化加密数据库: " << db_path << "\n";
  auto t0 = std::chrono::high_resolution_clock::now();
  bool ok = engine.Open(db_path, key, dict_dir);
  auto t1 = std::chrono::high_resolution_clock::now();
  double init_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

  if (!ok) {
    std::cerr << "[-] 打开数据库失败: " << engine.GetLastError() << "\n";
    return 1;
  }
  std::cout << "[+] 加密数据库与 FTS5 分词器初始化成功! 耗时: " << std::fixed << std::setprecision(2) << init_ms
            << " ms\n\n";

  // 2. Index sample documents
  std::cout << "[Step 2] 索引测试文档数据集...\n";

  struct SampleDoc {
    int64_t id;
    std::string path;
    std::string name;
    std::string ext;
    std::string content;
  };

  std::vector<SampleDoc> samples = {
      {1, "/home/user/docs/项目总体架构设计.docx", "项目总体架构设计.docx", "docx",
       "Snowrevery 是一款基于 C++17 与 Qt5 "
       "构建的高性能跨平台桌面全文检索系统。"
       "采用三层多进程沙箱架构：GUI 前端、Service 主服务、Worker "
       "解析进程池。"
       "通信子系统采用 Cap'n Proto RPC 配合共享内存（SHM）实现零拷贝传输。"
       "存储层使用 SQLite3MultipleCiphers 进行 AES-128-CBC "
       "页级透明加密，并结合 FTS5 与 cppjieba 分词器。"
       "文档全文经 Zstandard (Zstd level 3) "
       "高效压缩存储，实现极小磁盘占用与毫秒级预览还原。"},
      {2, "/home/user/finance/2026年度预算与财务合同批复.pdf", "2026年度预算与财务合同批复.pdf", "pdf",
       "关于2026年度财务预算与合同签署的批复文件。\n"
       "发文字号：国发〔2026〕18号。各部门关于研发投入与硬件采购预算已获审核"
       "通过。\n"
       "重点支持桌面搜索与智能化办公软件开发，本期预算总计人民币壹仟贰佰万元"
       "整。"},
      {3, "/home/user/code/network_client.cpp", "network_client.cpp", "cpp",
       "#include <iostream>\n"
       "#include <capnp/message.h>\n"
       "// Network client implementation for Snowrevery desktop searcher\n"
       "int main() {\n"
       "    std::cout << \"Connecting to Snowrevery daemon via Unix Domain "
       "Socket...\" << std::endl;\n"
       "    return 0;\n"
       "}\n"}};

  // Construct a large doc (Doc 4) to test Zstd compression ratio & speed
  std::string large_content;
  large_content.reserve(500000);
  for (int i = 0; i < 1000; ++i) {
    large_content += "这是第 " + std::to_string(i) + " 段技术规范测试文档内容。";
    large_content +=
        "涵盖 SQLite3MC 页级加密、WAL 机制并发写入、FTS5 全文倒排索引以及 "
        "Zstd 压缩技术。\n";
    large_content += "void ExecuteTask_" + std::to_string(i) + "() { int status = 200; return; }\n";
  }

  samples.push_back({4, "/home/user/data/massive_specs.txt", "massive_specs.txt", "txt", large_content});

  for (const auto &doc : samples) {
    auto start = std::chrono::high_resolution_clock::now();
    bool idx_ok =
        engine.IndexDocument(doc.id, doc.path, doc.name, doc.ext, doc.content.size(), 1730000000, 2, doc.content);
    auto finish = std::chrono::high_resolution_clock::now();
    double cost_us = std::chrono::duration<double, std::micro>(finish - start).count();

    if (!idx_ok) {
      std::cerr << "[-] 索引文档 " << doc.name << " 失败: " << engine.GetLastError() << "\n";
      return 1;
    }

    std::cout << "    • 已索引: [" << doc.id << "] " << doc.name << " (原文: " << doc.content.size()
              << " 字节, 索引+压缩耗时: " << cost_us << " μs)\n";
  }
  std::cout << "[+] 文档批量索引完成!\n\n";

  // 3. Test Full-text Search with various Chinese and English queries
  std::cout << "[Step 3] 执行全文检索基准测试 (FTS5 + cppjieba)...\n";
  const std::vector<std::string> test_queries = {"Snowrevery", "财务预算", "\"Cap'n Proto\"", "SQLite3MultipleCiphers",
                                                 "架构",       "国发"};

  for (const auto &q : test_queries) {
    auto q_start = std::chrono::high_resolution_clock::now();
    auto hits = engine.Search(q, 10, 0);
    auto q_end = std::chrono::high_resolution_clock::now();
    double q_ms = std::chrono::duration<double, std::milli>(q_end - q_start).count();

    std::cout << "  🔍 查询: \"" << q << "\" -> 命中 " << hits.size() << " 篇, 耗时: " << std::fixed
              << std::setprecision(3) << q_ms << " ms\n";

    for (const auto &hit : hits) {
      std::string content;
      engine.GetDocumentContent(hit.doc_id, &content);
      std::string snip = snowrevery::common::SnippetHighlighter::GenerateSnippet(content, {q}, 80);
      std::cout << "     └─ [" << hit.file_name << "] (BM25评分: " << std::setprecision(4) << hit.rank << ")\n";
      std::cout << "        摘要: " << snip << "\n";
    }
  }
  std::cout << "\n";

  // 4. Test Zstd decompression throughput
  std::cout << "[Step 4] 测试 Zstd (Level 3) 原文解压吞吐量 (Doc 4: " << large_content.size() << " 字节)...\n";
  std::string decompressed;
  const int kTestRounds = 50;
  auto d_start = std::chrono::high_resolution_clock::now();
  for (int r = 0; r < kTestRounds; ++r) {
    bool d_ok = engine.GetDocumentContent(4, &decompressed);
    if (!d_ok || decompressed.size() != large_content.size()) {
      std::cerr << "[-] 解压数据校验失败!\n";
      return 1;
    }
  }
  auto d_end = std::chrono::high_resolution_clock::now();
  double total_d_ms = std::chrono::duration<double, std::milli>(d_end - d_start).count();
  double avg_d_ms = total_d_ms / kTestRounds;
  double mb_per_sec = (large_content.size() / 1048576.0) / (avg_d_ms / 1000.0);

  std::cout << "[+] 单次解压耗时: " << std::fixed << std::setprecision(3) << avg_d_ms << " ms\n";
  std::cout << "[+] 解压吞吐量: " << std::fixed << std::setprecision(2) << mb_per_sec << " MB/s (单核)\n\n";

  // 5. Verify physical encryption (read raw database file)
  std::cout << "[Step 5] 验证底层文件物理加密安全性 (检查裸二进制)...\n";
  engine.Close();  // Close DB and flush WAL to disk

  std::string raw_db = ReadFileBinary(db_path);
  std::cout << "    数据库裸文件大小: " << raw_db.size() << " 字节\n";

  const std::vector<std::string> leak_checks = {"财务预算", "项目总体架构设计", "壹仟贰佰万元整", "Snowrevery",
                                                "TopSecret"};

  bool leak_found = false;
  for (const auto &sensitive_word : leak_checks) {
    if (raw_db.find(sensitive_word) != std::string::npos) {
      std::cerr << "[-] 警告: 发现明文泄露: \"" << sensitive_word << "\" 在数据库文件中裸露!\n";
      leak_found = true;
    }
  }

  if (!leak_found) {
    std::cout << "[+] 安全验证通过: 裸数据库文件中 0 "
                 "明文泄露! AES-128 页级加密完全生效!\n\n";
  } else {
    std::cerr << "[-] 安全验证失败: 存在明文泄露!\n";
    return 1;
  }

  // 6. Test wrong passphrase authentication rejection
  std::cout << "[Step 6] 验证错误密码鉴权熔断...\n";
  snowrevery::storage::StorageEngine wrong_engine;
  bool wrong_ok = wrong_engine.Open(db_path, "Incorrect_Password_999", dict_dir);
  if (!wrong_ok) {
    std::cout << "[+] 鉴权熔断生效! 错误密码被成功拦截: " << wrong_engine.GetLastError() << "\n\n";
  } else {
    std::cerr << "[-] 错误密码居然成功打开了数据库!\n";
    return 1;
  }

  // 7. Reopen with correct key and re-verify
  std::cout << "[Step 7] 使用原正确密钥重新打开并验证数据持久性...\n";
  snowrevery::storage::StorageEngine valid_engine;
  bool reopen_ok = valid_engine.Open(db_path, key, dict_dir);
  if (!reopen_ok) {
    std::cerr << "[-] 重新打开失败: " << valid_engine.GetLastError() << "\n";
    return 1;
  }
  auto verified_hits = valid_engine.Search("财务预算", 10, 0);
  std::cout << "[+] 重新打开成功! 检索 \"财务预算\" 命中: " << verified_hits.size() << " 篇。\n";
  valid_engine.Close();

  // 8. Test explicit batch transactions, BulkMode, and FTS optimization
  std::cout << "[Step 8] 测试分批事务模式 (Batch Transactions)、BulkMode 与 FTS5 Optimize...\n";
  snowrevery::storage::StorageEngine batch_engine;
  assert(batch_engine.Open(db_path, key, dict_dir));
  assert(!batch_engine.IsInTransaction());
  assert(batch_engine.GetUncommittedCount() == 0);

  // Enable Bulk Mode & Begin batch transaction
  assert(batch_engine.SetBulkMode(true));
  assert(batch_engine.BeginTransaction());
  assert(batch_engine.IsInTransaction());

  for (int i = 100; i < 150; ++i) {
    std::string bname = "batch_doc_" + std::to_string(i) + ".txt";
    std::string bcontent = "分批测试文档内容 " + std::to_string(i) + " 包含关键词事务优化";
    assert(batch_engine.IndexDocument(i, "/path/" + bname, bname, "txt", bcontent.size(), 123456, 1, bcontent));
  }
  assert(batch_engine.GetUncommittedCount() == 50);

  // Commit batch
  assert(batch_engine.CommitTransaction());
  assert(!batch_engine.IsInTransaction());
  assert(batch_engine.GetUncommittedCount() == 0);

  // Verify search hits from batch
  auto batch_hits = batch_engine.Search("事务优化", 100, 0);
  assert(batch_hits.size() == 50);

  // Optimize FTS index and exit BulkMode (which automatically triggers CheckpointWal)
  assert(batch_engine.OptimizeFtsIndex());
  assert(batch_engine.SetBulkMode(false));
  assert(batch_engine.CheckpointWal());
  std::cout << "[+] 分批事务、BulkMode 吞吐与 FTS5 段就地优化验证通过 (50篇批量文档写入检索正常)!\n";
  batch_engine.Close();

  // 9. Test FEAT-001: Cascade DeleteDirectory & in-memory sync
  std::cout << "\n[Step 9] 验证 FEAT-001: 目录级联物理删除 (DeleteDirectory)...\n";
  snowrevery::storage::StorageEngine del_engine;
  if (!del_engine.Open(db_path, key, dict_dir)) {
    std::cerr << "[-] del_engine.Open 失败: " << del_engine.GetLastError() << "\n";
    return 1;
  }

  // Index 5 files in /test/project_retired/ and 5 files in /test/project_active/
  for (int i = 200; i < 205; ++i) {
    std::string p = "/test/project_retired/sub/file_" + std::to_string(i) + ".md";
    std::string c = "退休项目敏感合同与工程代码 " + std::to_string(i) + " 关键词物理销毁";
    if (!del_engine.IndexDocument(i, p, "file_" + std::to_string(i) + ".md", "md", c.size(), 123456, 1, c)) {
      std::cerr << "[-] IndexDocument 失败: " << del_engine.GetLastError() << "\n";
      return 1;
    }
  }
  for (int i = 205; i < 210; ++i) {
    std::string p = "/test/project_active/sub/file_" + std::to_string(i) + ".md";
    std::string c = "活跃项目常规文档与工程代码 " + std::to_string(i) + " 关键词物理销毁";
    if (!del_engine.IndexDocument(i, p, "file_" + std::to_string(i) + ".md", "md", c.size(), 123456, 1, c)) {
      std::cerr << "[-] IndexDocument 失败: " << del_engine.GetLastError() << "\n";
      return 1;
    }
  }

  // Pre-check search
  auto pre_hits = del_engine.Search("物理销毁", 20, 0);
  if (pre_hits.size() != 10) {
    std::cerr << "[-] pre_hits 期望 10 篇，实际: " << pre_hits.size() << "\n";
    return 1;
  }

  // Perform cascade delete of /test/project_retired
  std::vector<int64_t> deleted_ids;
  int64_t del_count = del_engine.DeleteDirectory("/test/project_retired", &deleted_ids);
  if (del_count != 5 || deleted_ids.size() != 5) {
    std::cerr << "[-] DeleteDirectory 期望删除 5 个文件，实际删除: " << del_count 
              << ", 错误原因: " << del_engine.GetLastError() << "\n";
    return 1;
  }

  // Post-check search: hits should drop to 5 (only active project remains)
  auto post_hits = del_engine.Search("物理销毁", 20, 0);
  if (post_hits.size() != 5) {
    std::cerr << "[-] 级联删除后检索期望剩余 5 篇，实际剩余: " << post_hits.size() << "\n";
    return 1;
  }
  for (const auto &item : post_hits) {
    if (item.file_path.find("/test/project_retired") != std::string::npos ||
        item.file_path.find("/test/project_active") == std::string::npos) {
      std::cerr << "[-] 发现未被清理的残留文件: " << item.file_path << "\n";
      return 1;
    }
  }

  // Non-existent directory returns 0
  std::vector<int64_t> empty_ids;
  assert(del_engine.DeleteDirectory("/test/non_existent_folder", &empty_ids) == 0);
  assert(empty_ids.empty());

  std::cout << "[+] FEAT-001 目录级联物理删除验证通过! (退休项目 5 个文件彻底物理销毁，活跃项目无误删)\n";
  del_engine.Close();

  // 10. Test Adaptive Incremental Vacuum & Space Reclamation
  std::cout << "\n[Step 10] 验证物理页面回收与碎片统计 (Incremental Vacuum)...\n";
  snowrevery::storage::StorageEngine vac_engine;
  if (!vac_engine.Open(db_path, key, dict_dir)) {
    std::cerr << "[-] vac_engine.Open 失败: " << vac_engine.GetLastError() << "\n";
    return 1;
  }
  snowrevery::storage::StorageFragmentation frag;
  if (!vac_engine.GetFragmentation(&frag)) {
    std::cerr << "[-] 获取数据库碎片统计失败: " << vac_engine.GetLastError() << "\n";
    return 1;
  }
  std::cout << "    [碎片统计] 总页数: " << frag.total_pages 
            << ", 空闲页: " << frag.free_pages 
            << ", 页大小: " << frag.page_size 
            << ", 碎片率: " << frag.frag_ratio * 100.0 << "%\n";
  if (frag.page_size <= 0 || frag.total_pages < 0) {
    std::cerr << "[-] 页面统计异常: page_size=" << frag.page_size << "\n";
    return 1;
  }

  // Execute incremental vacuum
  if (!vac_engine.IncrementalVacuum(100)) {
    std::cerr << "[-] IncrementalVacuum 执行失败: " << vac_engine.GetLastError() << "\n";
    return 1;
  }
  if (!vac_engine.CheckpointWal()) {
    std::cerr << "[-] CheckpointWal 执行失败: " << vac_engine.GetLastError() << "\n";
    return 1;
  }
  std::cout << "[+] IncrementalVacuum(100) 与 CheckpointWal() 验证通过!\n";
  vac_engine.Close();

  // 11. Test Concurrent Long Transaction & Search Stress (Lock Reentrancy Defense)
  std::cout << "\n[Step 11] 验证并发批事务与多线程检索竞态压力 (无死锁/重入锁防御)...\n";
  {
    snowrevery::storage::StorageEngine stress_engine;
    if (!stress_engine.Open(db_path, key, dict_dir)) {
      std::cerr << "[-] stress_engine.Open 失败: " << stress_engine.GetLastError() << "\n";
      return 1;
    }

    std::atomic<bool> stop_flag{false};
    std::atomic<uint64_t> read_ops{0};

    // 4 concurrent reader threads
    std::vector<std::thread> readers;
    for (int r = 0; r < 4; ++r) {
      readers.emplace_back([&stress_engine, &stop_flag, &read_ops]() {
        while (!stop_flag.load(std::memory_order_relaxed)) {
          int total_hits = 0;
          auto hits = stress_engine.Search("Snowrevery", 5, 0, "", &total_hits);
          (void)hits;
          snowrevery::storage::StorageFragmentation f;
          stress_engine.GetFragmentation(&f);
          read_ops.fetch_add(1, std::memory_order_relaxed);
          std::this_thread::yield();
        }
      });
    }

    // 1 writer executing multiple batch transactions
    for (int batch = 0; batch < 5; ++batch) {
      assert(stress_engine.BeginTransaction());
      for (int i = 0; i < 20; ++i) {
        int64_t doc_id = 90000 + batch * 100 + i;
        std::string fname = "stress_doc_" + std::to_string(doc_id) + ".txt";
        std::string fpath = "/test/stress/" + fname;
        std::string body = "Snowrevery 并发压力测试正文内容与倒排索引写入验证，批次: " + std::to_string(batch);
        bool idx_ok = stress_engine.IndexDocument(doc_id, fpath, fname, "txt", body.size(), 1700000000, 1, body);
        assert(idx_ok);
        (void)idx_ok;
      }
      assert(stress_engine.CommitTransaction());
    }

    stop_flag.store(true, std::memory_order_release);
    for (auto &t : readers) {
      t.join();
    }

    std::cout << "  [+] 并发压力测试通过! 5 批次写事务 + 4 读线程并发完成 " << read_ops.load()
              << " 次查询 (零死锁/零异常)!\n";
    stress_engine.Close();
  }

  // 12. Test ResourceProfile Switching, Bulk Mode Shrink & ClearAll WAL Truncation
  std::cout << "\n[Step 12] 验证资源模式切换、批量写模式收缩与 ClearAll WAL 物理截断...\n";
  {
    snowrevery::storage::StorageEngine prof_engine;
    prof_engine.SetResourceProfile(snowrevery::common::ResourceProfile::kLowWrite);
    if (!prof_engine.Open(db_path, key, dict_dir)) {
      std::cerr << "[-] prof_engine.Open 失败: " << prof_engine.GetLastError() << "\n";
      return 1;
    }

    assert(prof_engine.SetBulkMode(true));
    assert(prof_engine.BeginTransaction());
    const std::string body1 = "ResourceProfile 回归测试文档与 WAL 清空验证内容";
    assert(prof_engine.IndexDocument(990001, "/tmp/prof_check.txt", "prof_check.txt", "txt", body1.size(), 1700000001,
                                     1, body1));
    assert(prof_engine.CommitTransaction());
    assert(prof_engine.SetBulkMode(false));

    // Runtime switch back to LowMemory while open
    prof_engine.SetResourceProfile(snowrevery::common::ResourceProfile::kLowMemory);
    auto found = prof_engine.Search("回归测试", 5, 0);
    assert(!found.empty());

    // ClearAll must truncate WAL to zero and allow clean subsequent indexing
    assert(prof_engine.ClearAll());
    const std::string wal_path = db_path + "-wal";
    if (std::filesystem::exists(wal_path)) {
      assert(std::filesystem::file_size(wal_path) == 0);
    }
    assert(prof_engine.Search("回归测试", 5, 0).empty());

    const std::string body2 = "清空后重建索引文档可用性验证";
    assert(prof_engine.IndexDocument(990002, "/tmp/prof_after_clear.txt", "prof_after_clear.txt", "txt", body2.size(),
                                     1700000002, 1, body2));
    assert(!prof_engine.Search("重建索引", 5, 0).empty());
    prof_engine.Close();
    std::cout << "  [+] ResourceProfile 切换、SetBulkMode(false) 内存收缩及 ClearAll WAL 截断验证通过!\n";
  }

  std::cout << "\n========================================================\n";
  std::cout << "🎉 所有验证项全部通过! Phase 1 存储与检索底座验证圆满成功!\n";
  std::cout << "========================================================\n";
  return 0;
}
