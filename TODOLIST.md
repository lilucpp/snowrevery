# Snowrevery 需求特性跟踪与优先级排期矩阵 (RTM & Backlog)

> **文档版本**: v1.2.0  
> **设计方法**: Karl Wiegers 分析型需求优先级模型与 Gherkin 验收准则体系  
> **优先级计算公式**: $\text{Score} = \frac{V \times 2 + P}{C + R}$  
> （其中 $V$=相对价值, $P$=缺失惩罚, $C$=实现成本, $R$=技术风险，评分区间 1~9）

---

## 一、 待办特性清单与量化优先级矩阵 (Backlog Matrix)

| 特性代号 | 特性名称 | 相对价值 ($V$) | 缺失惩罚 ($P$) | 实现成本 ($C$) | 技术风险 ($R$) | 综合优先级评分 | 优先级等级 | 当前状态 |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **FEAT-001** | **移除索引目录联动清理底层索引库** | 8 | 8 | 3 | 2 | **4.8** | **P0 (极高)** | 已完成 (已验证) |
| **FEAT-002** | **设置界面提供“自定义分词词典”可视化管理** | 6 | 4 | 4 | 2 | **2.6** | **P1 (中高)** | 已完成 (已验证) |
| **FEAT-006** | **数据库密钥硬件绑定与一机一密零感知自动化** | 8 | 5 | 3 | 2 | **3.6** | **P1 (高优)** | 已完成 (已验证) |
| **FEAT-007** | **引入 SQLiteCpp 现代 C++ 包装库重构底层 SQLite3 裸 C 接口** | 7 | 4 | 5 | 3 | **2.3** | **P1 (中高)** | 已完成 (已验证) |
| **FEAT-008** | **独立 Headless 命令行工具 (snowrevery-cli) 与 Unix 流支持** | 8 | 6 | 4 | 2 | **3.7** | **P1 (高优)** | 已完成 (已验证) |
| **FEAT-009** | **Cap'n Proto 256KB 流式分片传输与零磁盘 Spill 现代化 IPC** | 8 | 7 | 4 | 3 | **3.3** | **P1 (高优)** | 已完成 (已验证) |
| **FEAT-010** | **IStorageEngine 角色接口隔离 (ISP) 与 O(1) 冷启动流式游标** | 8 | 6 | 3 | 2 | **4.4** | **P0 (极高)** | 已完成 (已验证) |
| **FEAT-011** | **IndexOrchestrator 上帝类领域解耦与挂载死循环防护** | 7 | 6 | 4 | 3 | **2.9** | **P1 (中高)** | 已完成 (已验证) |
| **FEAT-003** | **Linux 监控注册阶段物理剪枝与监控库架构升级** | 7 | 8 | 6 | 5 | **2.0** | **P1 (评估中)**| 调研阶段 |
| **FEAT-012** | **GIF 静态与动态图像文字识别支持（基于 `stb_image` 多帧抽帧）** | 4 | 2 | 3 | 3 | **1.7** | **P2 (待排期)** | 待排期 |
| **FEAT-004** | **压缩包格式（zip/7z/rar/tar 等）零落盘递归流式检索** | 7 | 4 | 6 | 4 | **1.8** | **P1 (高优)** | 已完成 (已验证) |

---

## 二、 特性规格、验收准则与追踪关系 (Traceability & Acceptance)

### [FEAT-001] 移除索引目录时联动删除对应的底层索引数据与自适应磁盘空间回收
* **需求层级**：功能需求 (Functional Requirement)
* **业务背景 (实测驱动)**：
  * 当前在配置中已提供移除目录功能，但底层 SQLite3MC 数据库中历史已索引的文件记录未级联剔除；
  * 实测验证 SQLite3MC 在开启批量事务后执行前缀删除效率极高（$<5\text{ms}$），应在目录移除时自动触发前缀清理与内存 `NameIndex` 同步剔除，确保数据一致性与用户隐私物理销毁。
  * 针对超大目录移除后的磁盘释放：采用业界标准方案（`PRAGMA auto_vacuum = INCREMENTAL;` + 后台分批分块 `incremental_vacuum(250)` + `wal_checkpoint(TRUNCATE)`），无需整库独占重写或 2 倍磁盘开销，平滑回收物理空闲页，彻底避免 GUI 冻结。
* **关联模块**：`src/service/index_config.cpp`, `src/service/index_pipeline.cpp`, `src/storage/storage_engine.cpp`
* **关联测试**：`tests/test_storage_engine.cpp`, `tests/test_watch_and_index.cpp`
* **验收准则 (Acceptance Criteria - Gherkin)**：
  ```gherkin
  Scenario: 移除监控目录后关联索引彻底物理销毁与磁盘物理释放
    Given 用户在设置界面删除了已配置的目录 "/home/user/project_retired"
    When 用户点击确认移除该目录
    Then Service 停止对该目录的后台监听 (RemoveWatch)
    And 存储引擎在单个事务内执行删除所有 "path LIKE '/home/user/project_retired/%'" 的文件记录
    And NameIndex 内存文件名哈希表中清除相应条目
    And 用户在检索框中搜索该目录特有文件时，结果集命中数严格为 0
    And 系统即时截断 WAL 日志并异步分批回收 Freelist 物理页面 (auto_vacuum=INCREMENTAL)
  ```

---

### [FEAT-002] 设置界面提供“自定义分词词典 / 新增分词”可视化管理
* **需求层级**：用户交互与可定制性需求 (Usability)
* **业务背景 (实测驱动)**：
  * `test_dat_jieba` 单元测试实测表明：底层已成功演进为 **Darts-clone DAT 紧凑树 + Overlay 动态内存字典** 双层分词架构；
  * 底层接口已具备微秒级的动态词条插入（`InsertWord`）与即时保存能力，直接在 Qt 设置面板中补充可视化的用户词库编辑表格。
* **关联模块**：`src/storage/dat_jieba.cpp`, `src/gui/settings_dialog.cpp`
* **关联测试**：`tests/test_dat_jieba.cpp`
* **验收准则 (Acceptance Criteria - Gherkin)**：
  ```gherkin
  Scenario: 用户即时添加行业专有名词免重启生效
    Given 用户打开偏好设置界面的“分词词库”管理选项卡
    When 用户在新增词条框中输入 "极轻量沙箱" 并点击 "添加并生效"
    Then 词条持久化追加至 "user.dict.utf8"
    And 底层 Overlay 字典无须重新加载基础词典即可完成动态热挂载
    And 检索框输入 "极轻量沙箱" 时，FTS5 能够将其作为完整词单元精准召回
  ```

---

### [FEAT-003] Linux 监控注册阶段物理剪枝与监控库架构升级
* **需求层级**：系统级健壮性与物理资源防御 (System Robustness)
* **业务背景 (实测驱动)**：
  * 实测当前机器内核配额 `max_user_watches` 为 119373；
  * 目前 `IndexPipeline` 扫描与 `WatchEngine` 接收端均已实现 $\mathcal{O}(1)$ 拓扑剪枝与后缀前置过滤；但第三方库 `efsw` 在向内核注册 inotify 时，其内部仍会无差别递归遍历子目录，存在打满内核配额的潜在隐患；
  * 评估路径：
    * **方案 A (推荐优先尝试)**：针对 efsw 维护 Inotify 注册剪枝 patch（复用已有的 `IndexConfig` 过滤规则，最小修改面）；
    * **方案 B**：基于 epoll + inotify 轻量定制 Linux 专属监控后端；
    * **方案 C**：调研迁移至 fswatch 过滤后端。
* **关联模块**：`src/service/watch_engine.cpp`, `third_party/efsw/`
* **验收准则 (Acceptance Criteria - Gherkin)**：
  ```gherkin
  Scenario: 添加含有巨大 node_modules 的工程目录时底层注册剪枝
    Given 待监控的工程根目录下包含 50,000 个小文件的 "node_modules/" 排除目录
    When 调用 AddWatch 添加该工程根目录
    Then 底层监控注册阶段严禁向内核 inotify 为 "node_modules" 及其子目录申请 watch_descriptor
    And 内核已用监控配额增量严格小于工程中非排除目录数
  ```

---

### [FEAT-004] 压缩包格式（zip, tar, rar, 7z, gz, bz2, xz, lzma 等）零落盘递归流式检索
* **需求层级**：深层功能扩展需求 (Extended Capability)
* **业务背景与架构决策 (实测驱动)**：
  * `doctotext` 保持纯正的单文档格式解析职责（不内置解包逻辑），压缩包流式递归解包由上层 Snowrevery 编排层通过静态链接的 `libarchive 3.8.11`（预编译归档 `third-party-v1`）实现；
  * 采用 **1 槽位独立 Unpacker 进程 + `worker_count` 大小 Parser 进程池** 物理隔离架构：Unpacker 专责流式解压与多层级嵌套递归（最大深度 6），不占用原有解析池并发槽位，且按心跳保活无整包体积上限；叶子条目通过有界背压队列经 `beginBufferParse` / `BufferParseSession` 分片 RPC 分发至解析池并执行单文件 `max_file_size` 与 60s/180s 超时熔断；单条目崩溃/超限/加密仅隔离记录该条目，绝不中断同包后续文件解析；
  * 存储层复用 `files.parent_id` + 新增 `archive_containers` 关联表、`NameIndex` 前缀压缩路径免冗余，详细架构见 [`docs/tech/archive_architecture.md`](docs/tech/archive_architecture.md)。
* **关联模块**：`src/worker/archive_reader.cpp`, `src/worker/worker_loop.cpp`, `src/service/worker_guard.cpp`, `src/service/index_orchestrator.cpp`, `src/storage/storage_engine.cpp`, `src/gui/`
* **关联测试**：`tests/test_archive_reader_gtest.cpp`, `tests/test_index_state_machine_gtest.cpp`, `tests/test_sandbox_ipc.cpp`, `tests/test_storage_engine.cpp`
* **验收准则 (Acceptance Criteria - Gherkin)**：
  ```gherkin
  Scenario: 零落盘独立 Unpacker 流式解包与单条目故障隔离检索
    Given 用户工作目录中存在包含 "contract.docx" 与损坏文件 "bad.pdf" 的多层级压缩包 "archive.zip/sub.7z"
    When 系统启用压缩归档格式类别并触发扫描
    Then 独立 Unpacker 进程在内存中递归流式解包，不占用 Parser Worker 池名额且无临时文件落盘
    And "contract.docx" 经由 beginBufferParse 流式分片 RPC 提取正文并按 "archive.zip › sub.7z › contract.docx" 展示
    And "bad.pdf" 的解析异常仅记录在 parse_issues 中，同包后续正常文档继续完成索引
    And 搜索关键词 "contract" 命中压缩包内文档，双击打开预览弹窗且支持“打开所在压缩包”
  ```

---

### [FEAT-006] 数据库密钥硬件绑定与一机一密零感知自动化
* **需求层级**：安全防护与架构演进需求 (Security & Privacy Automation)
* **业务背景 (安全与体验双轮驱动)**：
  * 原设计要求用户在设置面板手动换密码，但对于 10GB 级数据库，全量重加密需要高额 I/O 耗时与 10GB 临时 WAL 空间，易引发 `SQLITE_FULL` 爆盘且破坏开箱即用体验；
  * 对齐 Chromium / 1Password 工业级最佳实践，引入 **“信封加密 (Envelope Encryption) + 操作系统生命周期锚点绑定”**：
    1. **一机一密**：彻底拔除代码中的硬编码静态口令，每台电脑独立生成专属 256 位高熵随机主密钥（DEK）；
    2. **生命周期绝对不变**：以 Linux 官方标准规范 `/etc/machine-id`（系统安装生成，硬件变更/更新不漂移）与 Windows DPAPI 派生 KEK 密封 DEK，存储为受保护文件（`chmod 0600`）；
    3. **物理防拷贝**：脱机拷贝至其他电脑因 Machine-ID 校验失败而无法解封，数据库物理表现为乱码（`file is not a database`）；
    4. **存量旧库无感平滑迁移**：启动时智能探测，若检测到存量静态口令数据库，后台自动执行 `sqlite3_rekey` 静默升级至本机高熵密钥。
* **关联模块**：`src/common/machine_key_provider.h`, `src/common/machine_key_provider.cpp`, `src/storage/storage_engine.cpp`, `src/gui/main.cpp`
* **关联测试**：`tests/test_machine_key_provider_gtest.cpp`
* **验收准则 (Acceptance Criteria - Gherkin)**：
  ```gherkin
  Scenario: 首次启动自动生成本机专属高熵加密密钥
    Given 全新安装的 Snowrevery 运行环境
    When 系统启动并调用 MachineKeyProvider::GetOrCreateDatabaseKey()
    Then 系统读取本机 /etc/machine-id 密封生成 256 位高熵 DEK
    And 密钥信封落盘为 .db_envelope.key 并设置权限为 chmod 0600
    And 底层数据库以该专属高熵密钥成功创建，物理明文泄露率为 0

  Scenario: 机器脱机窃取防御
    Given 攻击者从目标机器窃取了 snowrevery_index.db 与 .db_envelope.key
    When 攻击者在另一台不同 machine-id 的机器上尝试启动解密
    Then 信封校验 MAC 失败，系统拒绝解封 DEK
    And 攻击者无法读取数据库内容，提示 file is not a database

  Scenario: 存量旧版硬编码数据库无缝自愈迁移
    Given 磁盘上存在由旧版静态密钥加密的历史索引数据库
    When 新版客户端启动检测到旧库
    Then 自动使用旧密钥打开并调用 StorageEngine::Rekey() 重加密为本机专属密钥
    And 原旧密钥失效，全量历史文档与索引 100% 完整保留
  ```

---

### [FEAT-007] 引入 SQLiteCpp 现代 C++ 包装库重构底层 SQLite3 裸 C 接口
* **需求层级**：架构演进与代码质量需求 (Architectural Refactoring & Quality)
* **业务背景 (技术与三方库优先原则驱动)**：
  * **现状痛点**：目前 `StorageEngine` 广泛直接调用原生 C API（`sqlite3_prepare_v2`、`sqlite3_bind_*`、`sqlite3_step`、`sqlite3_reset`、`sqlite3_finalize` 等），充斥大量繁琐样板代码、手动错误码检查与类型转换；阶段五虽以 `SqliteStmtScope` RAII 守卫消除了泄漏隐患，但未从根本上实现强类型对象化与现代 C++ 流式封装；
  * **三方库选型**：遵循准则“三方库优先原则”，引入业界成熟、经过广泛实战验证的现代 C++ 包装库 **SQLiteCpp (SRombauts/SQLiteCpp)**，全面提升底层存储的类型安全（Type-Safety）、RAII 确定性析构与代码表现力；
  * **关键技术设计与约束边界**：
    1. **SQLite3MC 物理密态底层无缝对接**：配置 CMake 使 SQLiteCpp 直接复用现有的 `third_party/sqlite3mc` 编译目标与头文件，确保 AES-128-CBC 物理密态存储及 `PRAGMA key` 机制完全透明保留；
    2. **自定义 FTS5 分词器无缝挂载**：现有 `RegisterFts5JiebaTokenizer` 通过获取 SQLiteCpp 的原生 `db.getHandle()` 进行扩展挂载，确保 DAT 结巴分词零改动；
    3. **读写连接池与事务机制重构**：将自研的 `ConnectionPool` 与 `StorageTransaction` 升级为原生托管 `SQLite::Database` 与 `SQLite::Transaction`，利用 C++ 作用域确定性析构彻底保障事务原子性与异常回滚；
    4. **渐进式演进策略**：按“元数据 CRUD -> 批量写入流水线 -> FTS 检索与分页”阶梯式迁移，保持对外 `IStorageEngine` 契约不变，实现无感平滑切换。
* **关联模块**：`CMakeLists.txt`, `third_party/SQLiteCpp/`, `src/storage/storage_engine.h`, `src/storage/storage_engine.cpp`, `src/storage/connection_pool.h`
* **关联测试**：`tests/test_storage_engine.cpp`, `tests/test_storage_transaction_gtest.cpp`, `tests/test_fts5_syntax_gtest.cpp`, `tests/test_connection_pool.cpp`
* **验收准则 (Acceptance Criteria - Gherkin)**：
  ```gherkin
  Scenario: 使用 SQLiteCpp 强类型与 RAII 语法执行文档批量索引与事务回滚
    Given 存储引擎采用 SQLiteCpp 的 SQLite::Database 与 SQLite::Transaction 封装
    When 业务层开启事务并调用 SQLite::Statement 批量插入文档
    And 在提交前触发系统异常或析构
    Then SQLiteCpp Transaction 析构函数自动执行 ROLLBACK
    And 数据库恢复至原子事务开启前的状态，无死锁与句柄悬挂

  Scenario: SQLiteCpp 依托 SQLite3MC 保持密态物理存储透明可用
    Given 底层链接的目标为带有 AES-128-CBC 加密的 SQLite3MC
    When SQLite::Database 打开加密数据库并执行密钥设置 PRAGMA
    Then 数据库读写操作正常执行，且磁盘物理文件依然为高强度加密形态

  Scenario: 自定义 FTS5 Jieba 分词器与检索两阶段降级在 SQLiteCpp 下无缝工作
    Given SQLiteCpp 数据库句柄成功注册 Jieba FTS5 分词器
    When 通过 SQLite::Statement 执行带有特殊字符（如 "C++"、"lock-free"）的全文检索
    Then 检索顺利执行或安全进入两阶段容错降级，精准召回目标文档
    And 53 项全量单元测试（包含连接池并发、事务隔离、注入防御）全部 100% 通过
  ```

---

### [FEAT-012] GIF 静态与动态图像文字识别支持（基于 `stb_image` 多帧抽帧）
* **需求层级**：功能扩展需求 (Extended Format Capability)
* **业务背景 (实测驱动)**：
  * 实测验证 OpenCV `imgcodecs`（含精简静态版与系统动态版）原生不支持解码 `.gif`（与 `.tga`）；当前 `README` 及设置界面均已不列示这两种未支持格式。
  * 仓库 `third_party/stb/stb_image.h`（v2.30）已内置单帧与多帧 GIF 解码能力（`stbi_load_from_memory` / `stbi_load_gif_from_memory`），`ImageFilter::ProbeBufferDimensions` 也已具备 `GIF87a`/`GIF89a` 文件头宽高探测；
  * 后续排期需补充：`EncodingUtils::ReadFileBinary` + `stb_image` 兜底解码封装（RGBA→BGRA 转换）、动图上限抽帧与去重（避免数百帧动图拖垮 OCR 吞吐）、内存炸弹防御及设置项默认开关策略（默认建议关闭，避免大量表情包触发无意义 OCR）。
* **关联模块**：`third_party/stb/stb_image.h`, `src/worker/l3_image_parser.cpp`, `src/worker/l2_office_parser.cpp`, `src/common/format_categories.h`
* **关联测试**：`tests/test_image_ocr.cpp`
* **验收准则 (Acceptance Criteria - Gherkin)**：
  ```gherkin
  Scenario: 在启用 GIF 索引开关后安全抽帧识别静态与动态 GIF 文本
    Given 用户在设置中显式启用 ".gif" 图像 OCR 索引
    When Worker 解析非表情包目录且尺寸合规的静态或多帧动态 GIF 文件
    Then 系统通过 stb_image 内存解码并完成 RGBA 到 BGRA 转换
    And 动图按上限抽帧执行 PP-OCRv6 识别并对多帧结果去重后入库
    And 超大尺寸或微型表情包 GIF 在解码前由 ImageFilter 拦截跳过
  ```

---

## 三、 已闭环历史特性里程碑 (Completed Milestones)

- [x] **[MILE-001] 优化结巴分词内存占用**：引入 Darts-clone 双数组字典树 (DAT) 与 mmap 零拷贝映射，字典物理体积仅 7.24MB，启动耗时降至微秒级，消除旧版 120MB 动态堆内存开销。（由 `tests/test_dat_jieba.cpp` 验证闭环）
- [x] **[MILE-002] 引入 reproc++ 现代进程生命周期治理**：彻底消除 Linux 下 Worker 进程僵死 (<defunct>)，Linux 下切换为内核抽象套接字 IPC 杜绝磁盘残留。（由 `tests/test_sandbox_ipc.cpp` 验证闭环）
- [x] **[MILE-003] 优化 OCR 内存占用与解析性能**：Header Probe 零拷贝尺寸嗅探 (<1μs)、双档位分辨率限边 (普通文档 736 / 内嵌图 640) 与 glibc 内存 Arena 碎片治理。（由 `tests/test_image_ocr.cpp` 验证闭环）
- [x] **[MILE-004] 文件系统边界防御与目录拓扑去重**：Linux `statfs` 虚拟文件系统排除、跨平台卷与节点指纹去重，实现 $\mathcal{O}(1)$ 递归物理剪枝。（由 `tests/test_watch_and_index.cpp` 验证闭环）
- [x] **[MILE-005] 进程文件描述符拉满与 Inotify 监控配额自适应**：免 root 自动提升 `RLIMIT_NOFILE` 至系统硬限制（1048576），智能探测 Inotify 权限并提供配额耗尽自愈指南。（由 `tests/test_system_env.cpp` 验证闭环）
- [x] **[MILE-006] 移除索引目录联动清理底层索引库 (FEAT-001)**：实现 `StorageEngine::DeleteDirectory` 级联物理清理、`NameIndex::RemoveDirectoryPrefix` 内存秒级清除与 `IndexPipeline::RemoveDirectoryIndex` 调度闭环，确保已移除目录文件 0 命中与数据物理销毁。（由 `tests/test_storage_engine.cpp` [Step 9] 与 `tests/test_watch_and_index.cpp` [Step 12] 验证闭环）
- [x] **[MILE-007] 引入 SQLiteCpp 现代 C++ 包装库重构底层 SQLite3 裸 C 接口 (FEAT-007)**：依托 `sqlite3mc` 密态底层实现强类型对象化与 RAII 确定性析构；新增 4 项针对性 GoogleTest 覆盖密钥防御、事务回滚、参数绑定与 FTS5 Jieba 分词器无缝挂载。（由 `tests/test_sqlitecpp_gtest.cpp` 验证闭环）
- [x] **[MILE-008] 设置界面“自定义关键词词库”极简可视化 (FEAT-002) 与大文本高亮 128KB 视窗防御**：
  - **词库界面极简交互**：UI“分词词库”专有 Tab 采用极简单列设计（仅保留关键词列，移除词频微调输入框），隐式自动赋予 10000 默认权重，完美兼容 `user.dict.utf8` 格式；
  - **纳秒级存在性探测拦截 (HasWord)**：`DatJieba` 引入 `HasWord`，通过 Darts-clone DAT 树 `exactMatchSearch` 与 Overlay 字典纳秒级探测系统/用户已存在词条，对重复输入提供友好阻断拦截；
  - **检索自愈能力**：新增词条即时支持分词与检索自愈，点击“重建索引”可触发历史全库重新切词；
  - **大文本视窗截断防御**：`SnippetHighlighter` 引入 128KB 视窗边界截断与零冗余拷贝，消除大文件内存激增。（由 `test_gui_smoke`、`test_dat_jieba` 与 `test_snippet_highlighter_gtest` 验证闭环）
- [x] **[MILE-009] 数据库密钥硬件绑定与一机一密零感知自动化 (FEAT-006)**：
  - **信封加密体系 (DEK + KEK)**：彻底拔除代码中的静态默认口令，每台电脑独立生成专属 256 位高熵随机主密钥（DEK）；
  - **生命周期绝对不变**：以 Linux 官方标准规范 `/etc/machine-id`（系统安装生成，硬件变更/更新不漂移）与 Windows DPAPI 派生 KEK 密封 DEK，存储为受保护文件（`chmod 0600`）；
  - **物理防脱机拷贝**：脱机拷贝至其他电脑因 Machine-ID 校验失败而无法解封，数据库物理表现为乱码（`file is not a database`）；
  - **存量旧库无感平滑迁移**：启动时智能探测，若检测到存量静态口令数据库，后台自动执行 `sqlite3_rekey` 静默升级至本机高熵密钥；
  - **全量测试验收**：新增 6 项针对性 GoogleTest（包含机器码稳定性、首创权限 0600、幂等读取、外机入侵防御、存储引擎集成、旧库迁移），全工程 65 项自动化测试 100% 通过。（由 `tests/test_machine_key_provider_gtest.cpp` 验证闭环）
- [x] **[MILE-010] 系统架构演进与 Unix 设计哲学重构 (FEAT-008 ~ FEAT-011)**：
  - **Headless 原生命令行工具 (snowrevery-cli)**：纯标准库构建，零 Qt 依赖，严格分离 stdout 与 stderr，支持 `search`、`stats`、`index` 指令与 `--json`、`--snippet`、`-v` 选项，遵循 Unix 管道拼装原则；
  - **Cap'n Proto 256KB 分片流传输 (TextStreamReceiver)**：彻底消除大文件磁盘临时 Spill 文件与跨进程内存双重拷贝，支持高并发崩溃自愈与 Worker Stdio 环形缓冲排障；
  - **接口隔离原则 (ISP) 与 CQRS 读写分离**：`IStorageEngine` 彻底拆解为 `IDocumentSearchReader`（读）、`IDocumentIndexWriter`（写）与 `IStorageMaintenance`（维护），收敛角色权限；
  - **O(1) 冷启动流式游标**：`ForEachFileMetadata` 单步游标直接驱动内存 `NameIndex`，消除 $O(N)$ 堆内存尖峰，首屏初始化耗时降低 **55.5%**（从 254ms 降至 113ms）；
  - **上帝类 IndexOrchestrator 领域解耦**：拆解为 `FileCrawler`（文件遍历与设备 inode / bind-mount 死循环防御）、`WatchReconciler`（两阶段 Watch-First 对账队列）、`SpaceReclaimer`（低优先级 SQLite 碎片整理）与 `PathFilterPolicy`（无状态规则策略）；全量 78 项自动化测试 100% 保持通过。（由 `test_parser_registry` 与 `test_sandbox_ipc` 等验证闭环）
