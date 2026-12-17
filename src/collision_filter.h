#pragma once
// collision_filter.h — which collision groups touch, as the LU client decides it.
//
// legouniverse.exe 1.10.64: PeGameWorld::SetupCollisionFilter (0x00fcf9a0) calls
// PeCollisionFilter::EnableGroupPairs (0x00fb55e0) once per group with a mask of
// the groups it touches (bit n = group n + 1); EnableGroupPairs also sets the
// reverse bits. PeCollisionFilter::IsCollisionEnabled (0x00fb6a90) tests the table.
// Groups that matter for the navmesh: players are 10, enemies 12, pets 3
// (the PhysicsComponent collisionGroup of every CDClient object with a
// PetComponent).

#include <cstdint>

namespace navmesh {

constexpr uint32_t kPlayerGroup = 10;
constexpr uint32_t kEnemyGroup = 12;
constexpr uint32_t kPetGroup = 3;

// Walker classes, as bits: which kinds of agent something stops.
enum WalkerBits : uint8_t {
    kWalkerPlayer = 1,
    kWalkerEnemy = 2,
    kWalkerPet = 4,
    kWalkerAll = 7,
};

// Whether plain groups a and b collide (0 touches everything; groups 1..26).
bool groups_collide(uint32_t a, uint32_t b);

// Whether something with this collision filter touches a plain group.
bool filter_touches_group(uint32_t filter, uint32_t group);

// Whether walkers (players or enemies) can touch it at all; camera-only
// volumes (group 21) and the like are not obstacles for anything on foot.
inline bool touches_walkers(uint32_t filter) {
    return filter == 0 || filter_touches_group(filter, kPlayerGroup) || filter_touches_group(filter, kEnemyGroup);
}

// The walker classes (WalkerBits) something with this collision filter touches.
uint8_t walker_mask(uint32_t filter);

// A solid object with this collision filter (a group, or a group with flags)
// stops enemies but lets players through
// (e.g. group 18, "FV - Enemy Blocking Volume").
bool is_enemy_only_blocker(uint32_t filter);

} // namespace navmesh
