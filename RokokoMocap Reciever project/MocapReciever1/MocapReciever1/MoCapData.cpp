// MoCapData.cpp
#include "MoCapData.h"
#include <glm/gtx/quaternion.hpp>
#include <iostream>

// define externs
std::vector<Bone> g_skeleton;
std::mutex g_skeletonMutex;
std::atomic<bool> g_hasReceivedData{ false };

std::vector<glm::quat> g_calibrationOffsets;
std::atomic<bool> g_isCalibrated{ false };

std::vector<glm::quat> g_prevQuats;

void ApplyCalibration()
{
	if (!g_isCalibrated.load()) return;

	std::lock_guard<std::mutex> lk(g_skeletonMutex);

	size_t n = g_skeleton.size();
	if (g_calibrationOffsets.size() < n) return; // safety

	for (size_t i = 0; i < n; ++i) {
		glm::quat boneQ = g_skeleton[i].rotation();
		glm::quat offQ = g_calibrationOffsets[i];
		// final = boneQ * offQ  (apply offset in local space)
		glm::quat final = boneQ * offQ;
		final = glm::normalize(final);

		g_skeleton[i].setRotation(final);
	}
	// note: g_hasReceivedData remains true
}
