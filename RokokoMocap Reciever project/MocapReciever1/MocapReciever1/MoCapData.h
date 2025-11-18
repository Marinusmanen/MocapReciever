// MoCapData.h
#pragma once

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <vector>
#include <string>
#include <mutex>
#include <atomic>

// Bone struct shared across modules
struct Bone {
	std::string name;
	glm::quat rotation;
};

// Externs: definieer precies één keer (MoCapData.cpp)
extern std::vector<Bone> g_skeleton;
extern std::mutex g_skeletonMutex;
extern std::atomic<bool> g_hasReceivedData;

// calibration / smoothing storage
extern std::vector<glm::quat> g_calibrationOffsets;
extern std::atomic<bool> g_isCalibrated;

// previous-frame quats for smoothing
extern std::vector<glm::quat> g_prevQuats;
