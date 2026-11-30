# 沙箱、传输、归档与文档解析

## 1. 解析进程沙箱管控
- 原因：PDF、老版本 Office、恶意损坏文件极易诱发第三方解析库崩溃或死循环；若在主进程内解析，会直接拖死界面或损坏内存。
- 设计：解析全部分离到独立子进程 snowrevery-worker；WorkerGuard 用 subprocess.h 配合 RAII 句柄看护生命周期，持续缓存子进程近期 stderr 现场输出，超时或崩溃即强杀清理并重启干净实例，确保不留僵尸进程且界面不卡死。
- 代码：src/service/worker_guard.h、src/service/worker_guard.cpp、src/service/worker_process_utils.cpp

## 2. 进程间高效稳定传输
- 原因：通过临时文件传递大文本会增加额外磁盘 I/O，崩溃时还容易留下临时垃圾文件；传统套接字文件在进程强杀后也常残留孤儿句柄。
- 设计：采用 Cap'n Proto RPC，大文档正文和压缩包内数据走 256KB 内存分片流（TextStreamReceiver）直接重组，零磁盘落地；Linux 下使用抽象命名空间域套接字，进程退出由内核自动回收。
- 代码：schema/snowrevery_ipc.capnp、src/service/worker_rpc_channel.cpp、src/worker/worker_loop.cpp

## 3. 压缩包无落盘解析与流程接入
- 原因：把整个压缩包先解压到磁盘再扫描既慢又耗空间，面对嵌套炸弹或损坏归档还易爆内存和超时；同时需要无侵入接入现有的文件解析池与增量扫描机制。
- 设计：ArchiveReader 基于 LibArchive 在内存中流式遍历，先按启用的扩展名过滤，只解压命中的条目，并限制单条目体积、嵌套体积（256MB）、深度（6 层）与总条目数（10 万），期间发心跳防误杀。ArchiveIndexRunner 从主调度器剥离出来，先核对容器大小、mtime 与历史状态（中断任务标记为 kUnknown 下次重扫），通过后再以单槽流式对接既有解析池与异步写队列。
- 代码：src/worker/archive_reader.h、src/worker/archive_reader.cpp、src/service/archive_index_runner.h、src/service/archive_index_runner.cpp

## 4. DocToText 增强与集成
- 原因：原生解析器容易把文档内嵌图片与正文割裂开，或忽略附件与嵌套深度控制，日志还会直接污染标准错误流。
- 设计：集成增强版 DocToText，通过图片回调在原文位置同步触发内嵌图片 OCR 并按单文档分配超时预算，支持开关控制嵌套附件解析，禁用日志时重定向至空设备。
- 代码：src/worker/l2_office_parser.h、src/worker/l2_office_parser.cpp

## 5. OCR 预过滤与速度内存控制
- 原因：电脑中大量 PNG/JPG 是头像、按钮、分割线或缓存缩略图，直接全部解码并送入深度学习模型既慢又无检索价值。
- 设计：ImageFilter 在解码前先结合路径与扩展名拦截图标缓存，再读取前几十字节文件头校验尺寸（短边 < 120px、宽高比 > 8、像素超 36MP 直接跳过），解码后剔除纯色画布；PP-OCRv6 区分独立大图与文档内嵌图设定双档限边，用可接受的精度折换大幅下降显存与耗时。
- 代码：src/worker/ocr/image_filter.h、src/worker/ocr/image_filter.cpp、src/worker/l3_image_parser.cpp
