// MoCapData.h
#pragma once

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <string>
#include <vector>
#include <mutex>
#include <atomic>

// Simple Bone representation (portable between Studio text/json and raw suit)
struct Bone {
	std::string name;

	// optional position (Studio may supply)
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;

	// quaternion rotation (stored components)
	float qx = 0.0f;
	float qy = 0.0f;
	float qz = 0.0f;
	float qw = 1.0f;

	// helper accessor returning glm::quat
	glm::quat rotation() const { return glm::quat(qw, qx, qy, qz); }

	// set from glm::quat
	void setRotation(const glm::quat& q) {
		qw = q.w; qx = q.x; qy = q.y; qz = q.z;
	}
};

// Shared globals (declare once in MoCapData.cpp)
extern std::vector<Bone> g_skeleton;
extern std::mutex g_skeletonMutex;
extern std::atomic<bool> g_hasReceivedData;

// Calibration / smoothing
extern std::vector<glm::quat> g_calibrationOffsets; // precomputed per-bone offsets (quat)
extern std::atomic<bool> g_isCalibrated;

extern std::vector<glm::quat> g_prevQuats; // previous-frame quats for smoothing

// Apply calibration offsets (call while holding g_skeletonMutex if needed)
void ApplyCalibration();
