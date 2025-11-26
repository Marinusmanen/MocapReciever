// UDPStreamer.cpp
#include "UDPStreamer.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iostream>

#pragma comment(lib, "ws2_32.lib")

static SOCKET g_udpSock = INVALID_SOCKET;
static sockaddr_in g_dest{};

bool InitUnityStreamer(const char* ip, int port)
{
    if (g_udpSock != INVALID_SOCKET) return true;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::cerr << "[UDP->Unity] WSAStartup failed\n";
        return false;
    }
    g_udpSock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_udpSock == INVALID_SOCKET) {
        std::cerr << "[UDP->Unity] socket() failed\n";
        WSACleanup();
        return false;
    }
    memset(&g_dest, 0, sizeof(g_dest));
    g_dest.sin_family = AF_INET;
    g_dest.sin_port = htons((unsigned short)port);
    inet_pton(AF_INET, ip, &g_dest.sin_addr);

    std::cout << "[UDP->Unity] Initialized streamer -> " << ip << ":" << port << "\n";
    return true;
}

void SendUnityFrame(const std::vector<glm::quat>& rotations)
{
    if (g_udpSock == INVALID_SOCKET) return;
    if (rotations.empty()) return;

    struct Q { float w, x, y, z; };
    // limit to reasonable count
    int count = (int)rotations.size();
    if (count > 128) count = 128;

    Q packet[128];
    for (int i = 0; i < count; ++i) {
        glm::quat q = rotations[i];
        packet[i].w = q.w;
        packet[i].x = q.x;
        packet[i].y = q.y;
        packet[i].z = q.z;
    }
    int bytes = count * sizeof(Q);
    sendto(g_udpSock, reinterpret_cast<const char*>(packet), bytes, 0, (sockaddr*)&g_dest, sizeof(g_dest));
}

void ShutdownUnityStreamer()
{
    if (g_udpSock != INVALID_SOCKET) closesocket(g_udpSock);
    g_udpSock = INVALID_SOCKET;
    WSACleanup();
}
