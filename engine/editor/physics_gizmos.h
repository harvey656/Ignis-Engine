// Viewport drawing and handle editing for colliders and joints. No ImGui: lines go through a sink, handles are plain data, so the document
// logic is testable without a UI.
#pragma once
#include <cstdint>
#include <vector>

#include "editor/document.h"

namespace ignis::editor {

struct LineSink {
  virtual ~LineSink() = default;
  virtual void line(const float a[3], const float b[3], const float rgba[4], float width) = 0;
};

// Wireframe of the entity's Collider (box, sphere, capsule; mesh / hull / compound colliders draw their local bounding box when they have a renderer).
void draw_collider(const Document& d, uint64_t uid, LineSink& out, bool selected);
// The joint: anchors, the line between them, and what its type limits (hinge arc, slider range, cone, pulley rope, 6-DOF ranges ...).
void draw_joint(const Document& d, uint64_t uid, LineSink& out, bool selected);

enum class HandleKind { AnchorA, AnchorB, AxisA, AxisB, PulleyA, PulleyB };
struct JointHandle {
  HandleKind kind;
  float pos[3];  // world
};
std::vector<JointHandle> joint_handles(const Document& d, uint64_t joint_uid);
// Moves a handle to a world position by writing the joint (one document edit; wrap in begin_edit/end_edit to drag). False when nothing changed.
bool drag_joint_handle(Document& d, uint64_t joint_uid, HandleKind kind, const float world[3]);

// ---- inspector presets -----------------------------------------------------------------------------------------------------------------
enum class PhysicsPreset {
  StaticBox, DynamicBox, DynamicSphere, DynamicCapsule, TriggerBox,
  BallJoint, HingeJoint, SliderJoint, FixedJoint, DistanceJoint, ConeJoint, PulleyJoint, GearJoint, SixDofJoint,
};
const char* preset_name(PhysicsPreset p);
bool is_joint_preset(PhysicsPreset p);
// Collider (+ RigidBody) on the entity, sized from its mesh bounds (or the unit cube when it has none). One undo step.
bool add_body_preset(Document& d, uint64_t uid, PhysicsPreset p);
// A new entity carrying a Joint of that type between a and b (either may be 0 = the world), pivot between the two. One undo step; returns its uid.
uint64_t create_joint_preset(Document& d, PhysicsPreset p, uint64_t a, uint64_t b);

}  // namespace ignis::editor
