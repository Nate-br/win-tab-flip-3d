# Win+Tab Flip 3D

A hardware-accelerated 3D virtual desktop switcher for Windows 11 ([Windhawk](https://windhawk.net/) mod) that replaces **Win+Tab** with an **Alt+Tab Flip 3D**–styled Cover Flow / 3D switcher while leaving **Alt+Tab** untouched for window switching.

## Features

* **5 3D Switcher Styles:**
  * **iTab (Cover Flow on glossy floor)** *(default — matches Alt+Tab Flip 3D)*
  * **Cover Flow**
  * **Flip 3D stack**
  * **Carousel**
  * **Grid (Mission Control)**
* **Live Desktop Backdrop:** Uses DirectComposition & DWM thumbnails (`Progman` / `WorkerW`) so live/animated wallpapers remain visible behind the switcher.
* **Clean Virtual Desktop Previews:** Captures your current desktop live when opening **Win+Tab**, caches desktop snapshots in the background, and renders clean wallpaper + window previews for unvisited desktops.
* **Fast Desktop Management:** Create new desktops (`N` or the **+ New Desktop** card), close individual desktops (`Delete` / `Backspace` / `×`), or close all other desktops at once (`Shift+Delete` / **Close others**).
* **Low Idle Overhead:** Stops the render timer automatically once animations settle, skips redundant D2D HUD redraws and idle background captures, and frees overlay GPU/WIC buffers when closed.

## Controls

| Input | Action |
|---|---|
| `Win+Tab` | Open switcher (or step forward while holding `Win`) |
| `Win+Shift+Tab` | Open / step backward |
| `Arrow keys` / `Mouse wheel` | Browse virtual desktops |
| `Click card` | Center card (click centered card to switch) |
| `Enter` / `Space` / `1–9` | Switch to selected (or numbered) desktop |
| `N` / `+ New Desktop` card | Create and switch to a new virtual desktop |
| `Delete` / `Backspace` / `×` | Close selected desktop (when >1 exists) |
| `Shift+Delete` / `Shift+Backspace` / `Close others` | Close all desktops except the selected one |
| `Esc` / `Click outside` / `Win+Tab` | Cancel and close |

## Installation (Windhawk)

1. Install [Windhawk](https://windhawk.net/).
2. Open Windhawk → **Explore** → **Create a new mod**.
3. Copy the contents of [`win-tab-flip-3d.wh.cpp`](win-tab-flip-3d.wh.cpp) into the editor and click **Compile mod**.
4. Exit the editor and enable the mod.

## Compatibility

* Tested on **Windows 11 (Build 26300 / 24H2+)** with fallback support for Windows 11 22H2/23H2 (`IVirtualDesktopManagerInternal`).

## License

[MIT](LICENSE)
