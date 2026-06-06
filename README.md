# xyprx11-compositor

A lightweight X11 compositor and tiling window manager inspired by Hyprland.

## Features
- X11 compositing with `XComposite` and `XRender`
- Tiled workspace layout and floating dialogs
- Four workspaces with quick switching
- Focus navigation and window swapping
- Simple Hyprland-style gaps, borders, and background rendering
- Root-level keybinds for launch, layout toggle, kill, and workspace control

## Build

### Linux
Requires a Linux environment with X11 development headers.

```sh
mkdir -p build
cd build
cmake ..
cmake --build .
```

### Windows
Requires CMake and a compatible C++ toolchain (Visual Studio or MSVC).

```powershell
mkdir build
cd build
cmake ..
cmake --build .
```

## Run

### Linux
```sh
./xyprx11-compositor
```

### Windows
```powershell
.\xyprx11-compositor.exe
```

> Note: On Linux this program uses X11 compositing and tiling behavior. On Windows it uses Win32 global hotkeys and window positioning to create a Hyprland-like tiling workspace manager.
