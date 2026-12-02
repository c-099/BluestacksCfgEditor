# BrawlStacks Wrapper

This folder contains the native `dinput8.dll` wrapper used by
`BrawlStacks Editor`.

The wrapper is installed into the BlueStacks application folder as
`dinput8.dll`. At runtime it forwards normal DirectInput calls to the system
`dinput8.dll`, then hooks selected `HD-Player.exe` functions to apply the Brawl
Stars input fixes controlled by the editor.

## Relationship to BrawlStacks Editor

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

## Najia detection

**Enable Najia detection without texture dumps** is on by default in the
editor's **Wrapper Settings**. On the verified HD-Player build
(5.22.286.1003), it enables full CRCs for matching textures while
`bst.image_dump_pkg` can stay blank. Turning the setting
off restores BlueStacks' original CRC behavior for new uploads. Restart the
BlueStacks instance if the textures were already loaded before the change.

**Custom image matching resolutions** starts with Najia's `430x766` texture.
Enter comma-separated width and height pairs, or clear the field to use
only the automatic atlas size. The wrapper reads the running instance's
configured RAM at startup and tracks `4096x4096` at 8192 MB or more and
`2048x2048` below that. If the launch omits an instance name and only one
instance is configured, the wrapper uses that instance's RAM. Otherwise it
falls back to the default RAM setting, or `2048x2048` when RAM is unknown.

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

`gImgdNajiaPredictionMs` controls the lead applied to the tracked Najia smoke
origin at each detection update. It defaults to 25 ms and accepts 0–100 ms.
Set it to 0 to use the raw screen position. The wrapper interpolates between
successive detected screen positions, estimates velocity, and limits the
correction to two screen percentage points per update.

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
- `gImgdNonzeroAlphaRgb` accepts an RGB value such as `"0x80B3FF"`.
  For that RGB, color matching accepts vertex alpha values from 1 to 255
  when Ignore Alpha is off, or 0 to 255 when it is on.
  A blank value disables the override.
- `gImgdNonzeroAlphaRgbTolerance` sets the maximum absolute difference per
  RGB channel for the configured override color. It defaults to 0.
- **Alternate marker colors (RGB)** (`gImgdNonzeroAlphaAlternateRgb`) accepts
  comma-separated exact RGB values for the same marker, such as
  `0x66C0FF, 0x94C8FF`. Each follows the primary marker's alpha rule. Clear the
  field to remove all alternates.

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

## D-pad Keyboard Priority

On HD-Player 5.22.286.1003, keyboard bindings on the Dpad control favor the
most recently pressed direction when opposites are held together. Hold Left
and press Right to move right. Release Right while still holding Left to
resume moving left. Horizontal and vertical directions resolve independently,
so diagonal movement works while either axis has opposing keys held.

Keyboard turns follow the outside of the stick range at the configured Dpad
speed in every scheme. Direct left/right and up/down reversals travel through
the center at three times the configured Dpad speed. To restore BlueStacks'
native stick travel for all turns, clear
**Keep D-pad fully deflected while turning** in Wrapper Settings and click
**Apply**. The setting (`gDpadFullDeflectionEnabled`) defaults to on.

## MOBA Skill Aim Compensation

BlueStacks computes MOBA skill aim through `ImapMOBASkillComputeAimCoords`. The
wrapper hooks it, lets the original math run, then adjusts the aim endpoint: directional reach, north diagonal rotation, short-aim extension, and horizontal
edge bias.

### Space charge and right-click aim

In the config editor, set the attack `MOBASkill` control's `KeyActivate` to
`MouseRButton` and `KeyActivate_alt1` to `Space`. Clear the `Key` field on the
separate Space Tap in the same scheme so both buttons share one skill touch. This binding
pair enables the behavior on HD-Player 5.22.286.1003.

Hold Space to charge at the center of the virtual stick. Let go of Space to
fire from center. During a charge, hold right-click to aim the same touch and release
right-click to fire. If Space stays held after firing with right-click, a new
centered charge starts after `gMOBASkillRechargeDelayMs` in Wrapper Settings.
It defaults to `100` ms. Set it to `0` to start as soon as BlueStacks finishes
releasing the touch. Releasing Space during the delay cancels the recharge.
Right-click by itself aims and fires as usual.

Press Space while aiming to move the skill touch back to its starting position.
The wrapper moves it back over four input updates, holds it there for 120 ms
before releasing it, and restarts the hold if the outgoing position shifts. If you keep Space
held for 100 ms after the release, its normal action
resumes. That starts a centered charge on the charge scheme or the configured
Space Tap or TapRepeat on a tap scheme. Let go of Space during the pause to
skip the follow-up.

If Shift is bound to a TapRepeat, pressing Shift while aiming cancels the shot
with the same timing. Keep Shift held through the pause to start that TapRepeat.
Shift also cancels a centered Space charge by moving the touch slightly off
center first and then following the same return and release sequence.

### Aim azimuth

Wrapper Settings provides four reach multipliers:

| Direction | X setting and default | Y setting and default |
|---|---|---|
| North | `gMOBASkillNorthXReachScale` (1.46) | `gMOBASkillNorthYReachScale` (1.55) |
| South | `gMOBASkillSouthXReachScale` (1.46) | `gMOBASkillSouthYReachScale` (1.674) |

Each axis blends between its north and south multiplier using smoothstep
from 0° to 180° of absolute azimuth. Horizontal shots get the midpoint.
Reach scaling and the shared close-range boost are independent of the north
rotation start angle. Edge position can amplify the active rotation
correction.
The wrapper rotates the aim vector, scales its X and Y components, and
then applies the close-range boost. The debug log reports the added aim length as
`reachBoost`.

| Absolute azimuth | Full boost at aim length | Equivalent aim length | Boost ends at |
|---|---:|---:|---:|
| 0° | 1.00 | 2.74 | 10.59 |
| 45° | 1.07 | 2.30 | 7.95 |
| 90° | 0.69 | 1.71 | 6.88 |

The boost ramps up from zero at the stick center, then fades to zero at the
listed end. Thresholds blend smoothly between angles. From horizontal to
straight down, the extra reach fades to zero.

The rotation correction uses the absolute value of the signed aim azimuth:

```text
azimuth = atan2(aimDeltaX, -aimDeltaY)   // 0 = forward, 90 = horizontal, 180 = straight down
```

`gMOBASkillNorthDiagonalCorrectionDegrees` sets the base north rotation strength.
Wrapper Settings exposes the start and end angles:

| Setting | Default | Rotation at that point |
|---|---:|---|
| `gMOBASkillNorthRampStartAngle` | 0° | Zero |
| `gMOBASkillNorthRampEndAngle` | 90° | Zero |

Start must be at least 0° and less than End. End must be at most 90°.
Invalid ranges fall back to the defaults.
The north correction is zero outside the interval
and follows a smooth curve inside it. A cubic gain on ramp progress adds
strength later in the interval while preserving zero rotation at both ends.
Rotation reverses below horizontal,
where the weight blends 40% toward
the squared sine curve to strengthen the south diagonal.
`gMOBASkillSouthCorrectionDegrees` sets the base strength and defaults to
4°. The sign of the aim X delta mirrors rotation for left and right shots.

### Edge correction

The edge term amplifies rotation when the character is inside a horizontal
edge zone.

The correction ramps linearly from `0` at the inner end of the zone to full
strength at the edge anchor:

```text
left  zone: [gMOBASkillLeftEdgeXPercent,  gMOBASkillLeftEdgeXPercent  + gMOBASkillEdgeThresholdPercent]
right zone: [gMOBASkillRightEdgeXPercent - gMOBASkillEdgeThresholdPercent, gMOBASkillRightEdgeXPercent]
```

`gMOBASkillMaxAimXBiasPercent` scales the raw edge bias according to edge
closeness. Its magnitude strengthens explicit rotation.
`gMOBASkillEdgeRotationStrength` sets the maximum fractional
increase and defaults to 0.5 (50%). Set it to 0 to disable the rotation
boost. The multiplier is `1 + strength × edgeWeight`.
The aim log reports the raw edge bias, rotation multiplier, base rotation,
extra rotation, and final azimuth. Both edge rotation terms use
`edgeWeight = min(abs(unscaledBias), 1) × min(aimLen / referenceLength, 1)`.
Set the reference length with `gMOBASkillEdgeRotationReferenceLength`.
It defaults to 12 and is logged alongside the effective length scale.

`gMOBASkillEdgeNearNorthRotationDegrees` adds a signed correction, defaulting
to 0.5°. It uses the edge weight and a smooth angular taper
`1 − sin⁶(azimuth)` that reaches zero at horizontal. It rotates left in
the left edge zone and right in the right edge zone. Set it to 0 to disable
it. The aim log reports the
setting and applied angle separately from the edge multiplier.

Each aim log includes a `correctionDeltaXY` line. It reports how far rotation,
reach scaling, the close-range boost, and edge bias each move X and Y, in
application order. The total is the final endpoint minus the original endpoint.
Positive X moves right and positive Y moves down.

The wrapper debug line reports the inputs and the applied offsets:

```text
MOBASkill pos=... aimDelta=... edgeZones=(...) aim=(...)->(...) xBias=0.00 aimLen=25.58 azimuthDeg=4.42 reachScaleXY=(1.46, 1.55)
```

## Build

Build the wrapper from this folder with Visual Studio/MSBuild:

```powershell
& "C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\amd64\MSBuild.exe" `
  ".\BrawlStacksWrapper.vcxproj" `
  /p:Configuration=Release `
  /p:Platform=x64 `
  /m
```

The output DLL is:

```text
BlueStacksDInputWrapper\x64\Release\dinput8.dll
```

`BrawlStacksEditor.csproj` copies that DLL into the editor output and publish
folders when it exists.

## Dependencies

- Windows
- Visual Studio C++ toolchain
- MinHook
