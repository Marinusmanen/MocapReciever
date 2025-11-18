// MoCapData.cpp
#include "MoCapData.h"

std::vector<Bone> g_skeleton;
std::mutex g_skeletonMutex;
std::atomic<bool> g_hasReceivedData{ false };

std::vector<glm::quat> g_calibrationOffsets;
std::atomic<bool> g_isCalibrated{ false };

std::vector<glm::quat> g_prevQuats;
