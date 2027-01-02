/**
 * @file        base/log_sink_win.cpp
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <string>

#include "base/logger.h"
#include "base/platform_win.h"

namespace rex::log {

std::tm ToLocalTime(std::time_t time) {
  std::tm local{};
  localtime_s(&local, &time);
  return local;
}

int OpenCrashFile(const std::filesystem::path&) {
  return -1;
}

void CloseCrashFile(int) {}

bool AppendLine(const std::filesystem::path::value_type* path, std::string_view text) {
  const HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  bool written = true;
  for (const std::string_view part : {text, std::string_view("\n")}) {
    DWORD count = 0;
    written = written &&
              WriteFile(file, part.data(), static_cast<DWORD>(part.size()), &count, nullptr) &&
              count == part.size();
  }
  CloseHandle(file);
  return written;
}

}  // namespace rex::log
