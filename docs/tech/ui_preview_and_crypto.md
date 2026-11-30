# 界面渲染、正文排版与本地加密

## 1. 列表渲染与异步防抖预览
- 原因：成千上万条命中结果同时建控件会卡住主线程；快速按上下键浏览时，如果大文件解压和关键词高亮在 UI 线程同步跑，或者旧任务的回调晚于新切换返回，界面会明显卡顿或闪错内容。
- 设计：结果列表采用 Qt 虚拟视口与复合单元格代理，只绘制可见区域；正文提取与高亮计算放到后台线程池，每次切换递增加载令牌（load_token_），后台完成写回前若发现令牌已失效则直接丢弃。
- 代码：src/gui/result_view.h、src/gui/result_view.cpp、src/gui/preview_panel.h、src/gui/preview_panel.cpp

## 2. Knuth-Plass 正文排版与代码视图
- 原因：长篇中文和英文混排文档按普通文本框硬折行时，行末参差且英文长词常被生硬截断；而源代码和配置文件则不能重新断行，必须保持原始缩进。
- 设计：普通文档默认走 C++17 Knuth-Plass 动态规划排版器，结合 libunibreak（UAX #14 断行与东亚宽度）与 Hyphen 英文断词，只对进入视口的段落懒计算并支持切回纯文本；代码/配置类后缀自动分流进等宽文本视图，后续计划在此视图上补充基础语法高亮。
- 代码：src/gui/knuth_plass_viewer.h、src/gui/knuth_plass_viewer.cpp、src/gui/typesetting/、src/gui/document_viewer_widget.cpp

## 3. 本机硬件绑定加密
- 原因：桌面检索库几乎保存了全机文档正文，不能明文落盘，也不应在代码里硬编码固定密钥。
- 设计：通过 SQLite3MultipleCiphers 按 32KB 页执行 AES-128 加密；MachineKeyProvider 基于本机标识（Linux machine-id / Windows MachineGuid）派生信封密钥封装数据库主密钥，防止索引库被直接拷走离线读取。
- 代码：src/common/machine_key_provider.h、src/common/machine_key_provider.cpp、src/storage/storage_engine.cpp
