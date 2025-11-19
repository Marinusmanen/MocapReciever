#pragma once
#include <vector>
#include <glm/glm.hpp>
#include <winsock2.h>  // Windows sockets
#include <ws2tcpip.h>

bool InitUnityStreamer(const char* ip = "127.0.0.1", int port = 6000);
void SendUnityFrame(const std::vector<glm::quat>& rotations);
void ShutdownUnityStreamer();
