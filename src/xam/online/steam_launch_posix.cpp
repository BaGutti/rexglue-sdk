/**
 * @file        xam/online/steam_launch_posix.cpp
 * @brief       Online play through Steam: starting the Steam helper process on POSIX systems
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 93).
 */

#include "xam/online/steam_launch.h"

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>

#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/syscall.h>
#endif

namespace rex::xam::online {

namespace {

/**
 * Marks every file but the standard streams to be closed by exec. Between fork and exec, so only
 * with calls that are safe there.
 */
void CloseFilesOnExec() {
#if defined(__linux__) && defined(SYS_close_range)
  constexpr unsigned kCloseOnExec = 1u << 2;  // CLOSE_RANGE_CLOEXEC, Linux 5.11
  if (syscall(SYS_close_range, 3u, ~0u, kCloseOnExec) == 0) {
    return;
  }
#endif
  const long limit = sysconf(_SC_OPEN_MAX);
  const int end = limit > 0 && limit < 65536 ? static_cast<int>(limit) : 65536;
  for (int file = 3; file < end; ++file) {
    const int flags = fcntl(file, F_GETFD);
    if (flags >= 0) {
      fcntl(file, F_SETFD, flags | FD_CLOEXEC);
    }
  }
}

}  // namespace

bool LaunchSteamHelper(const std::filesystem::path& folder, std::uint16_t port, std::uint64_t token,
                       std::string* error) {
  // Everything that allocates comes before the fork: other threads may hold the heap's lock.
  const std::string exe = (folder / "rexsteam").string();
  const std::string port_text = std::to_string(port);
  const std::string parent_text = std::to_string(getpid());
  char token_text[17];
  std::snprintf(token_text, sizeof(token_text), "%016llX", static_cast<unsigned long long>(token));
  const std::array<const char*, 8> argv = {exe.c_str(), "--port",   port_text.c_str(),   "--token",
                                           token_text,  "--parent", parent_text.c_str(), nullptr};
  // exec closes the pipe; a failure is written to it.
  int report[2];
  if (pipe(report) != 0) {
    *error = std::strerror(errno);
    return false;
  }
  // Here too, for a process another thread starts meanwhile.
  fcntl(report[0], F_SETFD, FD_CLOEXEC);
  fcntl(report[1], F_SETFD, FD_CLOEXEC);
  const pid_t child = fork();
  if (child < 0) {
    *error = std::strerror(errno);
    close(report[0]);
    close(report[1]);
    return false;
  }
  if (child == 0) {
    // Twice, so that the helper is init's child and the title never has to wait for it.
    const pid_t helper = fork();
    if (helper > 0) {
      _exit(0);
    }
    int failure = errno;
    if (helper == 0) {
      setsid();
      sigset_t none;
      sigemptyset(&none);
      sigprocmask(SIG_SETMASK, &none, nullptr);
      CloseFilesOnExec();
      execv(argv[0], const_cast<char* const*>(argv.data()));
      failure = errno;
    }
    [[maybe_unused]] const ssize_t written = write(report[1], &failure, sizeof(failure));
    _exit(127);
  }
  close(report[1]);
  int failure = 0;
  ssize_t got = 0;
  do {
    got = read(report[0], &failure, sizeof(failure));
  } while (got < 0 && errno == EINTR);
  close(report[0]);
  while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {}
  if (got == static_cast<ssize_t>(sizeof(failure))) {
    *error = std::strerror(failure);
    return false;
  }
  return true;
}

}  // namespace rex::xam::online
