// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include "common/encoding_utils.h"

#include <sys/stat.h>

#include <algorithm>
#include <limits>
#include <type_traits>
#include <vector>

#include "utf8.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace snowrevery {
namespace common {

std::string EncodingUtils::ToUtf8(const std::string &input) {
  if (input.empty()) {
    return "";
  }

  // 1. If input is already valid UTF-8, return as-is
  if (utf8::is_valid(input.begin(), input.end())) {
    return input;
  }

#ifdef _WIN32
  // 2. On Windows: treat as current ANSI Code Page (CP_ACP, e.g. GBK 936, Windows-1252)
  int wlen = MultiByteToWideChar(CP_ACP, 0, input.c_str(), static_cast<int>(input.size()), nullptr, 0);
  if (wlen > 0) {
    std::wstring wstr(wlen, 0);
    MultiByteToWideChar(CP_ACP, 0, input.c_str(), static_cast<int>(input.size()), &wstr[0], wlen);
    return WideToUtf8(wstr);
  }
#endif

  // 3. Fallback: replace invalid characters with standard replacement mark
  std::string sanitized;
  sanitized.reserve(input.size());
  utf8::replace_invalid(input.begin(), input.end(), std::back_inserter(sanitized), ' ');
  return sanitized;
}

std::wstring EncodingUtils::Utf8ToWide(const std::string &utf8_str) {
  if (utf8_str.empty()) {
    return L"";
  }
  try {
#ifdef _WIN32
    return boost::nowide::widen(utf8_str);
#else
    std::string valid_utf8;
    const std::string *src = &utf8_str;
    if (!utf8::is_valid(utf8_str.begin(), utf8_str.end())) {
      valid_utf8.reserve(utf8_str.size());
      utf8::replace_invalid(utf8_str.begin(), utf8_str.end(), std::back_inserter(valid_utf8));
      src = &valid_utf8;
    }
    if constexpr (sizeof(wchar_t) == sizeof(char32_t)) {
      std::u32string u32;
      utf8::utf8to32(src->begin(), src->end(), std::back_inserter(u32));
      return std::wstring(u32.begin(), u32.end());
    } else {
      std::u16string u16;
      utf8::utf8to16(src->begin(), src->end(), std::back_inserter(u16));
      return std::wstring(u16.begin(), u16.end());
    }
#endif
  } catch (...) {
    return L"";
  }
}

std::string EncodingUtils::WideToUtf8(const std::wstring &wstr) {
  if (wstr.empty()) {
    return "";
  }
  try {
#ifdef _WIN32
    return boost::nowide::narrow(wstr);
#else
    std::string out;
    out.reserve(wstr.size());
    if constexpr (sizeof(wchar_t) == sizeof(char32_t)) {
      constexpr uint32_t kMaxUnicode = 0x10FFFFU;
      constexpr uint32_t kSurrogateMin = 0xD800U;
      constexpr uint32_t kSurrogateMax = 0xDFFFU;
      constexpr uint32_t kReplacementChar = 0xFFFDU;
      for (const wchar_t ch : wstr) {
        const auto cp = static_cast<uint32_t>(static_cast<std::make_unsigned_t<wchar_t>>(ch));
        const uint32_t safe_cp =
            (cp <= kMaxUnicode && (cp < kSurrogateMin || cp > kSurrogateMax)) ? cp : kReplacementChar;
        utf8::append(safe_cp, std::back_inserter(out));
      }
    } else {
      const std::u16string u16(wstr.begin(), wstr.end());
      utf8::utf16to8(u16.begin(), u16.end(), std::back_inserter(out));
    }
    return out;
#endif
  } catch (...) {
    return "";
  }
}

std::string EncodingUtils::ToNativeAnsiPath(const std::string &utf8_path) {
#ifdef _WIN32
  if (utf8_path.empty()) {
    return "";
  }
  std::wstring wpath = Utf8ToWide(utf8_path);
  if (wpath.empty()) {
    return utf8_path;
  }
  // Standardize slashes to backslashes for Win32 API compatibility
  std::replace(wpath.begin(), wpath.end(), L'/', L'\\');

  // 1. Try 8.3 Short Path first (pure ASCII, 100% immune to ANSI/locale bugs in legacy C/C++ libraries)
  DWORD short_len = GetShortPathNameW(wpath.c_str(), nullptr, 0);
  if (short_len > 0) {
    std::wstring short_wpath(short_len, L'\0');
    if (GetShortPathNameW(wpath.c_str(), &short_wpath[0], short_len) > 0) {
      short_wpath.resize(short_len - 1);
      int len = WideCharToMultiByte(CP_ACP, 0, short_wpath.c_str(), -1, nullptr, 0, nullptr, nullptr);
      if (len > 1) {
        std::string ansi(len - 1, '\0');
        WideCharToMultiByte(CP_ACP, 0, short_wpath.c_str(), -1, &ansi[0], len, nullptr, nullptr);
        return ansi;
      }
    }
  }

  // 2. Fallback to CP_ACP (GBK on Chinese Windows, Windows-1252 on Western)
  int len = WideCharToMultiByte(CP_ACP, 0, wpath.c_str(), -1, nullptr, 0, nullptr, nullptr);
  if (len > 1) {
    std::string ansi(len - 1, '\0');
    WideCharToMultiByte(CP_ACP, 0, wpath.c_str(), -1, &ansi[0], len, nullptr, nullptr);
    return ansi;
  }
  return utf8_path;
#else
  return utf8_path;
#endif
}

#ifdef _WIN32
std::string EncodingUtils::Utf8ToAnsi(const std::string &utf8_str) {
  return ToNativeAnsiPath(utf8_str);
}
#endif

std::filesystem::path EncodingUtils::PathFromUtf8(const std::string &utf8_path) {
#ifdef _WIN32
  return std::filesystem::path(Utf8ToWide(utf8_path));
#else
  return std::filesystem::path(utf8_path);
#endif
}

std::string EncodingUtils::PathToUtf8(const std::filesystem::path &p) {
#ifdef _WIN32
  return WideToUtf8(p.wstring());
#else
  return p.string();
#endif
}

bool EncodingUtils::GetFileStat(const std::string &utf8_path, uint64_t *out_size, int64_t *out_mtime) {
#ifdef _WIN32
  std::wstring wpath = Utf8ToWide(utf8_path);
  if (wpath.empty()) {
    return false;
  }
  struct _stat64 st;
  if (_wstat64(wpath.c_str(), &st) == 0) {
    if (out_size) *out_size = static_cast<uint64_t>(st.st_size);
    if (out_mtime) *out_mtime = static_cast<int64_t>(st.st_mtime);
    return true;
  }

  // Fallback to GetFileAttributesExW (useful for special files/locked files)
  WIN32_FILE_ATTRIBUTE_DATA fad;
  if (GetFileAttributesExW(wpath.c_str(), GetFileExInfoStandard, &fad)) {
    if (out_size) {
      ULARGE_INTEGER size;
      size.HighPart = fad.nFileSizeHigh;
      size.LowPart = fad.nFileSizeLow;
      *out_size = size.QuadPart;
    }
    if (out_mtime) {
      ULARGE_INTEGER ull;
      ull.LowPart = fad.ftLastWriteTime.dwLowDateTime;
      ull.HighPart = fad.ftLastWriteTime.dwHighDateTime;
      *out_mtime = static_cast<int64_t>((ull.QuadPart - 116444736000000000ULL) / 10000000ULL);
    }
    return true;
  }
  return false;
#else
  struct stat st;
  if (stat(utf8_path.c_str(), &st) == 0) {
    if (out_size) *out_size = static_cast<uint64_t>(st.st_size);
    if (out_mtime) *out_mtime = static_cast<int64_t>(st.st_mtime);
    return true;
  }
  return false;
#endif
}

EncodingUtils::Ifstream EncodingUtils::OpenIfstream(const std::string &utf8_path, std::ios::openmode mode) {
  return Ifstream(utf8_path, mode);
}

EncodingUtils::Ofstream EncodingUtils::OpenOfstream(const std::string &utf8_path, std::ios::openmode mode) {
  return Ofstream(utf8_path, mode);
}

FILE *EncodingUtils::FopenUtf8(const std::string &utf8_path, const char *mode) {
#ifdef _WIN32
  return boost::nowide::fopen(utf8_path.c_str(), mode);
#else
  return std::fopen(utf8_path.c_str(), mode);
#endif
}

bool EncodingUtils::ReadFileBinary(const std::string &utf8_path, std::string *out_data, size_t max_bytes) {
  if (!out_data) {
    return false;
  }
  out_data->clear();

  auto ifs = OpenIfstream(utf8_path, std::ios::binary);
  if (!ifs.is_open()) {
    return false;
  }

  if (max_bytes > 0) {
    const size_t clamped_bytes =
        std::min<size_t>(max_bytes, static_cast<size_t>(std::numeric_limits<std::streamsize>::max()));
    out_data->resize(clamped_bytes);
    ifs.read(&(*out_data)[0], static_cast<std::streamsize>(clamped_bytes));
    const std::streamsize read_bytes = ifs.gcount();
    out_data->resize(read_bytes > 0 ? static_cast<size_t>(read_bytes) : 0);
  } else {
    out_data->assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  }
  return true;
}

}  // namespace common
}  // namespace snowrevery
