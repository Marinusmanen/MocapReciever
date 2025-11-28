#pragma once
#include <string>
#include <vector>
#include <mutex>
#include <atomic>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

// Aantal botten in ons skeleton (moet matchen met g_boneHierarchy)
constexpr int BONE_COUNT = 20;

// ---------------- Bone Struct ----------------
struct Bone {
    std::string name;
    glm::quat rotation;   // local rotation
    glm::vec3 position;   // world / model space (afhankelijk van gebruik)

    Bone() : rotation(1, 0, 0, 0), position(0.0f) {}
    Bone(const std::string& n, const glm::quat& r) : name(n), rotation(r), position(0.0f) {}
};

// ---------------- Calibration Offset ----------------
struct CalibrationOffset {
    glm::quat offset; // applied as final = source * offset
    CalibrationOffset() : offset(1, 0, 0, 0) {}
};

// ---------------- Globals ----------------
extern std::vector<Bone> g_skeleton;
extern std::vector<CalibrationOffset> g_calibrationOffsets;
extern std::mutex g_skeletonMutex;
extern std::atomic<bool> g_isCalibrated;
extern std::atomic<bool> g_hasReceivedData;
extern std::atomic<bool> g_hasPositions;   // true als er echte posities uit de stream kwamen

// Apply calibration in-place
void ApplyCalibration();
