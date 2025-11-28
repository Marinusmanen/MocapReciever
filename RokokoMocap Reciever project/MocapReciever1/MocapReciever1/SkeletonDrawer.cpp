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

// 20 bone hierarchy (parent indices)
struct BoneNode {
    std::string name;
    glm::vec3   offset;
    int         parentIndex;
};

// Let op: volgorde moet overeenkomen met indices uit MapBoneNameToIndex + BONE_COUNT
static const std::vector<BoneNode> g_boneHierarchy = {
    {"pelvis",{0,0,0},-1},             // 0
    {"spine_lower",{0,0.18f,0},0},     // 1
    {"spine_mid",{0,0.18f,0},1},       // 2
    {"spine_upper",{0,0.18f,0},2},     // 3
    {"neck",{0,0.12f,0},3},            // 4
    {"head",{0,0.14f,0},4},            // 5

    {"left_shoulder",{0.15f,0.15f,0},3},   // 6
    {"left_upper_arm",{0.24f,0,0},6},      // 7
    {"left_lower_arm",{0.22f,0,0},7},      // 8
    {"left_hand",{0.12f,0,0},8},           // 9

    {"right_shoulder",{-0.15f,0.15f,0},3}, // 10
    {"right_upper_arm",{-0.24f,0,0},10},   // 11
    {"right_lower_arm",{-0.22f,0,0},11},   // 12
    {"right_hand",{-0.12f,0,0},12},        // 13

    {"left_upper_leg",{0.08f,-0.22f,0},0}, // 14
    {"left_lower_leg",{0,-0.42f,0},14},    // 15
    {"left_foot",{0,-0.10f,0},15},         // 16

    {"right_upper_leg",{-0.08f,-0.22f,0},0}, // 17
    {"right_lower_leg",{0,-0.42f,0},17},     // 18
    {"right_foot",{0,-0.10f,0},18}           // 19
};

// Safe helper cap op aantal beschikbare botten
static glm::vec3 GetBoneWorldPosCapped(int index,
    const std::vector<glm::quat>& rotations,
    int cappedCount)
{
    if (index < 0 || index >= cappedCount) return glm::vec3(0.0f);
    const BoneNode& bn = g_boneHierarchy[index];
    glm::vec3 local = bn.offset;
    if (bn.parentIndex == -1) return local;

    glm::vec3 parentPos = GetBoneWorldPosCapped(bn.parentIndex, rotations, cappedCount);

    glm::quat parentRot = glm::quat(1, 0, 0, 0);
    if (bn.parentIndex >= 0 && bn.parentIndex < (int)rotations.size())
        parentRot = rotations[bn.parentIndex];

    return parentPos + parentRot * local;
}

void DrawSkeletonHierarchical() {
    std::vector<glm::quat> rotations;
    {
        std::lock_guard<std::mutex> lk(g_skeletonMutex);
        if (!g_hasReceivedData.load() || g_skeleton.empty()) return;
        rotations.reserve(g_skeleton.size());
        for (const auto& b : g_skeleton)
            rotations.push_back(b.rotation);
    }

    const int cappedCount = (int)std::min(rotations.size(), g_boneHierarchy.size());
    if (cappedCount <= 1) return;

    // Stuur (optioneel) naar Unity met zelfde cappedCount
    if ((int)rotations.size() > cappedCount) {
        std::vector<glm::quat> clipped(rotations.begin(), rotations.begin() + cappedCount);
        SendUnityFrame(clipped);
    }
    else {
        SendUnityFrame(rotations);
    }

    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0, -0.3f, -2.8f);
    glLineWidth(2.0f);

    glBegin(GL_LINES);
    for (int i = 0; i < cappedCount; ++i) {
        int p = g_boneHierarchy[i].parentIndex;
        if (p < 0) continue;
        if (p >= cappedCount) continue;

        glm::vec3 start = GetBoneWorldPosCapped(p, rotations, cappedCount);
        glm::vec3 end = GetBoneWorldPosCapped(i, rotations, cappedCount);

        size_t h = std::hash<std::string>{}(g_boneHierarchy[i].name);
        glColor3f(((h >> 0) & 0xFF) / 255.0f,
            ((h >> 8) & 0xFF) / 255.0f,
            ((h >> 16) & 0xFF) / 255.0f);

        glVertex3f(start.x, start.y, start.z);
        glVertex3f(end.x, end.y, end.z);
    }
    glEnd();
}

void DrawBoneDataWindow() {
    std::vector<Bone> copy;
    {
        std::lock_guard<std::mutex> lk(g_skeletonMutex);
        copy = g_skeleton;
    }

    ImGui::Begin("Bone Data (debug)", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::Text("Bones in buffer: %zu (hierarchy supports %zu)", copy.size(), g_boneHierarchy.size());
    if (copy.size() < g_boneHierarchy.size()) {
        ImGui::TextColored(ImVec4(1, 0.8f, 0, 1), "Let op: minder quats dan %zu = rendering capped.",
            g_boneHierarchy.size());
    }
    ImGui::Separator();
    for (size_t i = 0; i < copy.size(); ++i) {
        const Bone& b = copy[i];
        ImGui::Text("[%02zu] %s q=(%.4f,%.4f,%.4f,%.4f) pos=(%.3f,%.3f,%.3f)",
            i, b.name.c_str(),
            b.rotation.w, b.rotation.x, b.rotation.y, b.rotation.z,
            b.position.x, b.position.y, b.position.z);
    }
    ImGui::End();
}
