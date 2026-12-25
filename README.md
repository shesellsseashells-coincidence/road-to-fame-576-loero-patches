# Road to Fame fix mod

An unofficial fix mod for the 2005 PC racing game **Road to Fame**. It adds windowed mode, any resolution and aspect ratio, a widescreen HUD, a longer draw distance and a free cam, and it fixes several rendering and performance problems in the original engine.

The mod is a single `dinput8.dll` that the game loads from its own folder. It patches `RTF.exe` in memory only, so the game files on disk stay untouched. Delete the DLL and the game is back to its original state.

This repository does not contain any game files. You need your own copy of the game.

## Features

**Display**
- Windowed and borderless windowed mode, or the original full screen.
- Any resolution, including the desktop resolution. Tested at 5:4, 4:3, 16:10, 16:9 and 21:9.
- 3D view fills the whole screen (Hor+). No Windows DPI blur at 125% or 150% scaling.

**Widescreen interface**
- Menus stay centred in 4:3 at full height instead of being cut off at the bottom.
- The race HUD (lap counter, timer, position bar, opponent portraits, speedometer) is spread to the screen edges.
- Text and the mouse cursor keep their 4:3 proportions. Menu transitions cover the whole menu.
- The intro video, logos, loading screens and the intro comic are shown in their original proportions instead of stretched.
- 3D car previews in the garage menus and the menu mouse positions line up with the shifted menus.

**Graphics**
- Longer draw distance and fog distance (4x by default).
- Off-screen culling widened for wide screens, so scenery at the screen edges no longer pops in when turning.

**Performance**
- The engine tested every light and glow for occlusion and then spun until the GPU returned the result. On light-heavy tracks the CPU sat idle for most of each frame. The mod issues one query per light and uses the result from the previous frame. On Neon Chamber the start of a race went from about 10 to about 120 frames per second on the test machine.

**Free cam**
- Press **F8** during a race to fly around the track. Details below.

**Diagnostics**
- Optional `rtf_mod.log` with what the mod changed, and, if the game hangs or crashes, where it happened.

## Installation

1. Download `dinput8.dll` and `rtf_mod.ini` from the [Releases](../../releases) page, or build them yourself (see below).
2. Copy both files into the game folder, next to `RTF.exe`.
3. Edit `rtf_mod.ini` to set your resolution and window mode.
4. Start the game as usual.

To uninstall, delete or rename `dinput8.dll`.

The mod only works with the `RTF.exe` build dated 2005-02-28 (1 097 728 bytes). With any other version it checks the code first and skips the patches it cannot apply, and writes that to the log.

## Settings (`rtf_mod.ini`)

| Section / key | Meaning |
|---|---|
| `[Display] Mode` | 0 = original full screen, 1 = window, 2 = borderless window |
| `Width`, `Height` | Resolution, for example 1920 x 1080. 0 = from the game menu, -1 = desktop resolution |
| `HudFix` | 1 = widescreen menus and HUD, 0 = original layout |
| `DrawDistancePercent` | Object draw distance in % (100 = original at the highest quality). Default 400 |
| `FogDistancePercent` | Fog distance in %. Default 400 |
| `CullWidthPercent` | Off-screen culling. 0 = automatic from the aspect ratio. A value in % (100 = original) forces your own |
| `AsyncLights` | 1 = light occlusion tests without waiting for the GPU. 0 = original behaviour |
| `[FreeCam] Key` | Free cam key as a Windows virtual-key code (119 = F8) |
| `SpeedPercent` | Free cam flight speed in % |
| `MouseSensitivity`, `InvertMouseY` | Free cam mouse settings |
| `[Mod] Log` | 1 = write diagnostics to `rtf_mod.log` |
| `CrashLog` | 1 = on a hang or crash, log the code location, module and memory use |

Examples:
- 1600x900 window: `Mode=1`, `Width=1600`, `Height=900`
- Borderless full screen at native resolution (easy Alt+Tab): `Mode=2`, `Width=-1`, `Height=-1`
- Real full screen at 1920x1080: `Mode=0`, `Width=1920`, `Height=1080`

When `Width` and `Height` are set, the resolution option in the game menu has no effect.

## Free cam

Press **F8** during a race.

- **W / S / A / D**: fly
- **E** or **Space**: up, **Q** or **C**: down
- **Mouse** or **arrow keys**: look around
- **Shift**: faster, **Ctrl**: slower, **+ / -**: change speed
- **F8** again: back to the normal camera

Car controls are blocked while the free cam is on. The race keeps running, so opponents keep driving.

## Known limitations

- On screens wider than 4:3, menus use the centre of the screen and the sides are black. This keeps the menu artwork undistorted.
- The occlusion fix makes light glows react one frame later than in the original. In testing this was not visible.

## Building

The mod is plain C with no dependencies beyond the Windows SDK headers. It is built as a 32-bit DLL with the Zig C compiler:

```powershell
python -m pip install ziglang
.\build.ps1 -Python python
```

The result is `build\dinput8.dll`.

## How it works

`dinput8.dll` forwards all DirectInput calls to the system `dinput8.dll`. When it loads, it checks known bytes in `RTF.exe`, then:

- hooks a few OpenGL, window and DirectInput imports through the import table,
- patches specific instructions and constants in memory (resolution switch, 2D scale, font scale, culling constants, draw distance multiplier, video window size, occlusion query loop).

Every patch first compares the original bytes and is skipped if they do not match. The source is commented with the addresses it touches.

## Disclaimer

This is a fan-made, unofficial mod. It is not affiliated with or endorsed by the developers or publishers of Road to Fame. All trademarks belong to their owners. Use it at your own risk.

## License

[MIT](LICENSE)
