#pragma once

#include <span>
#include <string_view>

#include "app/remote_args.hpp"
#include "core/string.hpp"

// Remote commands for finding where the game keeps things.
namespace gz::app::remote {

// actor <name>, attention, findref <hex>, peek <hex> [bytes], poke <hex> <type> <value>...,
// nohit <owner hex> <0|1>, guardbits <name>, hudtest <hex target> <hex cmd> <n> | off, and rtbinds.
std::span<const RemoteVerb> debug_verbs() noexcept;

}  // namespace gz::app::remote
