#pragma once
#include <vector>
#include <winsock2.h>
#include <ws2tcpip.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp> 
#include <iostream>

#pragma comment(lib, "ws2_32.lib")

static SOCKET g_sock = INVALID_SOCKET;
static sockaddr_in g_unityAddr;

bool InitUnityStreamer(const char* ip, int port) {
	WSADATA wsa{};
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;

	g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (g_sock == INVALID_SOCKET) return false;

	g_unityAddr.sin_family = AF_INET;
	g_unityAddr.sin_port = htons(port);
	inet_pton(AF_INET, ip, &g_unityAddr.sin_addr);

	std::cout << "[UDP->Unity] Streaming to " << ip << ":" << port << "\n";
	return true;
}

void SendUnityFrame(const std::vector<glm::quat>& rotations) {
	if (g_sock == INVALID_SOCKET) return;
	if (rotations.empty()) return;

	struct Q { float w, x, y, z; };
	Q packet[128];

	int maxBones = (int)rotations.size();
	for (int i = 0; i < maxBones; i++) {
		packet[i].w = rotations[i].w;
		packet[i].x = rotations[i].x;
		packet[i].y = rotations[i].y;
		packet[i].z = rotations[i].z;
	}

	sendto(g_sock, (const char*)packet, maxBones * sizeof(Q), 0,
		(sockaddr*)&g_unityAddr, sizeof(g_unityAddr));
}

void ShutdownUnityStreamer() {
	if (g_sock != INVALID_SOCKET) closesocket(g_sock);
	WSACleanup();
}
