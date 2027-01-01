/**
 * @file        xam/online/steam_helper/main.cpp
 * @brief       rexsteam: a title's Steam helper process (xam/online/steam_link.h)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 93).
 *
 * rexsteam: a game's Steam helper (xam/online/steam_link.h). Started by the game with
 *   rexsteam --port <the game's online port> --token <hex> --parent <the game's process ID>
 * it runs until the game says bye or ends.
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "helper.h"
#include "steam_backend.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <timeapi.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <chrono>
#include <thread>
#if defined(__linux__)
#include <sched.h>
#include <sys/syscall.h>
#endif
#endif

namespace {

std::filesystem::path ExecutableFolder() {
#if defined(_WIN32)
  wchar_t path[MAX_PATH * 4] = {};
  DWORD n = GetModuleFileNameW(nullptr, path, DWORD(std::size(path)));
  return std::filesystem::path(std::wstring(path, n)).parent_path();
#else
  std::error_code error;
  const auto exe = std::filesystem::read_symlink("/proc/self/exe", error);
  if (error) {
    std::fprintf(stderr, "rexsteam: its own folder is unknown (/proc: %s)\n",
                 error.message().c_str());
  }
  return exe.parent_path();
#endif
}

#if !defined(_WIN32)
/**
 * Frees this process of what it inherits from the title's thread that started it: open files, the
 * standard input and output (a launcher may read the title's until they close), ignored and blocked
 * signals, real-time priority and a pinned core. First of all in main, with one thread.
 */
void DropInherited([[maybe_unused]] pid_t title) {
  bool closed = false;
#if defined(__linux__) && defined(SYS_close_range)
  closed = syscall(SYS_close_range, 3u, ~0u, 0u) == 0;  // Linux 5.9
#endif
  if (!closed) {
    const long limit = sysconf(_SC_OPEN_MAX);
    for (int file = 3; file < (limit > 0 && limit < 65536 ? int(limit) : 65536); ++file) {
      close(file);
    }
  }
  const int null = open("/dev/null", O_RDWR);
  if (null >= 0) {
    dup2(null, STDIN_FILENO);
    dup2(null, STDOUT_FILENO);
    if (fcntl(STDERR_FILENO, F_GETFD) < 0) {
      dup2(null, STDERR_FILENO);
    }
    if (null > STDERR_FILENO) {
      close(null);
    }
  }
  for (int number = 1; number < NSIG; ++number) {
    signal(number, SIG_DFL);
  }
  sigset_t none;
  sigemptyset(&none);
  sigprocmask(SIG_SETMASK, &none, nullptr);
#if defined(__linux__)
  const sched_param normal{};
  sched_setscheduler(0, SCHED_OTHER, &normal);
  // The title's main thread has the cores the player gave the title.
  cpu_set_t cores;
  if (title > 0 && sched_getaffinity(title, sizeof(cores), &cores) == 0) {
    sched_setaffinity(0, sizeof(cores), &cores);
  }
#endif
}

/** Goes on in a process of its own; the one the title waits for ends. */
bool Detach() {
  const pid_t child = fork();
  if (child > 0) {
    _exit(0);
  }
  if (child == 0) {
    setsid();
  }
  return child == 0;
}
#endif

}  // namespace

int main(int argc, char** argv) {
  using namespace rex::xam::online::steam_helper;
  Options options;
  unsigned long parent = 0;
  for (int i = 1; i + 1 < argc; i += 2) {
    if (!std::strcmp(argv[i], "--port")) {
      options.game_port = uint16_t(std::strtoul(argv[i + 1], nullptr, 10));
    } else if (!std::strcmp(argv[i], "--token")) {
      options.token = std::strtoull(argv[i + 1], nullptr, 16);
    } else if (!std::strcmp(argv[i], "--parent")) {
      parent = std::strtoul(argv[i + 1], nullptr, 10);
    }
  }
#if !defined(_WIN32)
  if (parent > 0x7FFFFFFFul) {
    parent = 0;
    options.token = 0;
  }
#endif
  if (!options.game_port || !options.token) {
    std::fprintf(stderr, "usage: rexsteam --port <port> --token <hex> [--parent <pid>]\n");
    return 1;
  }
#if defined(_WIN32)
  // The loop waits 2 ms at a time.
  timeBeginPeriod(1);
  HANDLE parent_process = parent ? OpenProcess(SYNCHRONIZE, FALSE, DWORD(parent)) : nullptr;
  if (parent_process) {
    options.parent_alive = [parent_process] {
      return WaitForSingleObject(parent_process, 0) == WAIT_TIMEOUT;
    };
  }
#else
  DropInherited(pid_t(parent));
  int title = -1;
  if (parent) {
    // Also true of a title that ended and that its own parent has not waited for; only without a
    // pidfd.
    options.parent_alive = [parent] { return kill(pid_t(parent), 0) == 0; };
#if defined(__linux__) && defined(SYS_pidfd_open)
    // The process itself and not its number, which another may take later (Linux 5.3). Opened while
    // the title still waits for this process.
    title = int(syscall(SYS_pidfd_open, pid_t(parent), 0u));
    if (getppid() != pid_t(parent)) {
      return 4;  // It has ended already.
    }
    if (title >= 0) {
      options.parent_alive = [title] {
        pollfd ended{title, POLLIN, 0};
        return poll(&ended, 1, 0) <= 0;
      };
    }
#endif
  }
  if (!Detach()) {
    return 3;
  }
  if (title >= 0) {
    // The loop looks at the title too and then leaves the lobby. This is for a Steam that does not
    // answer: the loop is held in its call, and Steam would show the player in the game for ever.
    std::thread([title] {
      pollfd ended{title, POLLIN, 0};
      while (poll(&ended, 1, -1) <= 0) {}
      std::this_thread::sleep_for(std::chrono::seconds(3));
      _exit(0);
    }).detach();
  }
#endif
  auto backend = CreateSteamBackend(ExecutableFolder());
  int code = Run(backend.get(), options);
#if defined(_WIN32)
  if (parent_process) {
    CloseHandle(parent_process);
  }
  timeEndPeriod(1);
#endif
  return code;
}
