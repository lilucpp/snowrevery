# 索引、词典与内存控制

## 1. FTS5 倒排索引与正文压缩
- 原因：桌面文件数量和正文体积大，SQLite 原生英文分词切不开中文，未压缩的明文正文会快速撑大加密库体积。
- 设计：采用 SQLite FTS5 + 自定义结巴分词器（同步写入单字同位信息兼顾整词与单字查询），正文写入前先经 Zstd 压缩再加密落盘。
- 代码：src/storage/storage_writer.cpp、src/storage/storage_reader.cpp、src/storage/fts5_jieba_tokenizer.cpp

## 2. 内存文件名索引与紧凑路径存储
- 原因：键入即搜要求文件名匹配不走磁盘全表扫描；但如果数十万文件逐条保存完整路径字符串、DocID、mtime 等全量结构，常驻内存和扫描缓存行效率都会明显恶化。
- 设计：NameIndex 仅在文件名或混合检索时按需加载；扫描用的热结构体 FileHotEntry 压缩到 12 字节，大小和 mtime 等冷字段拆到 24 字节 FileColdMeta；目录节点按父先子后的拓扑顺序存进 DirNode 前缀树，文件只记录父目录编号，不重复存完整父路径。
- 代码：src/service/name_index.h、src/service/name_index.cpp

## 3. 结巴分词内存优化
- 原因：传统分词在运行时解析文本词典并在堆里构建百万级节点与哈希表，仅词典就常驻百兆以上内存且多进程无法共享。
- 设计：构建期用 build_dat_dict 将词典离线编译为 Darts 双数组字典树二进制文件；运行期用 mmap 映射为只读共享内存页，不占私有堆；自定义热词放到上层轻量红黑树 Overlay，兼顾只读共享与热更新。
- 代码：src/storage/dat_jieba.h、src/storage/dat_jieba.cpp、src/storage/mmap_file.h、tools/build_dat_dict.cpp

## 4. 界面与解析进程内存控制
- 原因：批处理导入时解析速度常快于写库速度，不加限流会堆高队列内存；OCR 推理引擎和 glibc 多线程 Arena 膨胀后若不主动收缩，长期后台驻留会持续占内存。
- 设计：通过 ResourceProfile 约束写队列长度与字节上限、限制 SQLite 缓存页并在加密库关闭 mmap；Linux 子进程限制分配区（M_ARENA_MAX=2），解析空闲后卸载 OCR 模型并调用 malloc_trim，主机在工作进程空闲超时后自动回收退出。
- 代码：src/common/resource_profile.h、src/common/system_env.cpp、src/worker/l3_image_parser.cpp、src/worker/worker_loop.cpp、src/service/worker_guard.cpp
