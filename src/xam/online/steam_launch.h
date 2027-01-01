/**
 * @file        xam/online/steam_launch.h
 * @brief       Online play through Steam: starting the Steam helper process on POSIX systems
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 93).
 */

#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace rex::xam::online {

/**
 * Starts rexsteam from a folder, for this process's port and token. The helper frees itself of what
 * it inherits (files, scheduling, signals), is no child of the title's (nothing to wait for), and
 * ends with it.
 *
 * @param folder The folder rexsteam is in.
 * @param port The title's online port.
 * @param token The token the helper's messages carry.
 * @param error Set to the reason when it could not start.
 * @return False when it could not start.
 */
bool LaunchSteamHelper(const std::filesystem::path& folder, std::uint16_t port, std::uint64_t token,
                       std::string* error);

}  // namespace rex::xam::online
