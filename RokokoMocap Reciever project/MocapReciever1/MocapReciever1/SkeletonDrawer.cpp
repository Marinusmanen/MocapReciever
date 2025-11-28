#define GLM_ENABLE_EXPERIMENTAL

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "SkeletonDrawer.h"
#include "MoCapData.h"
#include "UDPStreamer.h"
#include <GL/gl.h>
#include <glm/gtx/quaternion.hpp>
#include <vector>
#include <string>
#include <algorithm>
#include "imgui.h"

// 19-bone hiërarchie (parent indices)
struct BoneNode { std::string name; glm::vec3 offset; int parentIndex; };

static const std::vector<BoneNode> g_boneHierarchy = {
    {"pelvis",{0,0,0},-1},
    {"spine_lower",{0,0.18f,0},0},
    {"spine_mid",{0,0.18f,0},1},
    {"spine_upper",{0,0.18f,0},2},
    {"neck",{0,0.12f,0},3},
    {"head",{0,0.14f,0},4},
    {"left_shoulder",{0.15f,0.15f,0},3},
    {"left_upper_arm",{0.24f,0,0},6},
    {"left_lower_arm",{0.22f,0,0},7},
    {"left_hand",{0.12f,0,0},8},
    {"right_shoulder",{-0.15f,0.15f,0},3},
    {"right_upper_arm",{-0.24f,0,0},10},
    {"right_lower_arm",{-0.22f,0,0},11},
    {"right_hand",{-0.12f,0,0},12},
    {"left_upper_leg",{0.08f,-0.22f,0},0},
    {"left_lower_leg",{0,-0.42f,0},14},
    {"left_foot",{0,-0.10f,0},15},
    {"right_upper_leg",{-0.08f,-0.22f,0},0},
    {"right_lower_leg",{0,-0.42f,0},17}
};

// Fallback hiërarchische wereld-pos (alleen rotaties + offsets)
static glm::vec3 GetBoneWorldPosHier(int index, const std::vector<glm::quat>& rotations) {
    if (index < 0 || index >= (int)g_boneHierarchy.size()) return glm::vec3(0);
    const BoneNode& bn = g_boneHierarchy[index];
    glm::vec3 local = bn.offset;
    if (bn.parentIndex == -1) return local;
    glm::quat parentRot = rotations[bn.parentIndex];
    glm::vec3 parentPos = GetBoneWorldPosHier(bn.parentIndex, rotations);
    return parentPos + parentRot * local;
}

void DrawSkeletonHierarchical() {
    std::vector<glm::quat> rotations;
    std::vector<glm::vec3> positions;
    bool hasPos = false;

    {
        std::lock_guard<std::mutex> lk(g_skeletonMutex);
        if (!g_hasReceivedData.load() || g_skeleton.empty()) return;

        const size_t capped = std::min(g_skeleton.size(), g_boneHierarchy.size());
        rotations.reserve(capped);
        positions.reserve(capped);

        for (size_t i = 0; i < capped; ++i) {
            rotations.push_back(g_skeleton[i].rotation);
            positions.push_back(g_skeleton[i].position);
        }
        hasPos = g_hasPositions.load();
    }

    // Stuur rotaties naar Unity (capped)
    SendUnityFrame(rotations);

    // Tekenen
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0, -0.3f, -2.8f);
    glLineWidth(2.0f);

    const int cappedCount = (int)std::min(rotations.size(), g_boneHierarchy.size());
    if (cappedCount <= 1) return;

    glBegin(GL_LINES);
    for (int i = 0; i < cappedCount; ++i) {
        int p = g_boneHierarchy[i].parentIndex;
        if (p < 0 || p >= cappedCount) continue;

        glm::vec3 start, end;

        if (hasPos) {
            start = positions[p];
            end = positions[i];
        }
        else {
            start = GetBoneWorldPosHier(p, rotations);
            end = GetBoneWorldPosHier(i, rotations);
        }

        size_t h = std::hash<std::string>{}(g_boneHierarchy[i].name);
        glColor3f(((h >> 0) & 0xFF) / 255.0f, ((h >> 8) & 0xFF) / 255.0f, ((h >> 16) & 0xFF) / 255.0f);

        glVertex3f(start.x, start.y, start.z);
        glVertex3f(end.x, end.y, end.z);
    }
    glEnd();
}

void DrawBoneDataWindow() {
    std::vector<Bone> copy;
    bool hasPos = false;
    {
        std::lock_guard<std::mutex> lk(g_skeletonMutex);
        copy = g_skeleton;
        hasPos = g_hasPositions.load();
    }

    ImGui::Begin("Bone Data (debug)", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::Text("Bones: %zu (hierarchy=%zu)", copy.size(), g_boneHierarchy.size());
    ImGui::Text("Positions active: %s", hasPos ? "YES" : "NO");
    ImGui::Separator();

    const size_t showN = std::min(copy.size(), (size_t)19);
    for (size_t i = 0; i < showN; ++i) {
        const Bone& b = copy[i];
        ImGui::Text("[%02zu] %s q=(%.4f,%.4f,%.4f,%.4f) pos=(%.3f,%.3f,%.3f)",
            i, b.name.c_str(), b.rotation.w, b.rotation.x, b.rotation.y, b.rotation.z,
            b.position.x, b.position.y, b.position.z);
    }
    ImGui::End();
}
