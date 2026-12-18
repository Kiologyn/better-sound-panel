# Better Sound Panel

A [Windhawk](https://windhawk.net) mod for Windows 11. It reworks the Sound output page of Quick
Settings (the arrow next to the volume slider, or Win+Ctrl+V). The page keeps its system look: the
mod changes and adds elements instead of replacing it.

<img src="docs/screenshot.png" alt="The Sound output page with the mod" width="560">

- **Input device**: a new section with microphones and other input devices, built like the output
  list.
- **A click** on a device makes it the default device. A click on a disabled device enables it
  first.
- **Volume sliders** for the default output and input device, each with a mute button.
- **On/off switch** on every device to disable or enable it.
- **Disabled devices**: the eye button next to a section title shows them, dimmed. Unplugged devices
  are never shown.
- **Right click** on a device: set as default, disable or enable.
- **Spatial sound** is hidden. The volume mixer stays as it is.
- **Taller page**: the page grows with its devices, up to twice the height of the main Quick
  Settings page, before it starts to scroll. It shrinks again when there is less to show.
- **Hide on focus loss** (optional): Quick Settings take the focus when they open, also from the
  tray, and close as soon as another window takes it.

When the mod is disabled, the page goes back to how it was.

## Install

1. Install [Windhawk](https://windhawk.net).
2. Open [`better-sound-panel.wh.cpp`](better-sound-panel.wh.cpp) in this repository and copy its
   contents.
3. In Windhawk, click **Create a new mod**, replace the code with the copied contents, then click
   **Compile Mod** and **Exit editing mode**.

## Settings

| Setting | Default |
| --- | --- |
| Hide Spatial sound | On |
| Show input devices | On |
| Disable and enable devices (switches, eye button, menu items) | On |
| Hide on focus loss | Off |
| Maximum page height | 200% of the system height |

## Requirements

Windows 11, 64-bit. Tested on build 26300.

## License

[GPL-3.0](LICENSE)
