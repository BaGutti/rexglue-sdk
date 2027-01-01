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

#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace rex::xam::online {

bool LaunchSteamHelper(const std::filesystem::path& folder, std::uint16_t port, std::uint64_t token,
                       std::string* error) {
  const std::string exe = (folder / "rexsteam").string();
  const std::string port_text = std::to_string(port);
  const std::string parent_text = std::to_string(getpid());
  char token_text[17];
  std::snprintf(token_text, sizeof(token_text), "%016llX", static_cast<unsigned long long>(token));
  const std::array<const char*, 8> argv = {exe.c_str(), "--port",   port_text.c_str(),   "--token",
                                           token_text,  "--parent", parent_text.c_str(), nullptr};
  // posix_spawn and not fork: a fork runs the handlers of every library the title loaded, in a
  // process without their threads.
  pid_t child = 0;
  const int failure =
      posix_spawn(&child, exe.c_str(), nullptr, nullptr, const_cast<char**>(argv.data()), environ);
  if (failure != 0) {
    *error = std::strerror(failure);
    return false;
  }
  // The helper leaves a process of its own behind and this one ends at once (main.cpp, Detach).
  int status = 0;
  pid_t waited = 0;
  do {
    waited = waitpid(child, &status, 0);
  } while (waited < 0 && errno == EINTR);
  if (waited == child && (!WIFEXITED(status) || WEXITSTATUS(status) != 0)) {
    *error = WIFSIGNALED(status) ? "it ended at once, by signal " + std::to_string(WTERMSIG(status))
                                 : "it ended at once, with " + std::to_string(WEXITSTATUS(status));
    return false;
  }
  return true;
}

}  // namespace rex::xam::online
