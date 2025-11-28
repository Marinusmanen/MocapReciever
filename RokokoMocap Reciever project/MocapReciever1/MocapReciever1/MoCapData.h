#pragma once
#include <string>
#include <vector>
#include <mutex>
#include <atomic>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

struct Bone {
    std::string name;
    glm::quat  rotation;  // local rotation
    glm::vec3  position;  // absolute joint position (Studio) of fallback (kleine offset)
    Bone() : rotation(1, 0, 0, 0), position(0.0f, 0.001f, 0.0f) {}
    Bone(const std::string& n, const glm::quat& r) : name(n), rotation(r), position(0.0f, 0.001f, 0.0f) {}
};

struct CalibrationOffset {
    glm::quat offset; // final = source * offset
    CalibrationOffset() : offset(1, 0, 0, 0) {}
};

// Globals
extern std::vector<Bone>               g_skeleton;
extern std::vector<CalibrationOffset>  g_calibrationOffsets;
extern std::mutex                      g_skeletonMutex;
extern std::atomic<bool>               g_isCalibrated;
extern std::atomic<bool>               g_hasReceivedData;
extern std::atomic<bool>               g_hasPositions;     // <--- nieuw

void ApplyCalibration();
