/**
 * @file        base/log_sink_posix.cpp
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <string>

#include "base/logger.h"

namespace rex::log {

std::tm ToLocalTime(std::time_t time) {
  std::tm local{};
  localtime_r(&time, &local);
  return local;
}

int OpenCrashFile(const std::filesystem::path& path) {
  return open(path.c_str(), O_WRONLY | O_APPEND | O_CLOEXEC);
}

void CloseCrashFile(int fd) {
  if (fd >= 0) {
    close(fd);
  }
}

bool AppendLine(const std::filesystem::path::value_type* path, std::string_view text) {
  const int fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
  if (fd < 0) {
    return false;
  }
  bool written = true;
  for (std::string_view part : {text, std::string_view("\n")}) {
    while (written && !part.empty()) {
      const ssize_t count = write(fd, part.data(), part.size());
      written = count > 0;
      part.remove_prefix(written ? static_cast<size_t>(count) : 0);
    }
  }
  close(fd);
  return written;
}

}  // namespace rex::log
