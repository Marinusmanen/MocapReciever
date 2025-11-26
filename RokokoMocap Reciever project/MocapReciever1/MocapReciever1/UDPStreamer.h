#pragma once
// UDPStreamer.h - send skeleton to Unity (binary quat array)
#include <vector>
#include <glm/gtc/quaternion.hpp>
#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <vector>
#include <glm/glm.hpp>

struct Q { float w, x, y, z; };

bool InitUnityStreamer(const char* ip, int port);
void SendUnityFrame(const std::vector<glm::quat>& rotations);
void ShutdownUnityStreamer();

// Extern voor toegang vanuit MocapReceiver.cpp
extern SOCKET g_udpSock;
extern sockaddr_in g_dest;

bool InitUnityStreamer(const char* ip = "127.0.0.1", int port = 6000);
void SendUnityFrame(const std::vector<glm::quat>& rotations);
void ShutdownUnityStreamer();
