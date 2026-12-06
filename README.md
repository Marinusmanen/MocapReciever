# MocapReciever

A Windows C++ application that receives live motion capture data from a
Rokoko suit and shows it as a moving stick-figure skeleton in real time.

> **Status:** Work in progress. Streaming the data into Unity is the goal,
> but **it does not work with Unity yet.** The receiver already sends the
> bone rotations out over UDP (to `127.0.0.1:6000`), but there is no working
> Unity side that uses them yet.

## How it works
1. Start the application. It opens a window and starts listening on UDP
   port **14043** (shown in the window as "Listening").
2. Open Rokoko Studio and set up live streaming to the computer that runs
   this app (its IP address and port 14043). Make sure the computer and the
   suit are on the same Wi-Fi network.
3. When data arrives, the window shows "Rokoko Studio: Connected" and the
   skeleton follows the movements of the suit.
4. Stand in a T-pose and press **Calibrate (T-pose)** to set the current pose
   as the neutral pose.

## Features
- Receives UDP data from Rokoko Studio (port 14043) or a raw quaternion
  stream (port 5000, "RAW suit mode" checkbox)
- Reads several data formats: Rokoko Studio JSON, OSC, plain text and raw
  binary quaternions
- Maps the incoming bones to a 20-bone skeleton (pelvis, spine, neck, head,
  arms, legs)
- Smoothing of the movement (quaternion slerp) with adjustable settings
- T-pose calibration
- Debug window with the bone rotations and a preview of the last packet
- Sends the rotations as UDP packets to `127.0.0.1:6000` (for Unity, later)

## Technical overview
- **Language:** C++ (Visual Studio 2022 solution, Windows only)
- **Windowing and graphics:** GLFW and OpenGL (the skeleton is drawn as lines)
- **User interface:** Dear ImGui
- **Math:** GLM (quaternions for the bone rotations)
- **Networking:** UDP sockets with Winsock2
- **Structure:**
  - A background thread receives UDP packets and tries the parsers one by one
    until one understands the packet (`MocapReciever1.cpp`).
  - The result is smoothed and calibrated, then stored in a shared skeleton
    protected by a mutex (`MoCapData.cpp/.h`).
  - The main loop draws the skeleton by walking the bone hierarchy and
    rotating each bone by its parent's rotation (`SkeletonDrawer.cpp`).
  - `UDPStreamer.cpp` sends the rotations to Unity.

## Build and run
The project is a Visual Studio 2022 solution:
`RokokoMocap Reciever project/MocapReciever1/MocapReciever1.sln`

It needs these libraries, which are not included in the repo:
- [GLFW](https://www.glfw.org/) 3.4
- [GLM](https://github.com/g-truc/glm)
- [Dear ImGui](https://github.com/ocornut/imgui) (with the GLFW and OpenGL3
  backends)

The include and library paths in the project file currently point to folders
on my own computer, so after cloning you need to update them in the project
properties (C/C++ → Additional Include Directories, Linker → Additional
Library Directories) and re-add the ImGui source files.

The folder `MocapReciever` next to it is an earlier, simpler prototype.

## A note on AI assistance
This is one of my first C++ projects, and parts of the code were written with
the help of AI tools. I'm using the project to learn C++, and I understand
some parts better than others. I'm continuing to work through the rest.

## Known limitations / next steps
- Does not work with Unity yet (planned)
- Windows only
- The skeleton is a simple stick figure, not a character model
- The bone lengths are fixed, so it does not adapt to different body sizes
- Build paths are hardcoded and need to be changed on other computers
