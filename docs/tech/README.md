# Snowrevery 技术设计简述

本目录用最精简的方式说明各模块“为什么这样设计”以及对应源码位置，具体实现以代码为准。

- [索引、词典与内存控制](indexing_and_memory.md)
- [沙箱、传输、归档与文档解析](sandbox_archive_and_ocr.md)
- [界面预览、排版与本地加密](ui_preview_and_crypto.md)
- [归档索引隔离与虚拟路径设计](archive_architecture.md)
- [Linux 内存治理实战与观测指南](memory_optimization_sharing.md)
- [Knuth-Plass 断行参考论文 (PDF)](knuth-plass-line-breaking.pdf)

| 模块 | 职责 | 源码目录 |
| :--- | :--- | :--- |
| 公共基础 | 路径解析、资源预设、日志、本机密钥 | src/common/ |
| 存储引擎 | 读写与模式拆分、FTS5 结巴分词、DAT 映射 | src/storage/ |
| 核心服务 | 索引/检索调度、NameIndex、ArchiveIndexRunner、WorkerGuard | src/service/ |
| 解析沙箱 | Worker 主循环、L1/L2/L3 解析、ImageFilter、ArchiveReader | src/worker/ |
| 桌面界面 | 虚拟结果列表、异步预览、Knuth-Plass 排版 | src/gui/ |
| 命令行入口 | 复用服务层与存储层的命令行工具 | src/cli/main_cli.cpp |
