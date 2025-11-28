// MocapReceiver.cpp - Studio (JSON/OSC/Text) + RAW (binary) met directe toepassing van rotaties + posities
#define WIN32_LEAN_AND_MEAN
#define GLM_ENABLE_EXPERIMENTAL

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <iostream>
#include <thread>
#include <mutex>
#include <vector>
#include <string>
#include <atomic>
#include <sstream>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <cmath>
#include <cctype>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>

#include <GLFW/glfw3.h>
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

#include "MoCapData.h"
#include "SkeletonDrawer.h"
#include "UDPStreamer.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "opengl32.lib")

using clock_ti = std::chrono::high_resolution_clock;

// Poorten
static const unsigned short RAW_PORT = 5000;
static const unsigned short STUDIO_PORT = 14043; // of de port die je in Studio kiest

// Thread/UDP
static std::atomic<bool>           g_running{ false };
static std::atomic<bool>           g_directMode{ false }; // false = Studio (JSON/OSC), true = RAW (5000)
static std::atomic<unsigned short> g_listenPort{ STUDIO_PORT };
static SOCKET      g_recvSocket = INVALID_SOCKET;
static std::thread g_udpThread;

// Smoothing
static bool  g_enableSmoothing = true;
static float g_smoothingTau = 0.05f;
static float g_minSlerpAlpha = 0.30f;
static clock_ti::time_point g_lastFrameTime = clock_ti::now();
static std::vector<glm::quat> g_prevQuats;

// Studio connection monitor
static std::atomic<bool>     g_studioConnected{ false };
static std::atomic<uint64_t> g_studioRxCount{ 0 };
static clock_ti::time_point  g_studioLastPacketTime = clock_ti::now();
static std::mutex            g_statMtx;
static std::string           g_lastSenderIP = "-";
static uint16_t              g_lastSenderPort = 0;

// Last-packet debug
static std::atomic<bool> g_debugShowLastPacket{ true };
static std::mutex        g_lastPacketMtx;
static std::string       g_lastPacketPreview;
static bool              g_lastPacketHadPos = false;

// ---------------- helpers (case-insensitive find) ----------------
static inline std::string tolower_str(std::string s) {
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

static size_t find_ci(const std::string& hay, const std::string& needle, size_t from = 0) {
    std::string H = tolower_str(hay);
    std::string N = tolower_str(needle);
    return H.find(N, from);
}

// ---- OSC helpers (big-endian, name matching) ----
static inline uint32_t be32(const unsigned char* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
static inline float be32f(const unsigned char* p) {
    uint32_t u = be32(p);
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}
static inline size_t osc_pad4(size_t n) { return (n + 3u) & ~3u; }

// ---------------- Bone name = index mapping (20 bones) ----------------
static int MapBoneNameToIndex(const std::string& addrLower) {
    auto has = [&](const char* s) { return addrLower.find(s) != std::string::npos; };
    bool left = has("left") || has("/l/") || has("/l") || has(" l_");
    bool right = has("right") || has("/r/") || has("/r") || has(" r_");

    // pelvis & spine
    if (has("pelvis") || has("hip")) return 0;

    if (has("spine") && has("lower"))               return 1;
    if (has("spine") && (has("mid") || has("middle"))) return 2;
    if (has("spine") && has("upper"))               return 3;

    if (has("neck")) return 4;
    if (has("head")) return 5;

    // shoulders & arms
    if (has("shoulder")) {
        if (left)  return 6;
        if (right) return 10;
    }
    if (has("upper") && has("arm")) {
        if (left)  return 7;
        if (right) return 11;
    }
    if (has("lower") && has("arm")) {
        if (left)  return 8;
        if (right) return 12;
    }
    if (has("hand")) {
        if (left)  return 9;
        if (right) return 13;
    }

    // legs
    if (has("upper") && has("leg")) {
        if (left)  return 14;
        if (right) return 17;
    }
    if ((has("lower") && has("leg")) || has("calf")) {
        if (left)  return 15;
        if (right) return 18;
    }

    // feet
    if (has("foot")) {
        if (left)  return 16; // left_foot
        if (right) return 19; // right_foot
    }

    if (has("spine")) return 2; // fallback
    return -1;
}

// ---------------- Forward decls ----------------
static void StartUDPThread(unsigned short port, bool directMode);
static void StopUDPThread();
static void UDPLoop(unsigned short port);

static void CommitSkeleton(const std::vector<glm::quat>& quats,
    const std::vector<glm::vec3>& positions,
    bool positionsValid);

static bool TryParseStudio_TextQP(const std::string& msg, std::vector<glm::quat>& outQ, std::vector<glm::vec3>& outP, bool& outHasPos);
static bool TryParseStudio_JsonLite(const std::string& msg, std::vector<glm::quat>& outQ, std::vector<glm::vec3>& outP, bool& outHasPos);
static bool TryParseStudio_JsonRokoko(const std::string& msg, std::vector<glm::quat>& outQ, std::vector<glm::vec3>& outP, bool& outHasPos);
static bool TryParseRawQuats(const char* data, int bytes, std::vector<glm::quat>& outQ);

static bool TryParseOSC(const char* data, int bytes,
    std::vector<glm::quat>& outQ,
    std::vector<glm::vec3>& outP,
    bool& outHasPos);

// ---------------- OSC parser ----------------
static bool TryParseOSC(const char* data, int bytes,
    std::vector<glm::quat>& outQ,
    std::vector<glm::vec3>& outP,
    bool& outHasPos)
{
    outQ.clear();
    outP.clear();
    outHasPos = false;
    if (bytes <= 0) return false;

    auto parse_one_message = [&](const unsigned char* buf, int len,
        std::vector<glm::quat>& qv,
        std::vector<glm::vec3>& pv,
        bool& hasPos)->bool
        {
            int pos = 0;
            if (pos >= len) return false;
            const char* addr = (const char*)&buf[pos];
            int alen = (int)strlen(addr);
            if (alen <= 0 || alen >= len) return false;
            pos += (int)osc_pad4(alen + 1);

            if (pos >= len) return false;
            const char* tags = (const char*)&buf[pos];
            if (*tags != ',') return false;
            int tlen = (int)strlen(tags);
            pos += (int)osc_pad4(tlen + 1);

            std::string addrLower(addr);
            for (auto& c : addrLower) c = (char)tolower((unsigned char)c);

            bool isRot = (addrLower.find("rotation") != std::string::npos);
            bool isPos = (addrLower.find("position") != std::string::npos) ||
                (addrLower.find("/pos") != std::string::npos);

            std::vector<float> args;
            for (int i = 1; i < tlen; ++i) {
                char t = tags[i];
                if (t == 'f') {
                    if (pos + 4 > len) break;
                    float v = be32f(&buf[pos]);
                    args.push_back(v);
                    pos += 4;
                }
                else if (t == 'i') {
                    if (pos + 4 > len) break;
                    pos += 4;
                }
                else if (t == 's') {
                    if (pos >= len) break;
                    const char* s = (const char*)&buf[pos];
                    int sl = (int)strlen(s);
                    pos += (int)osc_pad4(sl + 1);
                }
                else {
                    pos += 4;
                }
            }

            int bi = MapBoneNameToIndex(addrLower);
            if (bi < 0 || bi >= BONE_COUNT) return true; // onbekend adres => negeren

            if ((int)qv.size() < BONE_COUNT) qv.resize(BONE_COUNT, glm::quat(1, 0, 0, 0));
            if ((int)pv.size() < BONE_COUNT) pv.resize(BONE_COUNT, glm::vec3(0.0f));

            if (isRot && args.size() >= 4) {
                glm::quat q = glm::normalize(glm::quat(args[3], args[0], args[1], args[2]));
                qv[bi] = q;
            }
            if (isPos && args.size() >= 3) {
                pv[bi] = glm::vec3(args[0], args[1], args[2]);
                hasPos = true;
            }
            return true;
        };

    auto parse_bundle = [&](const unsigned char* buf, int len,
        std::vector<glm::quat>& qv,
        std::vector<glm::vec3>& pv,
        bool& hasPos)->bool
        {
            if (len < 16) return false;
            int pos = 0;
            if (memcmp(buf, "#bundle", 7) != 0) return false;
            pos += (int)osc_pad4(strlen("#bundle") + 1);
            if (pos + 8 > len) return false; // time tag
            pos += 8;
            bool any = false;
            while (pos + 4 <= len) {
                uint32_t elemLen = be32(&buf[pos]);
                pos += 4;
                if (elemLen == 0 || pos + (int)elemLen > len) break;
                parse_one_message(&buf[pos], (int)elemLen, qv, pv, hasPos);
                pos += elemLen;
                any = true;
            }
            return any;
        };

    const unsigned char* ub = (const unsigned char*)data;

    if (bytes >= 8 && std::memcmp(data, "#bundle", 7) == 0) {
        bool has = parse_bundle(ub, bytes, outQ, outP, outHasPos);
        if (outQ.size() > BONE_COUNT) outQ.resize(BONE_COUNT);
        if (outP.size() > BONE_COUNT) outP.resize(BONE_COUNT);
        return has && !outQ.empty();
    }
    if (bytes > 1 && data[0] == '/') {
        bool ok = parse_one_message(ub, bytes, outQ, outP, outHasPos);
        if (outQ.size() > BONE_COUNT) outQ.resize(BONE_COUNT);
        if (outP.size() > BONE_COUNT) outP.resize(BONE_COUNT);
        return ok && !outQ.empty();
    }
    return false;
}

// ---------------- JSON (Rokoko Studio Format) parser ----------------
// Verwacht ongeveer:
// {
//   "character": { "bones":[
//       {"name":"Hips","position":{"x":..,"y":..,"z":..},"rotation":{"x":..,"y":..,"z":..,"w":..}},
//       ...
//   ]}
// }
static bool TryParseStudio_JsonRokoko(const std::string& msg,
    std::vector<glm::quat>& outQ,
    std::vector<glm::vec3>& outP,
    bool& outHasPos)
{
    outQ.assign(BONE_COUNT, glm::quat(1, 0, 0, 0));
    outP.assign(BONE_COUNT, glm::vec3(0.0f, 0.001f, 0.0f));
    outHasPos = false;

    auto grab_object_xyz = [](const std::string& s, const std::string& key, size_t from,
        glm::vec3& out, bool& present)->size_t
        {
            present = false;
            out = glm::vec3(0);
            size_t k = find_ci(s, key, from);
            if (k == std::string::npos) return std::string::npos;
            size_t lb = s.find('{', k);
            size_t rb = (lb == std::string::npos ? std::string::npos : s.find('}', lb + 1));
            if (lb == std::string::npos || rb == std::string::npos) return std::string::npos;
            std::string obj = s.substr(lb + 1, rb - lb - 1);

            auto get_val = [&](const char* kk, float& outf)->bool {
                size_t p = find_ci(obj, kk);
                if (p == std::string::npos) return false;
                size_t colon = obj.find(':', p);
                if (colon == std::string::npos) return false;
                std::string tail = obj.substr(colon + 1);
                for (char& c : tail) if (c == ',' || c == '}') c = ' ';
                std::istringstream iss(tail);
                if (iss >> outf) return true;
                return false;
                };

            float x = 0, y = 0, z = 0;
            bool okx = get_val("\"x\"", x);
            bool oky = get_val("\"y\"", y);
            bool okz = get_val("\"z\"", z);
            if (okx && oky && okz) { out = glm::vec3(x, y, z); present = true; }
            return rb + 1;
        };

    auto grab_object_xyzw = [](const std::string& s, const std::string& key, size_t from,
        glm::quat& q, bool& present)->size_t
        {
            present = false;
            q = glm::quat(1, 0, 0, 0);
            size_t k = find_ci(s, key, from);
            if (k == std::string::npos) return std::string::npos;
            size_t lb = s.find('{', k);
            size_t rb = (lb == std::string::npos ? std::string::npos : s.find('}', lb + 1));
            if (lb == std::string::npos || rb == std::string::npos) return std::string::npos;
            std::string obj = s.substr(lb + 1, rb - lb - 1);

            auto get_val = [&](const char* kk, float& out)->bool {
                size_t p = find_ci(obj, kk);
                if (p == std::string::npos) return false;
                size_t colon = obj.find(':', p);
                if (colon == std::string::npos) return false;
                std::string tail = obj.substr(colon + 1);
                for (char& c : tail) if (c == ',' || c == '}') c = ' ';
                std::istringstream iss(tail);
                if (iss >> out) return true;
                return false;
                };

            float x = 0, y = 0, z = 0, w = 1;
            bool okx = get_val("\"x\"", x);
            bool oky = get_val("\"y\"", y);
            bool okz = get_val("\"z\"", z);
            bool odw = get_val("\"w\"", w);
            if (okx && oky && okz && odw) { q = glm::normalize(glm::quat(w, x, y, z)); present = true; }
            return rb + 1;
        };

    bool anyRot = false;
    size_t pos = 0;

    while (true) {
        // Zoek naar "name":"BoneName"
        size_t namePos = find_ci(msg, "\"name\"", pos);
        if (namePos == std::string::npos) break;

        size_t firstQuote = msg.find('"', namePos + 6);
        if (firstQuote == std::string::npos) break;
        size_t secondQuote = msg.find('"', firstQuote + 1);
        if (secondQuote == std::string::npos) break;

        std::string boneName = msg.substr(firstQuote + 1, secondQuote - firstQuote - 1);
        std::string boneLower = tolower_str(boneName);
        int bi = MapBoneNameToIndex(boneLower);
        pos = secondQuote + 1;

        if (bi < 0 || bi >= BONE_COUNT) {
            continue; // onbekende bone
        }

        // Beperk segment tot ongeveer deze bone-entry
        size_t segStart = namePos;
        size_t segEnd = msg.find("}", segStart);
        if (segEnd == std::string::npos) segEnd = msg.size();
        std::string seg = msg.substr(segStart, segEnd - segStart + 1);

        glm::quat q; bool hasQ = false;
        glm::vec3 p; bool hasP = false;

        grab_object_xyzw(seg, "\"rotation\"", 0, q, hasQ);
        grab_object_xyz(seg, "\"position\"", 0, p, hasP);

        if (hasQ) {
            outQ[bi] = q;
            anyRot = true;
        }
        if (hasP) {
            outP[bi] = p;
            outHasPos = true;
        }
    }

    return anyRot;
}

// ---------------- Text / JSON-lite fallback parsers (jouw oude code, licht aangepast) ----------------
// Tekst: "Bone; q=qx,qy,qz,qw; pos=px,py,pz | Bone2; position=...; quat=..."
static bool TryParseStudio_TextQP(const std::string& msg,
    std::vector<glm::quat>& outQ,
    std::vector<glm::vec3>& outP,
    bool& outHasPos)
{
    if (find_ci(msg, "q=") == std::string::npos && find_ci(msg, "quat=") == std::string::npos)
        return false;

    outQ.clear();
    outP.clear();
    outHasPos = false;

    size_t start = 0;
    while (start < msg.size()) {
        size_t sep = msg.find('|', start);
        std::string token = (sep == std::string::npos) ? msg.substr(start) : msg.substr(start, sep - start);
        start = (sep == std::string::npos) ? msg.size() : sep + 1;
        if (token.empty()) continue;

        size_t semi = token.find(';');
        std::string rest = (semi == std::string::npos) ? token : token.substr(semi + 1);

        for (char& c : rest) { if (c == '(' || c == ')' || c == ';') c = ' '; }

        glm::quat q(1, 0, 0, 0);
        glm::vec3 p(0.0f);

        auto parseVec = [](const std::string& s)->glm::vec4 {
            std::istringstream iss(s);
            float a = 0, b = 0, c = 0, d = 0;
            iss >> a >> b >> c >> d;
            return glm::vec4(a, b, c, d);
            };

        {
            size_t qpos = find_ci(rest, "q=");
            if (qpos == std::string::npos) qpos = find_ci(rest, "quat=");
            if (qpos != std::string::npos) {
                size_t eq = rest.find('=', qpos);
                size_t end = rest.find_first_of("|", (eq == std::string::npos ? qpos + 2 : eq + 1));
                std::string vals = rest.substr((eq == std::string::npos ? qpos + 2 : eq + 1),
                    (end == std::string::npos ? rest.size() : end) - (eq == std::string::npos ? qpos + 2 : eq + 1));
                std::replace(vals.begin(), vals.end(), ',', ' ');
                glm::vec4 v = parseVec(vals);
                q = glm::normalize(glm::quat(v.w, v.x, v.y, v.z));
            }
        }
        {
            size_t ppos = find_ci(rest, "position=");
            std::string key = "position=";
            if (ppos == std::string::npos) { ppos = find_ci(rest, "pos="); key = "pos="; }
            if (ppos == std::string::npos) { ppos = find_ci(rest, "p=");   key = "p="; }
            if (ppos != std::string::npos) {
                size_t eq = rest.find('=', ppos);
                size_t end = rest.find_first_of("|", (eq == std::string::npos ? ppos + key.size() : eq + 1));
                std::string vals = rest.substr((eq == std::string::npos ? ppos + key.size() : eq + 1),
                    (end == std::string::npos ? rest.size() : end) - (eq == std::string::npos ? ppos + key.size() : eq + 1));
                std::replace(vals.begin(), vals.end(), ',', ' ');
                std::istringstream iss(vals);
                float x = 0, y = 0, z = 0;
                if (iss >> x >> y >> z) { p = glm::vec3(x, y, z); outHasPos = true; }
            }
        }

        outQ.push_back(q);
        outP.push_back(p);
    }
    return !outQ.empty();
}

static bool TryParseStudio_JsonLite(const std::string& msg,
    std::vector<glm::quat>& outQ,
    std::vector<glm::vec3>& outP,
    bool& outHasPos)
{
    outQ.clear();
    outP.clear();
    outHasPos = false;

    auto grab_array_after_key = [](const std::string& s, const std::string& key, size_t from, std::vector<float>& out) -> size_t {
        out.clear();
        size_t k = find_ci(s, key, from);
        if (k == std::string::npos) return std::string::npos;
        size_t l = s.find('[', k);
        if (l == std::string::npos) return std::string::npos;
        size_t r = s.find(']', l + 1);
        if (r == std::string::npos) return std::string::npos;
        std::string inner = s.substr(l + 1, r - l - 1);
        std::replace(inner.begin(), inner.end(), ',', ' ');
        std::istringstream iss(inner);
        float v;
        while (iss >> v) out.push_back(v);
        return r + 1;
        };

    // Losse blokken [x,y,z,w] en [x,y,z]
    {
        size_t p = 0;
        std::vector<float> nums;
        bool any = false;
        while (true) {
            size_t l = msg.find('[', p);
            if (l == std::string::npos) break;
            size_t r = msg.find(']', l + 1);
            if (r == std::string::npos) break;
            std::string inner = msg.substr(l + 1, r - l - 1);
            std::replace(inner.begin(), inner.end(), ',', ' ');
            nums.clear();
            std::istringstream iss(inner);
            float v;
            while (iss >> v) nums.push_back(v);
            if (nums.size() == 4) outQ.emplace_back(glm::normalize(glm::quat(nums[3], nums[0], nums[1], nums[2])));
            else if (nums.size() == 3) {
                outP.emplace_back(nums[0], nums[1], nums[2]);
                outHasPos = true;
            }
            any = true;
            p = r + 1;
        }
        if (any) {
            if (outP.size() < outQ.size()) outP.resize(outQ.size(), glm::vec3(0, 0.001f, 0));
            return !outQ.empty();
        }
    }

    return false;
}

// RAW: float stream qx,qy,qz,qw
static bool TryParseRawQuats(const char* data, int bytes, std::vector<glm::quat>& outQ)
{
    const int step = 16;
    if (bytes < step) return false;
    int n = bytes / step;
    if (n < 3) return false;

    outQ.clear();
    outQ.reserve(n);
    for (int i = 0; i < n; ++i) {
        float x, y, z, w;
        std::memcpy(&x, data + i * step + 0, sizeof(float));
        std::memcpy(&y, data + i * step + 4, sizeof(float));
        std::memcpy(&z, data + i * step + 8, sizeof(float));
        std::memcpy(&w, data + i * step + 12, sizeof(float));
        glm::quat q = glm::quat(w, x, y, z);
        float l2 = q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z;
        if (l2 < 1e-6f) q = glm::quat(1, 0, 0, 0);
        else q = glm::normalize(q);
        outQ.push_back(q);
    }
    return true;
}

// ---------------- Calibrate ----------------
static void CalibrateRestPose()
{
    std::lock_guard<std::mutex> lk(g_skeletonMutex);
    if (g_skeleton.empty()) {
        std::cout << "[CALIBRATE] No skeleton\n";
        return;
    }
    g_calibrationOffsets.clear();
    g_calibrationOffsets.resize(g_skeleton.size());
    for (size_t i = 0; i < g_skeleton.size(); ++i)
        g_calibrationOffsets[i].offset = glm::inverse(g_skeleton[i].rotation);

    g_isCalibrated.store(true);
    std::cout << "[CALIBRATE] Saved for " << g_skeleton.size() << " bones\n";

    if (g_udpSock != INVALID_SOCKET) {
        const char* msg = "CALIBRATE";
        sendto(g_udpSock, msg, (int)strlen(msg), 0, (sockaddr*)&g_dest, sizeof(g_dest));
    }
}

// ---------------- Commit ----------------
static void CommitSkeleton(const std::vector<glm::quat>& quats,
    const std::vector<glm::vec3>& positions,
    bool positionsValid)
{
    if (quats.empty()) return;

    float alpha = 1.0f;
    if (g_enableSmoothing) {
        auto now = clock_ti::now();
        std::chrono::duration<float> dt = now - g_lastFrameTime;
        g_lastFrameTime = now;
        float delta = std::max(1e-4f, dt.count());
        alpha = 1.0f - std::exp(-delta / g_smoothingTau);
        alpha = std::max(alpha, g_minSlerpAlpha);
    }

    if (g_prevQuats.size() != quats.size())
        g_prevQuats = quats;

    const size_t count = std::min<size_t>(BONE_COUNT, quats.size());

    std::lock_guard<std::mutex> lk(g_skeletonMutex);
    if (g_skeleton.size() < (size_t)BONE_COUNT)
        g_skeleton.resize(BONE_COUNT);

    for (size_t i = 0; i < count; ++i) {
        const glm::quat prev = (i < g_prevQuats.size()) ? g_prevQuats[i] : quats[i];
        const glm::quat smooth = (g_enableSmoothing ? glm::slerp(prev, quats[i], alpha) : quats[i]);
        g_prevQuats[i] = smooth;

        glm::quat finalQ = smooth;
        if (g_isCalibrated.load() && i < g_calibrationOffsets.size())
            finalQ = glm::normalize(smooth * g_calibrationOffsets[i].offset);

        g_skeleton[i].rotation = finalQ;

        if (positionsValid && i < positions.size())
            g_skeleton[i].position = positions[i];

        if (g_skeleton[i].name.empty())
            g_skeleton[i].name = std::string("bone_") + std::to_string(i);
    }

    g_hasPositions.store(positionsValid && positions.size() >= count);
    g_hasReceivedData.store(true);

    // Stuur naar Unity (alleen rotaties)
    SendUnityFrame(quats);
}

// ---------------- UDP Loop ----------------
static void UDPLoop(unsigned short port)
{
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::cerr << "[UDP] WSAStartup failed\n";
        return;
    }
    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) { WSACleanup(); return; }

    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);
    if (bind(sock, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        std::cerr << "[UDP] bind failed:" << WSAGetLastError() << "\n";
        closesocket(sock);
        WSACleanup();
        return;
    }

    g_recvSocket = sock;
    std::cout << "[UDP] Listening on " << port << (g_directMode.load() ? " (RAW)" : " (Studio)") << "\n";

    const int BUF = 8192;
    std::vector<char> buffer(BUF);

    while (g_running.load()) {
        fd_set rd; FD_ZERO(&rd); FD_SET(sock, &rd);
        timeval tv{ 0, 200000 };
        int sel = select((int)sock + 1, &rd, nullptr, nullptr, &tv);
        if (sel <= 0) { continue; }

        if (FD_ISSET(sock, &rd)) {
            sockaddr_in src{}; int slen = sizeof(src);
            int bytes = recvfrom(sock, buffer.data(), (int)buffer.size(), 0, (sockaddr*)&src, &slen);
            if (bytes <= 0) continue;

            std::vector<glm::quat> quats;
            std::vector<glm::vec3> poss;
            bool hasPos = false;
            bool ok = false;
            bool studioParsed = false;

            // Debug preview opslaan
            if (g_debugShowLastPacket.load()) {
                std::string prev(buffer.data(), std::min<size_t>((size_t)bytes, 512));
                for (char& c : prev) if ((unsigned char)c < 32) c = '.';
                std::lock_guard<std::mutex> lk(g_lastPacketMtx);
                g_lastPacketPreview = std::move(prev);
                g_lastPacketHadPos = false; // wordt zo gezet als parser pos vindt
            }

            if (g_directMode.load()) {
                ok = TryParseRawQuats(buffer.data(), bytes, quats);
                if (ok) {
                    poss.resize(quats.size(), glm::vec3(0.0f, 0.001f, 0.0f));
                    studioParsed = false;
                }
            }
            else {
                std::string s(buffer.data(), bytes);

                // 1) JSON-first: Rokoko Studio Format
                ok = TryParseStudio_JsonRokoko(s, quats, poss, hasPos);
                studioParsed = ok;
                if (ok && hasPos) {
                    std::lock_guard<std::mutex> lk(g_lastPacketMtx);
                    g_lastPacketHadPos = true;
                }

                // 2) OSC fallback
                if (!ok) {
                    ok = TryParseOSC(buffer.data(), bytes, quats, poss, hasPos);
                    studioParsed = ok;
                    if (ok && hasPos) {
                        std::lock_guard<std::mutex> lk(g_lastPacketMtx);
                        g_lastPacketHadPos = true;
                    }
                }

                // 3) Text fallback
                if (!ok) {
                    ok = TryParseStudio_TextQP(s, quats, poss, hasPos);
                    studioParsed = ok;
                    if (ok && hasPos) {
                        std::lock_guard<std::mutex> lk(g_lastPacketMtx);
                        g_lastPacketHadPos = true;
                    }
                }

                // 4) JSON-lite fallback
                if (!ok) {
                    ok = TryParseStudio_JsonLite(s, quats, poss, hasPos);
                    studioParsed = ok;
                    if (ok && hasPos) {
                        std::lock_guard<std::mutex> lk(g_lastPacketMtx);
                        g_lastPacketHadPos = true;
                    }
                }

                // 5) RAW fallback
                if (!ok) {
                    ok = TryParseRawQuats(buffer.data(), bytes, quats);
                    hasPos = false;
                    studioParsed = false;
                    if (ok) poss.resize(quats.size(), glm::vec3(0.0f, 0.001f, 0.0f));
                }
            }

            if (!ok) continue;

            // Studio connection stats
            if (!g_directMode.load() && studioParsed) {
                g_studioLastPacketTime = clock_ti::now();
                g_studioConnected.store(true);
                g_studioRxCount.fetch_add(1, std::memory_order_relaxed);

                char ipbuf[INET_ADDRSTRLEN] = { 0 };
                inet_ntop(AF_INET, &src.sin_addr, ipbuf, sizeof(ipbuf));
                std::lock_guard<std::mutex> lk(g_statMtx);
                g_lastSenderIP = ipbuf;
                g_lastSenderPort = ntohs(src.sin_port);
            }

            CommitSkeleton(quats, poss, hasPos);
        }
    }

    closesocket(sock);
    g_recvSocket = INVALID_SOCKET;
    WSACleanup();
}

static void StartUDPThread(unsigned short port, bool directMode)
{
    if (g_running.load()) return;
    g_directMode.store(directMode);
    g_listenPort.store(port);
    g_running.store(true);

    // reset studio status bij start
    g_studioConnected.store(false);
    g_studioRxCount.store(0);
    g_studioLastPacketTime = clock_ti::now();
    {
        std::lock_guard<std::mutex> lk(g_statMtx);
        g_lastSenderIP = "-";
        g_lastSenderPort = 0;
    }

    g_udpThread = std::thread(UDPLoop, port);
}

static void StopUDPThread()
{
    if (!g_running.load()) return;
    g_running.store(false);
    if (g_recvSocket != INVALID_SOCKET) {
        closesocket(g_recvSocket);
        g_recvSocket = INVALID_SOCKET;
    }
    if (g_udpThread.joinable()) g_udpThread.join();
}

// ---------------- MAIN ----------------
int main()
{
    // Start: Studio mode (JSON/OSC/Text)
    StartUDPThread(STUDIO_PORT, false);

    // Unity UDP
    InitUnityStreamer("127.0.0.1", 6000);

    // GLFW/ImGui
    if (!glfwInit()) { std::cerr << "GLFW init failed\n"; return -1; }
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 1);
    GLFWwindow* window = glfwCreateWindow(1000, 700, "MarinosMoCapReceiver (MMCR)", nullptr, nullptr);
    if (!window) { std::cerr << "Window create failed\n"; return -1; }
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glClearColor(0.1f, 0.12f, 0.14f, 1.0f);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::StyleColorsDark();
    ImGui_ImplGlfw_InitForOpenGL(window, true);
    ImGui_ImplOpenGL3_Init("#version 130");

    // Voor RX-rate indicatie
    uint64_t lastCountShown = 0;
    auto lastShownTime = clock_ti::now();
    float rxHzSmoothed = 0.0f;

    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        int w, h;
        glfwGetFramebufferSize(window, &w, &h);
        if (h == 0) h = 1;
        glViewport(0, 0, w, h);

        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        const float aspect = (float)w / (float)h;
        const float fov = 45.0f;
        const float np = 0.1f, fp = 100.f;
        const float top = tanf(glm::radians(fov * 0.5f)) * np;
        const float right = top * aspect;
        glFrustum(-right, right, -top, top, np, fp);

        DrawSkeletonHierarchical();

        // Connection timeout check (Studio-mode)
        if (!g_directMode.load()) {
            auto now = clock_ti::now();
            float since = std::chrono::duration<float>(now - g_studioLastPacketTime).count();
            if (since > 5.0f) g_studioConnected.store(false); // iets ruimer
        }

        // RX-rate (ongeveer)
        {
            auto now = clock_ti::now();
            float dt = std::max(1e-3f, std::chrono::duration<float>(now - lastShownTime).count());
            if (dt >= 0.5f) {
                uint64_t cur = g_studioRxCount.load();
                float hz = (float)(cur - lastCountShown) / dt;
                rxHzSmoothed = 0.6f * rxHzSmoothed + 0.4f * hz;
                lastCountShown = cur;
                lastShownTime = now;
            }
        }

        // UI
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        ImGui::Begin("MoCap Controls", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
        ImGui::Text("Listening: %u", g_listenPort.load());
        bool raw = g_directMode.load();
        if (ImGui::Checkbox("RAW suit mode (5000)", &raw)) {
            StopUDPThread();
            StartUDPThread(raw ? RAW_PORT : STUDIO_PORT, raw);
        }
        if (ImGui::Button("Restart UDP")) {
            StopUDPThread();
            StartUDPThread(g_directMode.load() ? RAW_PORT : STUDIO_PORT, g_directMode.load());
        }
        if (ImGui::Button("Calibrate (T-pose)")) CalibrateRestPose();

        ImGui::Checkbox("Smoothing enabled", &g_enableSmoothing);
        ImGui::SliderFloat("Tau (s)", &g_smoothingTau, 0.005f, 0.5f);
        ImGui::SliderFloat("Min alpha", &g_minSlerpAlpha, 0.0f, 1.0f);

        // Studio connection panel
        if (!g_directMode.load()) {
            bool ok = g_studioConnected.load();
            ImVec4 col = ok ? ImVec4(0.1f, 0.8f, 0.2f, 1.0f) : ImVec4(0.9f, 0.2f, 0.2f, 1.0f);
            ImGui::Separator();
            ImGui::TextColored(col, "Rokoko Studio: %s", ok ? "Connected" : "Disconnected");

            std::string ip;
            uint16_t prt;
            { std::lock_guard<std::mutex> lk(g_statMtx); ip = g_lastSenderIP; prt = g_lastSenderPort; }
            ImGui::Text("Last sender: %s:%u", ip.c_str(), (unsigned)prt);
            ImGui::Text("Studio RX ~ %.1f Hz", rxHzSmoothed);
        }
        else {
            ImGui::Separator();
            ImGui::Text("RAW mode active (no Studio connection check).");
        }

        ImGui::Text("Has data: %s", g_hasReceivedData.load() ? "YES" : "NO");
        ImGui::Text("Positions: %s", g_hasPositions.load() ? "YES" : "NO");
        ImGui::Text("Mode: %s", g_directMode.load() ? "RAW" : "Studio");

        // Debug last packet
        bool dbg = g_debugShowLastPacket.load();
        if (ImGui::Checkbox("Debug: show last packet", &dbg)) g_debugShowLastPacket.store(dbg);
        if (g_debugShowLastPacket.load()) {
            std::string prev;
            bool hadPos = false;
            { std::lock_guard<std::mutex> lk(g_lastPacketMtx); prev = g_lastPacketPreview; hadPos = g_lastPacketHadPos; }
            ImGui::Text("Last packet had pos: %s", hadPos ? "YES" : "NO");
            ImGui::BeginChild("pkt", ImVec2(0, 120), true);
            ImGui::TextUnformatted(prev.c_str());
            ImGui::EndChild();
        }

        ImGui::End();

        DrawBoneDataWindow();

        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(window);

        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    StopUDPThread();
    ShutdownUnityStreamer();

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
