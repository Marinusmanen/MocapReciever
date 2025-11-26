// MoCapData.cpp
#include "MoCapData.h"

std::vector<Bone> g_skeleton;
std::vector<CalibrationOffset> g_calibrationOffsets;
std::vector<glm::quat> g_prevQuats;
std::mutex g_skeletonMutex;
std::atomic<bool> g_hasReceivedData{ false };
std::atomic<bool> g_isCalibrated{ false };

void ApplyCalibration()
{
    if (!g_isCalibrated.load()) return;
    std::lock_guard<std::mutex> lk(g_skeletonMutex);
    size_t n = std::min(g_skeleton.size(), g_calibrationOffsets.size());
    for (size_t i = 0; i < n; ++i) {
        glm::quat boneRot = g_skeleton[i].rotation();
        glm::quat off = g_calibrationOffsets[i].asQuat();
        glm::quat final = boneRot * off; // applying offset to move to rest
        final = glm::normalize(final);
        g_skeleton[i].setRotation(final);
    }
}
