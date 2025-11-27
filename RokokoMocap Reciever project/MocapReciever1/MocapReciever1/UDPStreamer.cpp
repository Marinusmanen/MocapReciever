#include "UDPStreamer.h"
#include <iostream>
#include <cstring>

#include <winsock2.h>
#include <ws2tcpip.h>

SOCKET g_udpSock = INVALID_SOCKET;
sockaddr_in g_dest{};

bool InitUnityStreamer(const char* ip, int port) {
    if (g_udpSock != INVALID_SOCKET) return true;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;

    g_udpSock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_udpSock == INVALID_SOCKET) return false;

    memset(&g_dest, 0, sizeof(g_dest));
    g_dest.sin_family = AF_INET;
    g_dest.sin_port = htons(port);
    inet_pton(AF_INET, ip, &g_dest.sin_addr);
    return true;
}

void SendUnityFrame(const std::vector<glm::quat>& rotations) {
    if (g_udpSock == INVALID_SOCKET || rotations.empty()) return;

    struct Q { float w, x, y, z; };

    std::vector<Q> packet(rotations.size());
    for (size_t i = 0; i < rotations.size(); ++i) {
        glm::quat q = rotations[i];
        packet[i].w = q.w;
        packet[i].x = q.x;
        packet[i].y = q.y;
        packet[i].z = q.z;
    }

    int bytes = (int)(packet.size() * sizeof(Q));

    int sent = sendto(
        g_udpSock,
        reinterpret_cast<const char*>(packet.data()),
        bytes,
        0,
        (sockaddr*)&g_dest,
        sizeof(g_dest)
    );

    if (sent != bytes) {
        std::cerr << "[UDP->Unity] sendto() incomplete: " << sent << " / " << bytes << "\n";
    }
}

void ShutdownUnityStreamer() {
    if (g_udpSock != INVALID_SOCKET) closesocket(g_udpSock);
    g_udpSock = INVALID_SOCKET;
    WSACleanup();
}
