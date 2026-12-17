// Character controller: a capsule that walks over terrain, meshes, brushes and other colliders (slopes, steps, gravity, jumping),
// moved kinematically by its own sweep-and-slide rather than by the rigid-body solver.
//
//   CharacterController  lives on an entity with a Transform. The Transform position is the character's feet (the bottom of the capsule);
//                        the capsule stands upright (Y). Write `move` (desired world-space direction on the ground plane, length <= 1),
//                        `run` and `jump` every frame (from input or a script); CharacterSystem::update moves the Transform and fills the
//                        state fields (velocity, grounded, ground_normal). It needs no Collider of its own; add a Capsule collider (e.g. from
//                        character_collider) if rays, overlaps and dynamic bodies should see it. Its own collider is ignored by its moves.
//
// Run CharacterSystem::update after PhysicsWorld::update each frame so characters see the bodies where the solver left them.
// character_camera() places a first- or third-person camera behind / inside a character (the third-person camera does not go through walls).
#pragma once
#include <cstdint>
#include <vector>

#include "core/ecs.h"
#include "physics/physics.h"
#include "scene/transform.h"

namespace ignis {

enum class CharacterCamera : uint32_t { None = 0, FirstPerson = 1, ThirdPerson = 2 };

struct CharacterController {
  // shape and movement settings
  float radius = 0.35f;        // capsule radius (m)
  float height = 1.8f;         // feet to the top of the head (m), at least 2 * radius
  float step_height = 0.35f;   // ledges up to this high are climbed, and the character follows ground this far down instead of falling
  float max_slope = 50.f;      // steepest walkable slope (degrees); steeper ground acts as a wall and is slid down
  float gravity = 20.f;        // m/s^2
  float jump_speed = 6.5f;     // upward speed at take-off (m/s)
  float walk_speed = 4.5f;     // m/s
  float run_speed = 8.f;       // m/s
  float acceleration = 40.f;   // m/s^2 on the ground, toward the wanted velocity
  float air_control = 0.3f;    // share of `acceleration` available while airborne
  uint32_t mask = 0xFFFFFFFFu; // collider layers that block the character
  // input, written each frame (from the player, a script or AI)
  float move[3] = {0, 0, 0};   // world-space direction to walk in; y is ignored, length is clamped to 1 (so 0.5 walks at half speed)
  uint32_t run = 0;            // 1: run_speed instead of walk_speed
  uint32_t jump = 0;           // 1: jump if grounded; cleared by the update
  // state, written by CharacterSystem
  float velocity[3] = {0, 0, 0};
  uint32_t grounded = 0;
  float ground_normal[3] = {0, 1, 0};
  // view (used by ignis_run / editor Play when `player` is set, and by character_camera)
  uint32_t player = 0;         // 1: driven by the keyboard and mouse of ignis_run and the editor's Play (WASD, Shift, Space, mouse look)
  uint32_t camera = 2;         // CharacterCamera for the player: 0 none, 1 first person, 2 third person
  float camera_distance = 4.f; // third-person distance behind the eye point
  float eye_height = 1.6f;     // camera / eye height above the feet
  float yaw = 0;               // view angles in radians (yaw about +Y, 0 looks down -Z; pitch up positive), as FlyCamera
  float pitch = -0.15f;
};

struct CharacterComponents { ComponentId controller; };
CharacterComponents register_character_components(World& world, SceneSchema& schema);

// The upright capsule collider matching a controller (for Collider on the same entity, or as a probe posed at the feet).
Collider character_collider(const CharacterController& c);

class CharacterSystem {
public:
  // Moves every CharacterController by its input over `dt` seconds (substepped, so fast moves do not tunnel).
  void update(World& world, const PhysicsWorld& physics, float dt);
  // Moves one character (the same as update does for each).
  void move(World& world, const PhysicsWorld& physics, Entity e, float dt);

private:
  std::vector<Entity> near_;
  std::vector<ProbeContact> contacts_;
};

// Camera pose for a character from its yaw / pitch: first person at the eye, or third person `camera_distance` behind it (pulled in when a
// collider is in the way). False if `e` has no CharacterController.
bool character_camera(World& world, const PhysicsWorld& physics, Entity e, CharacterCamera mode, Transform* out);

// Player controls for a character from keyboard / mouse style input: mouse motion turns yaw / pitch, forward / right move relative to the view.
struct CharacterInput {
  float forward = 0, right = 0;   // -1..1
  float look_dx = 0, look_dy = 0; // pixels (right / down positive)
  bool run = false, jump = false;
  float sensitivity = 0.0025f;    // radians per pixel
};
void apply_character_input(CharacterController& c, const CharacterInput& in);

}  // namespace ignis
