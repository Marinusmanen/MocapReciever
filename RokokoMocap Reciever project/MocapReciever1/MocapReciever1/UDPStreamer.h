#pragma once
// UDPStreamer.h - send skeleton to Unity (binary quat array)
#include <vector>
#include <glm/gtc/quaternion.hpp>

bool InitUnityStreamer(const char* ip = "127.0.0.1", int port = 6000);
void SendUnityFrame(const std::vector<glm::quat>& rotations);
void ShutdownUnityStreamer();
