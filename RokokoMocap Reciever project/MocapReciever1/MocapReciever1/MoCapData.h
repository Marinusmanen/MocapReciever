// MoCapData.h
#pragma once

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <vector>
#include <string>
#include <mutex>
#include <atomic>

struct Bone {
	std::string name;
	glm::quat rotation;
};

// gedeelde (extern) globals — definieer ze precies één keer (in MoCapData.cpp)
extern std::vector<Bone> g_skeleton;
extern std::mutex g_skeletonMutex;
extern std::atomic<bool> g_hasReceivedData;

// calibration helpers (externs)
extern std::vector<glm::quat> g_calibrationOffsets;
extern std::atomic<bool> g_isCalibrated;
#pragma once
