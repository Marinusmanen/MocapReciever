// SkeletonDrawer.cpp
// Gebruikt g_skeleton uit MoCapReceiver.cpp
// Tekent een hiërarchisch skeleton in OpenGL
// Dependencies: GLM, OpenGL, MoCapReceiver.cpp

#include <vector>
#include <string>
#include <mutex>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>
#include <GL/gl.h>

struct BoneNode {
	std::string name;
	glm::vec3 offset;   // local offset tov parent
	int parentIndex;    // -1 = root
};

// Simpele humanoid hiërarchie (19 bones)
static const std::vector<BoneNode> g_boneHierarchy = {
	{"pelvis", glm::vec3(0,0,0), -1},
	{"spine_lower", glm::vec3(0,0.2f,0), 0},
	{"spine_mid", glm::vec3(0,0.2f,0), 1},
	{"spine_upper", glm::vec3(0,0.2f,0), 2},
	{"neck", glm::vec3(0,0.1f,0), 3},
	{"head", glm::vec3(0,0.15f,0), 4},
	{"left_shoulder", glm::vec3(0.15f,0.18f,0), 3},
	{"left_upper_arm", glm::vec3(0.25f,0,0), 6},
	{"left_lower_arm", glm::vec3(0.25f,0,0), 7},
	{"left_hand", glm::vec3(0.15f,0,0), 8},
	{"right_shoulder", glm::vec3(-0.15f,0.18f,0), 3},
	{"right_upper_arm", glm::vec3(-0.25f,0,0),10},
	{"right_lower_arm", glm::vec3(-0.25f,0,0),11},
	{"right_hand", glm::vec3(-0.15f,0,0),12},
	{"left_upper_leg", glm::vec3(0.1f,-0.2f,0),0},
	{"left_lower_leg", glm::vec3(0,-0.4f,0),14},
	{"left_foot", glm::vec3(0,-0.1f,0),15},
	{"right_upper_leg", glm::vec3(-0.1f,-0.2f,0),0},
	{"right_lower_leg", glm::vec3(0,-0.4f,0),17},
	{"right_foot", glm::vec3(0,-0.1f,0),18}
};

// Recursieve world position berekening
glm::vec3 GetBoneWorldPos(int index, const std::vector<glm::quat>& rotations) {
	if (index < 0 || index >= (int)g_boneHierarchy.size()) return glm::vec3(0);
	const BoneNode& bone = g_boneHierarchy[index];
	glm::vec3 localOffset = bone.offset;
	glm::quat rot = (index < (int)rotations.size()) ? rotations[index] : glm::quat(1, 0, 0, 0);

	if (bone.parentIndex == -1) return localOffset; // root
	glm::vec3 parentPos = GetBoneWorldPos(bone.parentIndex, rotations);
	glm::quat parentRot = (bone.parentIndex < (int)rotations.size()) ? rotations[bone.parentIndex] : glm::quat(1, 0, 0, 0);
	return parentPos + parentRot * localOffset;
}

// Functie om het skeleton te tekenen
void DrawSkeletonHierarchical() {
	std::lock_guard<std::mutex> lock(g_skeletonMutex);
	if (!g_hasReceivedData.load()) return;
	if (g_skeleton.empty()) return;

	// OpenGL setup
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glTranslatef(0, 0, -2.5f);

	glLineWidth(2.0f);
	glBegin(GL_LINES);

	std::vector<glm::quat> rotations;
	rotations.reserve(g_skeleton.size());
	for (const auto& b : g_skeleton) rotations.push_back(b.rotation);

	for (int i = 0; i < (int)g_boneHierarchy.size(); ++i) {
		int p = g_boneHierarchy[i].parentIndex;
		if (p < 0) continue;

		glm::vec3 start = GetBoneWorldPos(p, rotations);
		glm::vec3 end = GetBoneWorldPos(i, rotations);

		// kleur op basis van naam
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
