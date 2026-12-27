# BetterWiperBlades

**Every car in GTA VI drives like its wiper blades are ten years old. This fixes that.**

BetterWiperBlades adds a slider for the streaks your wipers leave on the windshield, so you can see the road in first person when it rains. Turn them down, turn them off, or leave them as the game made them.

*Created by Sheets and Claude. Open source.*

## Features

- **Slider from 0 to 100**, in steps of 10. 0 is no streaks, 100 is the game default.
- **Changes show right away.** No restart needed.
- **Only the wiper streaks change.** Dirt and mud on your car are left alone.
- **At 100, the mod gets out of the way** and the game draws its own streaks.
- **No game files are changed**, and no game code is included.

## Requirements

- GTA VI on PC through **VODKA Continued**
- [Kerosene](https://github.com/ACDevkit/Kerosene) for the in-game slider (optional: without it, use the `.ini` file)

Tested with game version 1.0.2.1, VODKA Continued 1.1.2 Beta 3, Kerosene 0.15.0-alpha and a Radeon RX 9070 XT, in single-player. Other versions and launchers haven't been tested.

## Install

1. Close the game.
2. Download `BetterWiperBlades-1.0.0.zip` from the Releases page.
3. Copy `BetterWiperBlades.dll` and `BetterWiperBlades.ini` into the `mods` folder inside your VODKA Continued folder.
4. Start the game and turn the slider down. The mod starts at 100, the game default, so nothing looks different until you do.

To uninstall, close the game and delete every file in `mods` that starts with `BetterWiperBlades`.

## Use

**In the game:** open Kerosene and go to **Addons > Wipers**, then move **Streak Intensity**. Your setting is saved for next time.

**Without Kerosene:** open `BetterWiperBlades.ini` in Notepad and change this line. If the game is running, the change shows up within a second or two of saving.

```ini
intensity = 100
```

| Setting | What you get |
| --- | --- |
| 0 | No streaks |
| 10 to 20 | Barely visible |
| 50 | About half strength |
| 100 | Game default (where the mod starts) |

## Streaks flickering?

If the streaks blink on and off as the wipers move, check Kerosene's **Vehicle > Protection & Repair > Always Clean** and turn it **off**. It dries and cleans your car twice a second, which wipes the streaks away mid-sweep. This happens with or without BetterWiperBlades.

## Troubleshooting

The **Status** line under Addons > Wipers tells you what the mod is doing:

| Status | Meaning |
| --- | --- |
| Live | The slider is working on the wipers right now |
| Live (wipers idle) | Working, but no wipers are being drawn |
| Waiting for the wipers | Ready. Get in a car in the rain |
| Game default (hands off) | The slider is at 100 |
| Loading | The game hasn't loaded its wiper effect yet |
| Wiper shader not found | Your game version probably isn't supported |
| Not working: see log | Something went wrong. The game is left as it was |

**A game update can stop the mod from working.** It looks for one exact wiper effect. If the game's version changes, the mod does nothing until it's updated.

**Reporting a problem?** Open an issue with your game version, launcher version, graphics card and the file `BetterWiperBlades.log` from your `mods` folder.

## How it works

The game draws the streaks with one small shader (a program that runs on your graphics card). When the game loads that shader, the mod makes ten edited copies in memory, one for each slider step below 100, and swaps in the one you picked whenever the wipers are drawn.

The mod contains only the edits, not the shader. Before using an edited copy, it checks that the result is exactly what was tested. If anything doesn't match, it leaves the game's own shader alone.

## Build it yourself

You need [Zig](https://ziglang.org/download/) 0.17.1. Run this in the repo folder, all on one line:

```sh
zig cc -target x86_64-windows-gnu -O2 -s -shared -o BetterWiperBlades.dll src/betterwiperblades.c src/shader_edit.c third_party/libdeflate/lib/deflate_compress.c third_party/libdeflate/lib/deflate_decompress.c third_party/libdeflate/lib/adler32.c third_party/libdeflate/lib/crc32.c third_party/libdeflate/lib/utils.c third_party/libdeflate/lib/x86/cpu_features.c -lpsapi
```

With that Zig version, you should get the same DLL as the release, byte for byte.

## License and credits

BetterWiperBlades is open source under the [MIT License](LICENSE). Use it, change it and share it, just keep the license notice.

- Created by **Sheets and Claude**
- In-game menu by [Kerosene](https://github.com/ACDevkit/Kerosene) (MIT)
- Compression by [libdeflate](https://github.com/ebiggers/libdeflate) (MIT)

Full notices are in [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt).

This is an unofficial fan-made mod. It isn't affiliated with or endorsed by Rockstar Games or Take-Two Interactive.
