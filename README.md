# MocapReciever

A C++ application that receives live motion capture data from a Rokoko suit
and uses it to animate a 2D mannequin in real time.

> **Status:** Work in progress. Streaming the data into Unity is the goal,
> but **it does not work with Unity yet.**

## How it works
1. Start the application.
2. Connect a Rokoko suit to it. [how: Rokoko Studio live streaming? UDP port?]
3. The mannequin on screen follows the movements of the suit.

## Technical overview
- Language: C++ [standard, e.g. C++17]
- Graphics/windowing: [library, e.g. SFML / SDL / raylib]
- Networking: [protocol and port the data arrives on]
- Data format: [e.g. JSON from Rokoko Studio, which joints are used]
- Structure: [main loop → receive data → update skeleton → draw]

## Build and run
[compiler, dependencies, build command]

## A note on AI assistance
This is one of my first C++ projects, and parts of the code were written with
the help of AI tools. I'm using the project to learn: I've worked through
[networking / parsing / drawing] to understand how it works, and
[what you changed or debugged yourself]. Some parts I still understand better
than others, and I'm continuing to go through the rest.

## Known limitations / next steps
- Does not work with Unity yet (planned)
- [e.g. only 2D, only some joints supported]
