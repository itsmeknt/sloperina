#pragma once

#include <string_view>

#include "core/types.hpp"

namespace gz::game {

// Shared between the NSO module and host/mkips: the module only installs its frame hook
// when the patch marker in main matches kPatchVersion and the running game's revision.
inline constexpr u32 kPatchVersion = 8;  // 6: no-void stub; 7: trail stub; 8: forced drowning stub
inline constexpr char kPatchMarker[8] = {'O', 'O', 'T', 'G', 'Z', '\0', '\0', '\0'};
inline constexpr u32 kStubOffset = 0x40;
inline constexpr u32 kStoresOffset = 0x80;
inline constexpr u32 kNoVoidOffset = 0x200;
inline constexpr u32 kTrailOffset = 0x240;
inline constexpr u32 kDrownOffset = 0x360;
inline constexpr u32 kTrailOriginalInsn = 0x6D010F44u;  // stp d4, d3, [x26, #0x10]

// Bit indices in main+lock_slot (8-byte word in main's bss).
inline constexpr u32 kLockBitX = 0;
inline constexpr u32 kLockBitY = 1;
inline constexpr u32 kLockBitZ = 2;
inline constexpr u32 kLockBitCollision = 3;
inline constexpr u32 kPatchBitNoVoid = 4;

// Structure offsets shared across supported builds (1.0.0 & 1.1.1).
inline constexpr u32 kGdBoolType = 0x08;
inline constexpr u32 kGdIntType = 0xC8;
inline constexpr u32 kGdFloatType = 0x188;
inline constexpr u32 kGdEnumType = 0x248;
inline constexpr u32 kGdStringType = 0x608;
inline constexpr u32 kStrStride = 0x108;
inline constexpr u32 kStrValue = 0x68;
inline constexpr u32 kUiRefreshSlot = 0x310 / 8;
inline constexpr u32 kEventReqSize = 0x1B20;
inline constexpr u32 kEventReqParams = 0x08;
inline constexpr u32 kEventReqNParams = 0x10;
inline constexpr u32 kEventReqSubA = 0x1950;
inline constexpr u32 kEventReqSubB = 0x1968;
inline constexpr u32 kEventReqName = 0x1A90;
inline constexpr u32 kEventParamSize = 0xC8;
inline constexpr u32 kEventParamString = 1;
inline constexpr u32 kEventParamBool = 4;

}  // namespace gz::game
