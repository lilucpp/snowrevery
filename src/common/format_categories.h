// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#ifndef SNOWREVERY_SRC_COMMON_FORMAT_CATEGORIES_H_
#define SNOWREVERY_SRC_COMMON_FORMAT_CATEGORIES_H_

#include <algorithm>
#include <cctype>
#include <string>
#include <unordered_set>
#include <vector>

namespace snowrevery {
namespace common {

struct FormatDef {
  const char *ext;
  const char *desc;
  bool default_enabled;
  bool disabled = false;
};

struct CategoryDef {
  const char *name;
  const char *desc;
  std::vector<FormatDef> formats;
  bool disabled = false;
  bool is_office_document = false;
};

inline const std::vector<CategoryDef> &GetPresetCategories() {
  // clang-format off
  static const std::vector<CategoryDef> kCategories = {
      {"Microsoft Office 新版格式 (OOXML)",
       "基于 OpenXML 标准的现代化办公文档",
       {
           {"docx", "Word 2007+ 文本文档", true},
           {"docm", "启用宏的 Word 文档", true},
           {"dotx", "Word 2007+ 文档模板", true},
           {"dotm", "启用宏的 Word 模板", true},
           {"xlsx", "Excel 2007+ 电子表格", true},
           {"xlsm", "启用宏的 Excel 工作簿", true},
           {"xltx", "Excel 2007+ 表格模板", true},
           {"xltm", "启用宏的 Excel 模板", true},
           {"pptx", "PowerPoint 2007+ 演示文稿", true},
           {"pptm", "启用宏的 PowerPoint 演示文稿", true},
           {"ppsx", "PowerPoint 2007+ 自动放映", true},
           {"ppsm", "启用宏的 PowerPoint 放映", true},
           {"potx", "PowerPoint 2007+ 演示模板", true},
           {"potm", "启用宏的 PowerPoint 模板", true},
       },
       false, true},
      {"Microsoft Office 经典二进制格式",
       "Microsoft Office 97-2003 经典二进制与 RTF 富文本格式",
       {
           {"doc", "Word 97-2003 文档", true},
           {"dot", "Word 97-2003 文档模板", true},
           {"xls", "Excel 97-2003 工作簿", true},
           {"xlt", "Excel 97-2003 表格模板", true},
           {"ppt", "PowerPoint 97-2003 演示文稿", true},
           {"pot", "PowerPoint 97-2003 演示模板", true},
           {"pps", "PowerPoint 97-2003 自动放映", true},
           {"xlsb", "Excel 二进制工作簿", false},
           {"rtf", "Rich Text Format 富文本", true},
       },
       false, true},
      {"开放文档格式 (ODF / LibreOffice)",
       "OASIS OpenDocument 开放文档标准",
       {
           {"odt", "OpenDocument 文本文档", true},
           {"ott", "OpenDocument 文本模板", true},
           {"ods", "OpenDocument 电子表格", true},
           {"ots", "OpenDocument 表格模板", true},
           {"odp", "OpenDocument 演示文稿", true},
           {"otp", "OpenDocument 演示模板", true},
           {"odg", "OpenDocument 绘图文档", true},
           {"fodt", "Flat XML ODF 文本文档", true},
           {"fods", "Flat XML ODF 电子表格", true},
           {"fodp", "Flat XML ODF 演示文稿", true},
       },
       false, true},
      {"金山办公格式 (WPS Office)",
       "金山 WPS Office 文字、表格与演示文档",
       {
           {"wps", "WPS 文字文档", true},
           {"wpt", "WPS 文字模板", true},
           {"et", "WPS 表格工作簿", true},
           {"ett", "WPS 表格模板", true},
           {"dps", "WPS 演示文稿", true},
           {"dpt", "WPS 演示模板", true},
       },
       false, true},
      {"永中办公格式 (Yozo Office)",
       "永中 Office 电子文档、电子表格与演示文档",
       {
           {"eid", "永中文字电子文档", true},
           {"eis", "永中电子表格工作簿", true},
           {"eip", "永中演示文稿", true},
       },
       false, true},
      {"中文办公文档标准 (UOF)",
       "中国国家标准中文办公文档格式 (GB/T 20916 / GB/T 44720)",
       {
           {"uof", "UOF 统一办公文档", true},
           {"uot", "UOF 文字文档", true},
           {"uott", "UOF 文字模板", true},
           {"uos", "UOF 电子表格", true},
           {"uost", "UOF 表格模板", true},
           {"uop", "UOF 演示文稿", true},
           {"uopt", "UOF 演示模板", true},
       },
       false, true},
      {"苹果办公套件 (Apple iWork)",
       "Apple macOS/iOS 办公套件文档",
       {
           {"pages", "Apple Pages 文本文档", true},
           {"numbers", "Apple Numbers 电子表格", true},
           {"key", "Apple Keynote 幻灯片", true},
           {"keynote", "Apple Keynote 演示文稿", true},
       },
       false, true},
      {"逗号分隔值表格 (CSV)",
       "轻量纯文本结构化表格数据",
       {
           {"csv", "Comma-Separated Values", true},
       }},
      {"便携式文档 (PDF)",
       "Adobe PDF 电子出版物与矢量文档",
       {
           {"pdf", "Adobe PDF 便携式文档", true},
       },
       false, true},
      {"开放版式文档 (OFD)",
       "中国国家标准开放版式电子文档 (GB/T 33190)",
       {
           {"ofd", "OFD 开放版式文档", true},
       },
       false, true},
      {"纯文本与日志文件",
       "通用纯文本文档与运行日志记录",
       {
           {"txt", "普通纯文本文档", true},
           {"md", "Markdown 轻量标记文档", true},
           {"markdown", "Markdown 文档", true},
           {"log", "运行日志记录文件", false},
       }},
      {"电子邮件格式 (Email)",
       "MIME 规范电子邮件及附件",
       {
           {"eml", "RFC 822 电子邮件消息与附件", false},
       }},
      {"独立图像格式 (PP-OCRv6 图像文字识别)",
       "包含深度学习光学字符识别能力的图像文件",
       {
           {"jpg", "JPEG 标准图像", false},
           {"jpeg", "JPEG 标准图像", false},
           {"png", "PNG 便携式网络图形", false},
           {"webp", "Google WebP 高效图像", false},
           {"bmp", "Windows 位图", false},
           {"dib", "设备无关位图 (DIB)", false},
           {"tiff", "TIFF 标签图像文件", false},
           {"tif", "TIF 图像文件", false},
           {"jfif", "JPEG 文件交换格式", false},
           {"pnm", "便携式任意图文件", false},
           {"gif", "GIF 图像文件", false},
           {"fit", "FITS 科学/天文栅格图像", false},
           {"fits", "FITS 图像文件", false},
           {"pix", "Alias PIX 光栅图像", false},
       }},
      {"网页与样式表",
       "HTML 超文本网页与层叠样式表格式",
       {
           {"html", "HTML 超文本标记语言", true},
           {"htm", "HTM 网页文件", true},
           {"mhtml", "MHTML 单一文件网页归档", true},
           {"mht", "MHT 单一文件网页归档", true},
           {"css", "层叠样式表 (CSS)", false},
       }},
      {"XML 标记语言家族",
       "XML 格式及其模式与转换定义",
       {
           {"xml", "XML 可扩展标记语言", false},
           {"xsd", "XML 架构定义文件", false},
           {"xsl", "可扩展样式表转换", false},
       }},
      {"结构化数据与配置文件",
       "常见系统配置、应用参数与结构化描述文件",
       {
           {"json", "JSON 对象描述数据", false},
           {"yml", "YAML 结构化配置文件", false},
           {"yaml", "YAML 结构化配置文件", false},
           {"toml", "TOML 现代配置文件", false},
           {"ini", "Windows INI 配置", false},
           {"conf", "Unix/Linux 配置文件", false},
           {"cfg", "应用程序配置文件", false},
           {"rss", "RSS 联合信息推送文件", false},
       }},
      {"编程语言与脚本源代码",
       "主流编程语言源文件与系统运维脚本",
       {
           {"c", "C 语言源代码", false},
           {"cpp", "C++ 语言源代码", false},
           {"cc", "C++ 语言源文件", false},
           {"cxx", "C++ 语言源文件", false},
           {"h", "C/C++ 头文件", false},
           {"hpp", "C++ 头文件", false},
           {"hxx", "C++ 头文件", false},
           {"py", "Python 脚本", false},
           {"java", "Java 源代码", false},
           {"go", "Go 语言源文件", false},
           {"rs", "Rust 源代码", false},
           {"js", "JavaScript 脚本", false},
           {"ts", "TypeScript 脚本", false},
           {"jsx", "React JSX 组件", false},
           {"tsx", "React TSX 组件", false},
           {"sh", "Shell 脚本", false},
           {"bat", "Windows 批处理脚本", false},
           {"cmd", "Windows 命令脚本", false},
           {"ps1", "PowerShell 脚本", false},
           {"sql", "SQL 数据库脚本", false},
           {"php", "PHP 脚本", false},
           {"rb", "Ruby 脚本", false},
           {"swift", "Swift 源代码", false},
           {"kt", "Kotlin 源代码", false},
           {"scala", "Scala 源代码", false},
           {"lua", "Lua 脚本", false},
           {"r", "R 统计语言脚本", false},
           {"pl", "Perl 脚本", false},
           {"perl", "Perl 脚本", false},
           {"asm", "汇编语言源程序", false},
           {"asp", "Active Server Pages", false},
           {"aspx", "ASP.NET 网页程序", false},
           {"bas", "BASIC 源代码", false},
           {"cmake", "CMake 构建脚本", false},
           {"cs", "C# 语言源代码", false},
           {"d", "D 语言源代码", false},
           {"f", "Fortran 源代码", false},
           {"fpp", "Fortran 预处理源码", false},
           {"fs", "F# 源代码", false},
           {"jsp", "Java Server Pages", false},
           {"pas", "Pascal 源代码", false},
           {"tcl", "Tcl/Tk 脚本", false},
           {"vb", "Visual Basic 源代码", false},
           {"vbs", "VBScript 脚本", false},
           {"ws", "Windows 脚本宿主文件", false},
       }},
      {
          "压缩归档格式 (Archives)",
          "打包与压缩文件容器 (支持免落盘流式遍历与多层级嵌套检索)",
          {
              {"zip", "ZIP 压缩文件", false},
              {"tar", "Tape Archive 归档包", false},
              {"rar", "WinRAR 压缩包 (支持 RAR4/RAR5)", false},
              {"7z", "7-Zip 压缩包", false},
              {"iso", "ISO 9660 光盘镜像文件", false},
              {"gz", "Gzip 压缩文件", false},
              {"tgz", "Gzip 压缩 TAR 归档包 (.tar.gz)", false},
              {"bz2", "Bzip2 压缩文件", false},
              {"tbz2", "Bzip2 压缩 TAR 归档包 (.tar.bz2)", false},
              {"bz", "Bzip2 压缩文件 (.bz / .tar.bz)", false},
              {"tbz", "Bzip2 压缩 TAR 归档包 (.tbz)", false},
              {"xz", "XZ 压缩文件", false},
              {"txz", "XZ 压缩 TAR 归档包 (.tar.xz)", false},
              {"lzma", "LZMA 压缩文件", false},
              {"tzma", "LZMA 压缩 TAR 归档包 (.tzma)", false},
              {"lz", "Lzip 压缩文件 (.lz / .tar.lz)", false},
              {"tlz", "Lzip 压缩 TAR 归档包 (.tlz)", false},
              {"z", "UNIX Compress 压缩文件 (.Z / .tar.Z)", false},
          },
      },
      {"固定版式文档 (XPS / OpenXPS)",
       "微软与 ECMA-388 开放 XML 纸张规范版式文档",
       {
           {"xps", "Microsoft XPS 固定版式文档", true},
           {"oxps", "OpenXPS 开放版式文档 (ECMA-388)", true},
       },
       false, true},
      {"方正版式文档 (CEBX)",
       "北大方正 Apabi CEBX 固定版式电子文档",
       {
           {"cebx", "方正 Apabi CEBX 固定版式文档", true},
       },
       false, true},
      {"开发与软件包归档 (Java / Unix AR)",
       "可选拆包检索的 Java 部署包 (.jar/.war/.ear) 与 Unix 静态库归档 (.a/.ar)",
       {
           {"jar", "Java JAR 归档包", false},
           {"war", "Java Web WAR 部署包", false},
           {"ear", "Java Enterprise EAR 部署包", false},
           {"a", "Unix 静态库归档 (.a)", false},
           {"ar", "Unix AR 归档包 (.ar)", false},
       },
       false, false}};
  // clang-format on
  return kCategories;
}

inline std::unordered_set<std::string> GetDefaultSupportedExtensions() {
  std::unordered_set<std::string> defaults;
  for (const auto &cat : GetPresetCategories()) {
    if (cat.disabled) continue;
    for (const auto &fmt : cat.formats) {
      if (fmt.default_enabled && !fmt.disabled) {
        defaults.insert(fmt.ext);
      }
    }
  }
  return defaults;
}

inline std::string NormalizeExtensionLower(const std::string &ext) {
  std::string lower = ext;
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (!lower.empty() && lower.front() == '.') {
    lower.erase(0, 1);
  }
  return lower;
}

inline const std::unordered_set<std::string> &GetOptionalArchiveExtensions() {
  static const std::unordered_set<std::string> kOptionalArchiveExts = {"jar", "war", "ear", "a", "ar"};
  return kOptionalArchiveExts;
}

inline bool IsOptionalArchiveExtension(const std::string &ext) {
  const std::string lower = NormalizeExtensionLower(ext);
  const auto &exts = GetOptionalArchiveExtensions();
  return exts.find(lower) != exts.end();
}

inline const std::unordered_set<std::string> &GetSupportedArchiveExtensions() {
  static const std::unordered_set<std::string> kArchiveExts = {
      "zip", "tar",  "rar",  "7z", "iso", "gz", "tgz", "bz2", "tbz2", "tbz", "bz", "xz",
      "txz", "lzma", "tzma", "lz", "tlz", "z",  "jar", "war", "ear",  "a",   "ar"};
  return kArchiveExts;
}

inline bool IsSupportedArchiveExtension(const std::string &ext) {
  const std::string lower = NormalizeExtensionLower(ext);
  const auto &exts = GetSupportedArchiveExtensions();
  return exts.find(lower) != exts.end();
}

inline const std::unordered_set<std::string> &GetSupportedImageExtensions() {
  static const std::unordered_set<std::string> kImageExts = {"png",  "jpg",  "jpeg", "jfif", "bmp", "dib",
                                                             "webp", "tiff", "tif",  "gif",  "fit", "fits",
                                                             "pix",  "svg",  "pnm",  "ppm",  "pgm"};
  return kImageExts;
}

inline bool IsSupportedImageExtension(const std::string &ext) {
  const std::string lower = NormalizeExtensionLower(ext);
  const auto &exts = GetSupportedImageExtensions();
  return exts.find(lower) != exts.end();
}

inline const std::unordered_set<std::string> &GetSupportedOfficeDocumentExtensions() {
  static const std::unordered_set<std::string> kOfficeDocExts = []() {
    std::unordered_set<std::string> exts;
    for (const auto &cat : GetPresetCategories()) {
      if (!cat.is_office_document) {
        continue;
      }
      for (const auto &fmt : cat.formats) {
        exts.insert(fmt.ext);
      }
    }
    return exts;
  }();
  return kOfficeDocExts;
}

inline bool IsOfficeDocumentExtension(const std::string &ext) {
  const std::string lower = NormalizeExtensionLower(ext);
  const auto &exts = GetSupportedOfficeDocumentExtensions();
  return exts.find(lower) != exts.end();
}

}  // namespace common
}  // namespace snowrevery

#endif  // SNOWREVERY_SRC_COMMON_FORMAT_CATEGORIES_H_
