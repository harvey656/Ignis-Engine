// Free-fly camera controller: yaw/pitch look + WASD-style movement, producing a Transform for a Camera entity.
// Pure maths (no window or input dependency) so it can be driven by SDL input, a script, or a test.
#pragma once
#include <algorithm>
#include <cmath>

#include "scene/transform.h"

namespace ignis {

struct FlyCameraInput {
  float forward = 0, right = 0, up = 0;  // -1..1 along the camera's view axis / right axis / world up
  float look_dx = 0, look_dy = 0;        // pixels of mouse motion (right / down are positive)
  bool fast = false;
};

struct FlyCamera {
  float position[3] = {0, 2, 8};
  float yaw = 0;    // radians about +Y; 0 looks down -Z, positive turns left
  float pitch = 0;  // radians, positive looks up; clamped to +-89 degrees
  float speed = 4.f;            // metres per second
  float fast_multiplier = 4.f;
  float sensitivity = 0.0025f;  // radians per pixel

  void forward_vector(float out[3]) const {
    const float cp = std::cos(pitch);
    out[0] = -std::sin(yaw) * cp;
    out[1] = std::sin(pitch);
    out[2] = -std::cos(yaw) * cp;
  }
  void right_vector(float out[3]) const {
    out[0] = std::cos(yaw);
    out[1] = 0;
    out[2] = -std::sin(yaw);
  }

  void look_at(const float target[3]) {
    const float dx = target[0] - position[0], dy = target[1] - position[1], dz = target[2] - position[2];
    yaw = std::atan2(-dx, -dz);
    pitch = std::atan2(dy, std::sqrt(dx * dx + dz * dz));
    clamp_pitch();
  }

  void apply(float dt, const FlyCameraInput& in) {
    yaw -= in.look_dx * sensitivity;
    pitch -= in.look_dy * sensitivity;
    clamp_pitch();
    float f[3], r[3];
    forward_vector(f);
    right_vector(r);
    const float s = speed * (in.fast ? fast_multiplier : 1.f) * dt;
    for (int i = 0; i < 3; ++i) position[i] += (f[i] * in.forward + r[i] * in.right) * s;
    position[1] += in.up * s;
  }

  Transform transform() const {
    // q = qyaw(Y) * qpitch(X)
    const float sy = std::sin(yaw * 0.5f), cy = std::cos(yaw * 0.5f), sp = std::sin(pitch * 0.5f), cp = std::cos(pitch * 0.5f);
    Transform t;
    for (int i = 0; i < 3; ++i) t.position[i] = position[i];
    t.rotation[0] = cy * sp;
    t.rotation[1] = sy * cp;
    t.rotation[2] = -sy * sp;
    t.rotation[3] = cy * cp;
    return t;
  }

private:
  void clamp_pitch() {
    const float lim = 89.f * 3.14159265f / 180.f;
    pitch = std::min(std::max(pitch, -lim), lim);
  }
};

}  // namespace ignis
