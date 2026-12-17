#include "collision_filter.h"

#include <array>

namespace navmesh {

namespace {

constexpr uint32_t kGroupCount = 26;
using Table = std::array<uint32_t, kGroupCount>;

constexpr void enable(Table& t, uint32_t group, uint32_t mask) {
    t[group - 1] |= mask;
    for (uint32_t other = 0; other < kGroupCount; ++other)
        if (mask & (1u << other)) t[other] |= 1u << (group - 1);
}

// The EnableGroupPairs calls of SetupCollisionFilter, in its order.
constexpr Table build() {
    Table t{};
    enable(t, 1, 0x96d9);   enable(t, 2, 0x9400);   enable(t, 10, 0x1cc9);
    enable(t, 3, 0x204d8);  enable(t, 12, 0x24ed8); enable(t, 4, 0x1604);
    enable(t, 13, 0x164b);  enable(t, 14, 0x1000);  enable(t, 15, 0x246d9);
    enable(t, 24, 0xc000);  enable(t, 5, 0x7c5);    enable(t, 16, 0x4c3);
    enable(t, 7, 0x96d5);   enable(t, 11, 0x9257);  enable(t, 8, 0x8235);
    enable(t, 18, 0x4);     enable(t, 19, 0x40449); enable(t, 20, 0x967d);
    enable(t, 22, 0x451);   enable(t, 23, 0x401cd9); enable(t, 17, 0x400280);
    enable(t, 21, 0);       enable(t, 25, 0);
    return t;
}

constexpr Table kTable = build();

} // namespace

bool groups_collide(uint32_t a, uint32_t b) {
    if (a == 0 || b == 0) return true;
    if (a > kGroupCount || b > kGroupCount) return false;
    return (kTable[a - 1] & (1u << (b - 1))) != 0;
}

// A filter value against a plain mover group, as IsCollisionEnabled tests it:
// PHANTOM_ONLY (0x40000000) is ignored against a mover, GROUP_MASK (0x04000000)
// makes the low bits a mask of groups, and the system bits (0xf8000000) only
// matter between parts of one system.
bool filter_touches_group(uint32_t filter, uint32_t group) {
    filter &= ~0x40000000u;
    if (filter == 0) return true;
    if (filter & 0x04000000u) return (filter & (1u << (group - 1))) != 0;
    return groups_collide(filter & 0x07ffffffu, group);
}

uint8_t walker_mask(uint32_t filter) {
    uint8_t m = 0;
    if (filter_touches_group(filter, kPlayerGroup)) m |= kWalkerPlayer;
    if (filter_touches_group(filter, kEnemyGroup)) m |= kWalkerEnemy;
    if (filter_touches_group(filter, kPetGroup)) m |= kWalkerPet;
    return m;
}

bool is_enemy_only_blocker(uint32_t filter) {
    return (filter & ~0x40000000u) != 0 && filter_touches_group(filter, kEnemyGroup) &&
           !filter_touches_group(filter, kPlayerGroup);
}

} // namespace navmesh
