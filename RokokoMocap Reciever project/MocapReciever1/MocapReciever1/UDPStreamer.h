#pragma once
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <winsock2.h>

extern SOCKET g_udpSock;
extern sockaddr_in g_dest;

bool InitUnityStreamer(const char* ip = "127.0.0.1", int port = 6000);
void SendUnityFrame(const std::vector<glm::quat>& rotations);
void ShutdownUnityStreamer();
