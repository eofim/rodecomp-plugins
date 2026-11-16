#pragma once

#include <cstdint>
#include <cstring>

namespace affinity {
  constexpr std::uint32_t AllSlots = 0x0FC00000;
  constexpr int SlotCount = 6;
  constexpr int FirstItemSlot = 16;
  constexpr int FirstLuaSlot = 36;

  constexpr std::uint32_t Mask(int slot) {
    return slot >= 0 && slot < SlotCount ? 0x00400000u << slot : 0;
  }

  constexpr int Slot(std::uint32_t mask) {
    for (int i = 0; i < SlotCount; ++i) if (mask == Mask(i)) return i;
    return -1;
  }

  inline int ReadUnlock(const unsigned char* packet) {
    std::uint16_t opcode;
    std::uint32_t tag, guard, count;
    std::memcpy(&opcode, packet, 2);
    std::memcpy(&tag, packet + 2, 4);
    if (opcode != 0x0141 || tag != 0x41464653) return -1;
    std::memcpy(&guard, packet + 6, 4);
    std::memcpy(&count, packet + 10, 4);
    if (guard != 0xA6060001 || count < 3 || count > 6) return 0;
    return static_cast<int>(count);
  }

  constexpr int Clamp(int value, int low, int high) {
    if (high < low) high = low;
    return value < low ? low : (value > high ? high : value);
  }
}
