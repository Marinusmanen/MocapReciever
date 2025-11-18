// SkeletonDrawer.cpp
#define GLM_ENABLE_EXPERIMENTAL

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <GL/gl.h>

#include "SkeletonDrawer.h"
#include "MoCapData.h"

#include <glm/gtx/quaternion.hpp>
#include <vector>
#include <string>
#include <functional> // hash

struct BoneNode {
	std::string name;
	glm::vec3 offset;
	int parentIndex;
};

static const std::vector<BoneNode> g_boneHierarchy = {
	{"pelvis",        glm::vec3(0,0,0),     -1},
	{"spine_lower",   glm::vec3(0,0.18f,0),   0},
	{"spine_mid",     glm::vec3(0,0.18f,0),   1},
	{"spine_upper",   glm::vec3(0,0.18f,0),   2},
	{"neck",          glm::vec3(0,0.09f,0),   3},
	{"head",          glm::vec3(0,0.13f,0),  4},
	{"left_shoulder", glm::vec3(0.14f,0.16f,0), 3},
	{"left_upper_arm",glm::vec3(0.22f,0,0),  6},
	{"left_lower_arm",glm::vec3(0.22f,0,0),  7},
	{"left_hand",     glm::vec3(0.12f,0,0),  8},
	{"right_shoulder",glm::vec3(-0.14f,0.16f,0),3},
	{"right_upper_arm",glm::vec3(-0.22f,0,0),10},
	{"right_lower_arm",glm::vec3(-0.22f,0,0),11},
	{"right_hand",    glm::vec3(-0.12f,0,0), 12},
	{"left_upper_leg",glm::vec3(0.095f,-0.2f,0),0},
	{"left_lower_leg",glm::vec3(0,-0.38f,0),   14},
	{"left_foot",     glm::vec3(0,-0.09f,0),  15},
	{"right_upper_leg",glm::vec3(-0.095f,-0.2f,0),0},
	{"right_lower_leg",glm::vec3(0,-0.38f,0),  17},
	{"right_foot",    glm::vec3(0,-0.09f,0),  18}
};

static glm::vec3 GetBoneWorldPosRec(int index, const std::vector<glm::quat>& rotations) {
	if (index < 0 || index >= (int)g_boneHierarchy.size()) return glm::vec3(0.0f);
	const BoneNode& bn = g_boneHierarchy[index];
	glm::vec3 local = bn.offset;
	if (bn.parentIndex == -1) return local;
	glm::vec3 parentPos = GetBoneWorldPosRec(bn.parentIndex, rotations);
	glm::quat parentRot = (bn.parentIndex < (int)rotations.size()) ? rotations[bn.parentIndex] : glm::quat(1, 0, 0, 0);
	return parentPos + parentRot * local;
}

void DrawSkeletonHierarchical() {
	std::lock_guard<std::mutex> lock(g_skeletonMutex);
	if (!g_hasReceivedData.load()) return;
	if (g_skeleton.empty()) return;

	// Build rotations vector applying calibration if present
	std::vector<glm::quat> rotations;
	rotations.reserve(g_skeleton.size());
	for (size_t i = 0; i < g_skeleton.size(); ++i) {
		glm::quat r = g_skeleton[i].rotation;
		if (g_isCalibrated.load() && i < g_calibrationOffsets.size()) {
			// Apply calibration offset (which was stored as inverse(original) * rest)
			r = r * g_calibrationOffsets[i];
		}
		rotations.push_back(r);
	}

	// Setup camera
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glTranslatef(0.0f, -0.2f, -2.5f);

	glLineWidth(2.0f);
	glBegin(GL_LINES);
	for (int i = 0; i < (int)g_boneHierarchy.size(); ++i) {
		int p = g_boneHierarchy[i].parentIndex;
		if (p < 0) continue;
		glm::vec3 start = GetBoneWorldPosRec(p, rotations);
		glm::vec3 end = GetBoneWorldPosRec(i, rotations);

		std::hash<std::string> hasher;
		size_t h = hasher(g_boneHierarchy[i].name);
		float r = ((h >> 0) & 0xFF) / 255.0f;
		float g = ((h >> 8) & 0xFF) / 255.0f;
		float b = ((h >> 16) & 0xFF) / 255.0f;
		glColor3f(r, g, b);

		glVertex3f(start.x, start.y, start.z);
		glVertex3f(end.x, end.y, end.z);
	}
	glEnd();
}
