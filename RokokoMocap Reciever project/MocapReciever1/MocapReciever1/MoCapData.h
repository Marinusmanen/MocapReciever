#pragma once
// MoCapData.h
// Shared data structures between receiver, drawer and streamer.

#include <string>
#include <vector>
#include <mutex>
#include <atomic>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

// Bone stored in "simple" form that can be serialized/dumped.
// We store quaternion components and optional position.
struct Bone {
    std::string name;
    // position (optional - studio might provide)
    float x = 0.f, y = 0.f, z = 0.f;
    // quaternion
    float qx = 0.f, qy = 0.f, qz = 0.f, qw = 1.f;

    // helper
    glm::quat rotation() const { return glm::quat(qw, qx, qy, qz); }
    void setRotation(const glm::quat& q) {
        qw = q.w; qx = q.x; qy = q.y; qz = q.z;
    }
};

struct CalibrationOffset {
    // store quaternion offset (applied as final = source * offset)
    float qx = 0.f, qy = 0.f, qz = 0.f, qw = 1.f;
    void setFromQuat(const glm::quat& q) { qw = q.w; qx = q.x; qy = q.y; qz = q.z; }
    glm::quat asQuat() const { return glm::quat(qw, qx, qy, qz); }
};

// globals
extern std::vector<Bone> g_skeleton;
extern std::vector<CalibrationOffset> g_calibrationOffsets;
extern std::vector<glm::quat> g_prevQuats;
extern std::mutex g_skeletonMutex;
extern std::atomic<bool> g_hasReceivedData;
extern std::atomic<bool> g_isCalibrated;

// helper to apply calibration offsets to the stored skeleton bones (in-place)
void ApplyCalibration();
