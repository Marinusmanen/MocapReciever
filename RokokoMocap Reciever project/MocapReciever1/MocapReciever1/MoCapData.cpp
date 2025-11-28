#define GLM_ENABLE_EXPERIMENTAL
#include "MoCapData.h"
#include <glm/gtx/quaternion.hpp>

std::vector<Bone>              g_skeleton;
std::vector<CalibrationOffset> g_calibrationOffsets;
std::mutex                     g_skeletonMutex;
std::atomic<bool>              g_isCalibrated{ false };
std::atomic<bool>              g_hasReceivedData{ false };
std::atomic<bool>              g_hasPositions{ false };

void ApplyCalibration() {
    if (!g_isCalibrated.load()) return;
    std::lock_guard<std::mutex> lk(g_skeletonMutex);
    for (size_t i = 0; i < g_skeleton.size() && i < g_calibrationOffsets.size(); ++i) {
        g_skeleton[i].rotation = glm::normalize(g_skeleton[i].rotation * g_calibrationOffsets[i].offset);
    }
}
