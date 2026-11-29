#!/usr/bin/env python3
"""Repository-specific lint & CI gate rules for soeasy.

Checks deterministic rules derived from real regressions:
1. soeasy-privacy-path: Hardcoded local user directories (/home/<non-placeholder>,
   C:\\Users\\...) or un-sanitized export directories (_gen_word).
2. soeasy-sort-negated-less: Descending comparator written as `!less(a, b)` inside
   std::sort / std::stable_sort (violates strict weak ordering).
3. soeasy-posix-shell-redirect: Unguarded POSIX shell redirects (>/dev/null,
   2>/dev/null) in cross-platform C++ sources without `#ifndef _WIN32` guard.
4. soeasy-qcollator-chinese: QCollator(QLocale::Chinese) without explicit Win32
   zh-CN handling (Qt5 bcp47Name() returns "zh" without region).
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from dataclasses import dataclass
from typing import Dict, Iterable, List, Optional, Set, Tuple

CPP_EXTS = (".c", ".cc", ".cpp", ".cxx", ".h", ".hpp", ".hh", ".hxx")
SCAN_EXTS = CPP_EXTS + (".cmake", ".txt", ".md", ".py", ".sh", ".yml", ".yaml")
EXCLUDE_DIR_PREFIXES = (
    "third_party/",
    "vendor/",
    "external/",
    "build/",
    "build_",
    "build-",
    "cmake-build",
    "_deps/",
    "dist/",
    ".git/",
)
SELF_REL_PATH = "scripts/lint_repo.py"

PRIVACY_HOME_RE = re.compile(r"/home/(?!user\b|data\b|runner\b|builder\b|ci\b)([A-Za-z0-9._-]+)")
PRIVACY_WIN_USER_RE = re.compile(r"[A-Za-z]:[/\\]Users[/\\](?!runneradmin\b|Public\b|Default\b)([A-Za-z0-9._-]+)")
PRIVACY_GEN_WORD_RE = re.compile(r"/_gen_word\b|\\_gen_word\b|_gen_word/")
SORT_CALL_START_RE = re.compile(r"\bstd\s*::\s*(?:stable_sort|sort|partial_sort|nth_element)\s*\(")
NEGATED_LESS_RE = re.compile(r"!\s*[A-Za-z_]\w*(?:less|cmp|compare)\w*\s*\(", re.IGNORECASE)
POSIX_DEV_NULL_RE = re.compile(r"(?:[0-9&]?>|2>)\s*/dev/null\b")
QCOLLATOR_ZH_RE = re.compile(
    r"(?:QCollator\b[^;\n]*|collator\s*\.\s*emplace\s*\([^;\n]*|setLocale\s*\([^;\n]*)QLocale\s*(?:\(\s*QLocale::Chinese\s*\)|::Chinese)"
)
NOLINT_SOEASY_RE = re.compile(r"NOLINT(?:NEXTLINE)?\(\s*soeasy\s*\)")

BANNED_API_RE = re.compile(
    r"(?<![.\w>])(?:std\s*::\s*|::\s*)?\b(system|popen|fork|vfork|gets|strcpy|strcat|sprintf|vsprintf)\s*\("
)
CALL_PRECEDING_KEYWORDS = {"return", "co_return", "co_yield", "else", "throw", "case", "do"}
PRECEDING_WORD_RE = re.compile(r"([A-Za-z_]\w*|[*&>])\s*$")
RAW_STR_START_RE = re.compile(r'R"([^\s()\\]{0,16})\(')
EMPTY_CATCH_RE = re.compile(r"\bcatch\s*\([^)]*\)\s*\{\s*\}", re.MULTILINE)


@dataclass(frozen=True)
class Violation:
  file_path: str
  line_no: int
  rule_id: str
  message: str


def is_excluded(rel_path: str) -> bool:
  norm = rel_path.replace("\\", "/").lstrip("./")
  if norm == SELF_REL_PATH:
    return True
  if any(norm.startswith(p) for p in EXCLUDE_DIR_PREFIXES):
    return True
  if norm.endswith((".pb.cc", ".pb.h", ".capnp.h", ".capnp.c++")):
    return True
  return False


def git_diff_added_lines(diff_base: str) -> Tuple[List[str], Dict[str, Set[int]], Set[str]]:
  """Return (changed_files, file -> set of 1-based added/modified lines, untracked_files)."""
  changed: Set[str] = set()
  added_lines: Dict[str, Set[int]] = {}
  untracked_set: Set[str] = set()

  # Tracked changes (unified=0 for exact changed line numbers)
  cmd = ["git", "diff", "--relative", "-U0", "--no-color", "--diff-filter=ACMR", diff_base]
  res = subprocess.run(cmd, capture_output=True, text=True, check=False)
  current_file: Optional[str] = None
  cur_line = 0
  hunk_re = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@")
  if res.returncode == 0:
    for line in res.stdout.splitlines():
      if line.startswith("+++ b/"):
        cand = line[6:].strip()
        if not is_excluded(cand) and cand.endswith(SCAN_EXTS):
          current_file = cand
          changed.add(cand)
          added_lines.setdefault(cand, set())
        else:
          current_file = None
      elif current_file and line.startswith("@@"):
        m = hunk_re.match(line)
        if m:
          cur_line = int(m.group(1))
          count = int(m.group(2)) if m.group(2) is not None else 1
          if count > 0:
            added_lines[current_file].update(range(cur_line, cur_line + count))
      elif current_file and line.startswith("+++ ") is False and line.startswith("+"):
        pass

  # Untracked files
  untracked = subprocess.run(
      ["git", "ls-files", "--others", "--exclude-standard"],
      capture_output=True,
      text=True,
      check=False,
  )
  if untracked.returncode == 0:
    for raw in untracked.stdout.splitlines():
      cand = raw.strip()
      if cand and not is_excluded(cand) and cand.endswith(SCAN_EXTS) and os.path.isfile(cand):
        changed.add(cand)
        untracked_set.add(cand)

  return sorted(changed), added_lines, untracked_set


def all_repo_files() -> List[str]:
  res = subprocess.run(["git", "ls-files"], capture_output=True, text=True, check=False)
  files: Set[str] = set()
  if res.returncode == 0:
    for line in res.stdout.splitlines():
      cand = line.strip()
      if cand and not is_excluded(cand) and cand.endswith(SCAN_EXTS) and os.path.isfile(cand):
        files.add(cand)
  untracked = subprocess.run(
      ["git", "ls-files", "--others", "--exclude-standard"],
      capture_output=True,
      text=True,
      check=False,
  )
  if untracked.returncode == 0:
    for line in untracked.stdout.splitlines():
      cand = line.strip()
      if cand and not is_excluded(cand) and cand.endswith(SCAN_EXTS) and os.path.isfile(cand):
        files.add(cand)
  return sorted(files)


def is_exempt_line(lines: List[str], idx0: int) -> bool:
  if NOLINT_SOEASY_RE.search(lines[idx0]):
    return True
  if idx0 > 0 and "NOLINTNEXTLINE(soeasy)" in lines[idx0 - 1]:
    return True
  return False


def has_win32_guard_nearby(lines: List[str], idx0: int) -> bool:
  start = max(0, idx0 - 12)
  window = "\n".join(lines[start : idx0 + 1])
  return "_WIN32" in window


def should_report(line_no: int, allowed_lines: Optional[Set[int]]) -> bool:
  return allowed_lines is None or line_no in allowed_lines


def strip_cpp_comments_and_strings(source: str) -> Tuple[str, str]:
  """Return (code_only, code_with_strings) with newlines preserved."""
  code_only: List[str] = []
  code_with_strings: List[str] = []
  n = len(source)
  i = 0
  in_line = False
  in_block = False
  in_str: Optional[str] = None

  while i < n:
    ch = source[i]
    nxt = source[i + 1] if i + 1 < n else ""

    if in_line:
      if ch == "\n":
        in_line = False
        code_only.append("\n")
        code_with_strings.append("\n")
      else:
        code_only.append(" ")
        code_with_strings.append(" ")
      i += 1
      continue

    if in_block:
      if ch == "*" and nxt == "/":
        in_block = False
        code_only.extend([" ", " "])
        code_with_strings.extend([" ", " "])
        i += 2
        continue
      nl = "\n" if ch == "\n" else " "
      code_only.append(nl)
      code_with_strings.append(nl)
      i += 1
      continue

    if in_str is not None:
      code_with_strings.append(ch)
      if ch == "\\" and i + 1 < n:
        nxt_ch = source[i + 1]
        code_with_strings.append(nxt_ch)
        code_only.extend([" ", "\n" if nxt_ch == "\n" else " "])
        i += 2
        continue
      if ch == in_str:
        in_str = None
        code_only.append(ch)
      elif ch == "\n":
        in_str = None
        code_only.append("\n")
      else:
        code_only.append(" ")
      i += 1
      continue

    if ch == "/" and nxt == "/":
      in_line = True
      code_only.extend([" ", " "])
      code_with_strings.extend([" ", " "])
      i += 2
      continue
    if ch == "/" and nxt == "*":
      in_block = True
      code_only.extend([" ", " "])
      code_with_strings.extend([" ", " "])
      i += 2
      continue
    if ch == "R" and nxt == '"':
      raw_m = RAW_STR_START_RE.match(source, i)
      if raw_m:
        delim = raw_m.group(1)
        end_marker = f"){delim}\""
        end_idx = source.find(end_marker, raw_m.end())
        end_pos = (end_idx + len(end_marker)) if end_idx != -1 else n
        chunk = source[i:end_pos]
        code_with_strings.append(chunk)
        for idx_c, rc in enumerate(chunk):
          if rc == "\n":
            code_only.append("\n")
          elif idx_c < 2 or (end_idx != -1 and idx_c == len(chunk) - 1):
            code_only.append(rc)
          else:
            code_only.append(" ")
        i = end_pos
        continue
    if ch in ('"', "'"):
      in_str = ch
      code_only.append(ch)
      code_with_strings.append(ch)
      i += 1
      continue

    code_only.append(ch)
    code_with_strings.append(ch)
    i += 1

  return "".join(code_only), "".join(code_with_strings)


def scan_file(rel_path: str, allowed_lines: Optional[Set[int]], check_banned_c: bool) -> List[Violation]:
  try:
    with open(rel_path, "r", encoding="utf-8", errors="replace") as fh:
      content = fh.read()
  except OSError:
    return []

  raw_lines = content.splitlines()
  violations: List[Violation] = []
  is_cpp = rel_path.endswith(CPP_EXTS)
  is_doc_or_script = rel_path.endswith((".md", ".txt", ".cmake", ".py", ".sh", ".yml", ".yaml"))

  if is_cpp:
    code_only_str, code_with_str = strip_cpp_comments_and_strings(content)
    code_only_lines = code_only_str.splitlines()
    str_lines = code_with_str.splitlines()
  else:
    code_only_str = content
    code_only_lines = raw_lines
    str_lines = raw_lines

  for idx0, raw_line in enumerate(raw_lines):
    line_no = idx0 + 1
    if not should_report(line_no, allowed_lines):
      continue
    if is_exempt_line(raw_lines, idx0):
      continue

    str_line = str_lines[idx0] if idx0 < len(str_lines) else raw_line
    code_line = code_only_lines[idx0] if idx0 < len(code_only_lines) else ""

    # Rule 1: Privacy / local host paths & un-sanitized fixture names
    if is_cpp or is_doc_or_script:
      m_home = PRIVACY_HOME_RE.search(str_line)
      if m_home:
        violations.append(Violation(
            rel_path, line_no, "soeasy-privacy-path",
            f"检测到疑似本机真实用户目录 '/home/{m_home.group(1)}'，请改用占位路径 '/home/user/' 或临时目录",
        ))
      m_win = PRIVACY_WIN_USER_RE.search(str_line)
      if m_win:
        violations.append(Violation(
            rel_path, line_no, "soeasy-privacy-path",
            f"检测到疑似本机 Windows 用户目录 '{m_win.group(0)}'，请改用脱敏占位路径",
        ))
      if PRIVACY_GEN_WORD_RE.search(str_line):
        violations.append(Violation(
            rel_path, line_no, "soeasy-privacy-path",
            "检测到本地导出目录特征 '_gen_word'，请使用脱敏合成夹具目录命名",
        ))

    if not is_cpp:
      continue

    # Rule 2: Negated strict-weak-ordering comparator inside std::sort/stable_sort
    if NEGATED_LESS_RE.search(code_line):
      ctx_start = max(0, idx0 - 6)
      ctx = "\n".join(code_only_lines[ctx_start : idx0 + 1])
      if SORT_CALL_START_RE.search(ctx):
        violations.append(Violation(
            rel_path, line_no, "soeasy-sort-negated-less",
            "禁止在 std::sort/stable_sort 降序比较器中直接 `!less(a, b)`（破坏严格弱序），请互换参数写作 `less(b, a)`",
        ))

    # Rule 3: Unguarded POSIX >/dev/null or 2>/dev/null in C++ code
    if POSIX_DEV_NULL_RE.search(str_line) and not has_win32_guard_nearby(raw_lines, idx0):
      violations.append(Violation(
          rel_path, line_no, "soeasy-posix-shell-redirect",
          "跨平台 C++ 代码禁止裸写 POSIX 重定向 `>/dev/null`（Windows cmd.exe 会失败），请改用无 Shell 子进程 API 或加 `#ifndef _WIN32` 隔离",
      ))

    # Rule 4: QCollator(QLocale::Chinese) cross-platform pitfall
    if QCOLLATOR_ZH_RE.search(code_line) and not has_win32_guard_nearby(raw_lines, idx0):
      violations.append(Violation(
          rel_path, line_no, "soeasy-qcollator-chinese",
          "直接传 QLocale::Chinese 给 QCollator 在 Qt5 Windows 下 bcp47Name() 为 'zh' 缺失 '-CN'；请按平台区分 Win32 CompareStringEx('zh-CN') 或显式指定区域",
      ))

    # Optional CI mode: Banned C APIs on diff lines (code-only, ignoring decls & member calls)
    if check_banned_c and not code_line.lstrip().startswith("#"):
      for m_api in BANNED_API_RE.finditer(code_line):
        prefix = code_line[: m_api.start()]
        if prefix.rstrip().endswith("->"):
          continue
        prev_word = PRECEDING_WORD_RE.search(prefix)
        if prev_word:
          token = prev_word.group(1)
          if token in ("*", "&", ">"):
            if "=" not in prefix and "(" not in prefix and "<<" not in prefix and ";" not in prefix and "return" not in prefix.split():
              continue
          elif token not in CALL_PRECEDING_KEYWORDS:
            continue
        violations.append(Violation(
            rel_path, line_no, "soeasy-banned-c-api",
            f"禁止在新增/修改代码中使用高危或不跨平台 C API '{m_api.group(1)}()'",
        ))

  if check_banned_c and is_cpp:
    for m_catch in EMPTY_CATCH_RE.finditer(code_only_str):
      c_line = code_only_str.count("\n", 0, m_catch.start()) + 1
      if should_report(c_line, allowed_lines) and not is_exempt_line(raw_lines, c_line - 1):
        violations.append(Violation(
            rel_path, c_line, "soeasy-swallowed-catch",
            "禁止空 catch 块静默吞掉异常",
        ))

  return violations


def run_ci_tools(cpp_files: List[str], diff_base: Optional[str], untracked_files: Set[str]) -> int:
  """In GitHub CI self-contained mode, run clang-format and cppcheck on changed C++ files."""
  rc = 0
  if not cpp_files:
    print("✅ 无变动 C++ 文件需要 clang-format/cppcheck 检查。")
    return 0

  print(f"📋 CI 增量 C++ 检查文件 ({len(cpp_files)} 个):")
  for f in cpp_files:
    print(f"   - {f}")

  # 1. clang-format (use clang-format-diff on diff lines when available; full file for added/untracked files)
  fmt_diff_bin = None
  for cand in ("clang-format-diff", "clang-format-diff.py"):
    probe = subprocess.run(["which", cand], capture_output=True, text=True, check=False)
    if probe.returncode == 0:
      fmt_diff_bin = cand
      break

  if diff_base and fmt_diff_bin:
    added_cmd = ["git", "diff", "--relative", "--name-only", "--diff-filter=A", diff_base, "--", *cpp_files]
    added_res = subprocess.run(added_cmd, capture_output=True, text=True, check=False)
    new_files = {x.strip() for x in added_res.stdout.splitlines() if x.strip()} | (untracked_files & set(cpp_files))
    modified_files = [f for f in cpp_files if f not in new_files]

    if modified_files:
      diff_proc = subprocess.run(
          ["git", "diff", "--relative", "-U0", "--no-color", diff_base, "--", *modified_files],
          capture_output=True,
          text=True,
          check=False,
      )
      fmt_proc = subprocess.run([fmt_diff_bin, "-p1"], input=diff_proc.stdout, capture_output=True, text=True, check=False)
      if fmt_proc.returncode != 0 or fmt_proc.stdout.strip():
        print("❌ clang-format-diff 检测到改动行格式不合规:", file=sys.stderr)
        if fmt_proc.stderr.strip():
          print(fmt_proc.stderr.strip(), file=sys.stderr)
        print("\n".join(fmt_proc.stdout.splitlines()[:40]), file=sys.stderr)
        rc = 1

    for f in sorted(new_files):
      fmt = subprocess.run(["clang-format", "--dry-run", "--Werror", f], check=False)
      if fmt.returncode != 0:
        print(f"❌ clang-format 失败 (新增文件): {f}", file=sys.stderr)
        rc = 1
  else:
    for f in cpp_files:
      fmt = subprocess.run(["clang-format", "--dry-run", "--Werror", f], check=False)
      if fmt.returncode != 0:
        print(f"❌ clang-format 失败: {f}", file=sys.stderr)
        rc = 1

  # 2. cppcheck
  cppcheck_cmd = [
      "cppcheck",
      "--language=c++",
      "--std=c++17",
      "--enable=warning,performance,portability",
      "--error-exitcode=1",
      "--inline-suppr",
      "--suppress=missingIncludeSystem",
      "--suppress=unmatchedSuppression",
      "--suppress=unknownMacro",
      "-Dslots=",
      "-Dsignals=",
      "-i",
      "third_party/",
      "-i",
      "build/",
      "--quiet",
      *cpp_files,
  ]
  cp = subprocess.run(cppcheck_cmd, check=False)
  if cp.returncode != 0:
    print("❌ cppcheck 检出阻断问题", file=sys.stderr)
    rc = 1

  return rc


def main(argv: List[str]) -> int:
  parser = argparse.ArgumentParser(description="Soeasy repository lint rules")
  parser.add_argument("--mode", choices=["diff", "all"], default="diff")
  parser.add_argument("--profile", choices=["strict", "legacy"], default="strict")
  parser.add_argument("--diff-base", default="HEAD")
  parser.add_argument("--warn-only", action="store_true")
  parser.add_argument("--ci", action="store_true", help="Also run clang-format, cppcheck, and banned-C-API checks")
  args = parser.parse_args(argv)

  resolved_diff_base: Optional[str] = None
  untracked_files: Set[str] = set()
  allowed_map: Dict[str, Optional[Set[int]]] = {}
  if args.mode == "diff":
    diff_base = args.diff_base
    if diff_base == "HEAD":
      files_head, _, _ = git_diff_added_lines("HEAD")
      if not files_head:
        has_prev = subprocess.run(["git", "rev-parse", "--verify", "HEAD~1"], capture_output=True, check=False)
        if has_prev.returncode == 0:
          diff_base = "HEAD~1"
    resolved_diff_base = diff_base
    target_files, added, untracked_files = git_diff_added_lines(diff_base)
    for f in target_files:
      allowed_map[f] = added.get(f)
  else:
    target_files = all_repo_files()
    for f in target_files:
      allowed_map[f] = None

  violations: List[Violation] = []
  for f in target_files:
    if os.path.isfile(f):
      violations.extend(scan_file(f, allowed_map.get(f), check_banned_c=args.ci))

  if violations:
    for v in violations:
      print(f"{v.file_path}:{v.line_no}: error: {v.message} [{v.rule_id}]", file=sys.stderr)
    print(f"❌ 仓库规则扫描检出 {len(violations)} 项违规（豁免请标注 // NOLINT(soeasy): <原因>）。", file=sys.stderr)
  else:
    print(f"✅ 仓库规则扫描通过 ({len(target_files)} 文件, 0 违规)。")

  ci_rc = 0
  if args.ci and args.profile == "strict":
    cpp_files = [f for f in target_files if f.endswith(CPP_EXTS) and os.path.isfile(f)]
    ci_rc = run_ci_tools(cpp_files, resolved_diff_base if args.mode == "diff" else None, untracked_files)

  if args.warn_only:
    return 0
  return 1 if (violations or ci_rc != 0) else 0


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
