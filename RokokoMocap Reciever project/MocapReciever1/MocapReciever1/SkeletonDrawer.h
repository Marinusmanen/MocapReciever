// SkeletonDrawer.h
#pragma once
#include <vector>
#include <mutex>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

struct Bone {
	std::string name;
	glm::quat rotation;
};

extern std::vector<Bone> g_skeleton;
extern std::mutex g_skeletonMutex;
extern std::atomic<bool> g_hasReceivedData;

void DrawSkeletonHierarchical();
#pragma once
