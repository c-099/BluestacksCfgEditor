# BlueStacks DInput8 Wrapper

This folder contains the native `dinput8.dll` wrapper used by
`BluestacksCfgEditor`.

The wrapper is installed into the BlueStacks application folder as
`dinput8.dll`. At runtime it forwards normal DirectInput calls to the system
`dinput8.dll`, then hooks selected `HD-Player.exe` functions to apply the Brawl
Stars input fixes controlled by the editor.

## Relationship to BluestacksCfgEditor

- The editor writes wrapper settings to
  `<BlueStacks data root>\Engine\UserData\dinput8-config.json`.
- The wrapper reads the same `dinput8-config.json` file.
- When saving live configs, the editor also writes a reload marker beside the
  active packages live config:
  `<BlueStacks data root>\Engine\UserData\InputMapper\UserFiles\<package name>.cfg.reload`.
- The wrapper's hotload thread watches that marker's write time instead of
  watching the config JSON directly. When the marker is created or touched, the
  wrapper reloads the Brawl Stars config from disk; this avoids accidental
  reload loops from BlueStacks writing the config as part of its own apply path.
- The editor release bundles a built `dinput8.dll` plus `install-wrapper.bat`
  and `uninstall-wrapper.bat` for managing it in the BlueStacks application
  folder.

## Fixed Color Matcher

BlueStacks uses an internal Imgd color-marker matcher while applying game
control mappings. For Brawl Stars, the wrapper replaces the affected matcher
path with a fixed implementation that scans the runtime vertex/color data and
returns the matching marker indices expected by `HD-Player.exe`.

This fix keeps the working runtime behavior from the original patch, including
the indexed-triangle handling and cursor advance behavior needed to avoid
repeating the same marker.

Credit for the original color-matcher fix, and for the idea to apply it through
a `dinput8.dll` wrapper, goes to Discord user `emilian2470`.

## IMGD Match Debug Output

With the `gImgdMatchDebugOutputEnabled` wrapper setting enabled (default on),
every successful image match prints to the wrapper debug console.

For `DetectColor` images the cfg `MatchColor` is the color the matcher searches
for, so it is reported directly:

```text
IMGD match imageId=Feet crc=0x9F5EF109 color=0x48E03400 detectColor=1
```

For texture-CRC images the visible color is produced while the game draws the
sprite (a mostly-white texture tinted by vertex colors), so the wrapper reports
the vertex colors around the triangle that the image's `TextureCoord` selected
in the same draw call:

```text
IMGD match imageId=Najia crc=0x5F05BE37 detectColor=0
IMGD tri uv=((0.3987,0.9401),(0.4125,0.9446),(0.4042,0.9470)) centroid=(0.4051,0.9439)
IMGD slot3 tri vids=(1204,1205,1206) colors=(0x87CEEB7F,0x87CEEB7F,0x87CEEB7F)
IMGD slot3 maxVerts=3912 scanned=3912 distinct=6 top: 0xFFFFFFFF x2048, 0x87CEEB7F x1024, ...
IMGD alt state@... top: ...
```

`IMGD tri` shows which atlas sprite the tracked quad is, `IMGD slot3` shows the
tint colors that BlueStacks' color detection would search for (the histogram
lists the most frequent vertex colors of the draw call), and `IMGD alt` lists
other color streams near the detect context in case the game packs the tint in
a different attribute slot. No GL calls are made in this path; everything is
read from the engine's own cached attribute states.

Two related wrapper settings:

- `gImgdColorSlotFallbackEnabled` (default on) — when the marker color is not
  found in attribute slot 3 (the stream stock BlueStacks searches), the
  wrapper's matcher retries the same triangle scan on the other color streams
  of the same draw call. Brawl Stars sprite batches carry tint colors in slot
  2 with an interleaved vertex layout.
- `gImgdColorMatchIgnoreAlpha` (default on) — the matcher compares only RGB and
  ignores the alpha byte of both the cfg `MatchColor` and the vertex color, so
  pulsing/animated tints keep matching.

## Image Detection Throttle

BlueStacks re-arms its image detection pass every 200 ms inside
`imgdOnFrameEnd` (`cmp rcx, 30D40h`, 200000 us). The wrapper setting
`gImgdDetectThrottleMs` (default `200`) rewrites that immediate at startup and
whenever the wrapper settings reload:

- lower values (for example `50`) check images more often;
- `0` runs the pass on every frame where detection is pending;
- higher values reduce detection frequency.

The wrapper locates the compare through the `imgdOnFrameEnd` prologue, with the
verified RVA `0x400E24` as a fallback. If the instruction cannot be located, the
BlueStacks default is left untouched and the wrapper logs it to the debug
console. Values are clamped to `0`-`10000` ms.

## MOBA Skill Aim Compensation

BlueStacks computes MOBA skill aim through `ImapMOBASkillComputeAimCoords`. The
wrapper hooks it, lets the original math run, then adjusts the aim endpoint: directional reach, north diagonal rotation, short-aim extension, and horizontal
edge bias.

### Space charge and right-click aim

In the config editor, set the attack `MOBASkill` control's `KeyActivate` to
`MouseRButton` and `KeyActivate_alt1` to `Space`. Clear the `Key` field on the
separate Space Tap in the same scheme so both buttons share one skill touch. This binding
pair enables the behavior on HD-Player 5.22.286.1003.

Hold Space to charge at the center of the virtual stick. Right-click during
the charge to start aiming with the same touch. Aim stays enabled for that
shot. Releasing right-click fires at any aim length. If Space stays held after
firing, the next charge
starts at center after the delay in Wrapper Settings
(`gMOBASkillRechargeDelayMs`, default `100` ms, range `0`–`10000` ms).
Set it to `0` for immediate recharge once BlueStacks releases the shot.
Releasing Space while charging at center fires the shot. Right-click by itself
aims and fires as usual.

### Aim azimuth

With the MOBA skill stick radius set to `13.5`, tune
`gMOBASkillSouthReachScale` in Wrapper Settings. It defaults to `18 / 13.5`
as a starting estimate. The wrapper scales the original aim displacement on
both axes using a smooth blend from `1.0` at north to the configured scale at
south. Set it to `1.0` to disable reach scaling. Short boosts and edge bias use the original aim length. The north diagonal
correction is controlled by `gMOBASkillNorthDiagonalCorrectionDegrees`.

The directional corrections use the absolute value of the signed aim azimuth:

```text
azimuth = atan2(aimDeltaX, -aimDeltaY)   // 0 = forward, 90 = horizontal, 180 = straight down
```

### Short-aim extension

The short boost multiplies the rotated aim displacement on both axes. It uses
the original aim length to fade each directional bonus to zero before blending
the north and south bonuses by azimuth. The normal directional reach scale and
the short boost multiply together.

- `gMOBASkillShortAimNorthScale` and `gMOBASkillShortAimSouthScale` control maximum
  short-aim gain. Both default to about `1.3333`. Use `1.0` to disable either side.
- `gMOBASkillShortAimNorthFadeEnd` and `gMOBASkillShortAimSouthFadeEnd` control
  where each boost ends, in screen-percent aim length. Both default to `12`.

The old per-axis boost values were additive screen offsets and are retired.

### Edge correction

The edge term shifts only the X component when the character is inside a
horizontal edge zone. This counters the aim drifting toward the screen interior
when the character stands against an edge.

The correction ramps linearly from `0` at the inner end of the zone to full
strength at the edge anchor:

```text
left  zone: [gMOBASkillLeftEdgeXPercent,  gMOBASkillLeftEdgeXPercent  + gMOBASkillEdgeThresholdPercent]
right zone: [gMOBASkillRightEdgeXPercent - gMOBASkillEdgeThresholdPercent, gMOBASkillRightEdgeXPercent]
```

`gMOBASkillMaxAimXBiasPercent` is the lateral offset at
`gMOBASkillAimBiasReferenceLengthPercent` (default `25`) of aim-vector length.
The offset is multiplied by `aimLength / referenceLength` (capped at `4x`) so
the angular correction stays roughly constant: without the scale, the same
percent offset rotates long aim vectors much less than short ones. Downward aim
(`aimDeltaY > 0`) reverses the offset direction to match the flipped aim.

The wrapper debug line reports the inputs and the applied offsets:

```text
MOBASkill pos=... aimDelta=... edgeZones=(...) aim=(...)->(...) xBias=0.99 aimLen=25.58 lengthScale=1.02 azimuthDeg=4.42
```

## Build

Build the wrapper from this folder with Visual Studio/MSBuild:

```powershell
& "C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\amd64\MSBuild.exe" `
  ".\BlueStacksDInputWrapper.vcxproj" `
  /p:Configuration=Release `
  /p:Platform=x64 `
  /m
```

The output DLL is:

```text
BlueStacksDInputWrapper\x64\Release\dinput8.dll
```

`BluestacksCfgEditor.csproj` copies that DLL into the editor output and publish
folders when it exists.

## Dependencies

- Windows
- Visual Studio C++ toolchain
- MinHook
