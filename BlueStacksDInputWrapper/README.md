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
wrapper hooks it, lets the original math run, then adjusts the aim endpoint: an
angle-ramped offset on Y, plus a positional edge term on X near a horizontal
screen edge.

### Aim azimuth

The angle-ramped terms use the signed aim azimuth:

```text
azimuth = atan2(aimDeltaX, -aimDeltaY)   // 0 = forward, 90 = horizontal, 180 = straight down
```

`SmoothPulse(start, full, end, azimuth)` fades in over `start..full` and back out
over `full..end`, so the term is zero outside `start..end` and peaks at `full`.

### Vertical (cursor offset) correction

Each axis has an up/forward ramp and a downward ramp. Both ramps are evaluated
against `|azimuth|` and added together; there is no hard switch at horizontal, so
the correction fades in smoothly as the aim moves from `90` toward straight down.

```text
xUp    = SmoothPulse(XStart, XFull, XEnd, |azimuth|)
xDown  = SmoothPulse(XDownStart, XDownFull, XDownEnd, |azimuth|)

yUp    = SmoothPulse(YStart, YFull, YEnd, |azimuth|)
yDown  = SmoothPulse(YDownStart, YDownFull, YDownEnd, |azimuth|)

outAimX += sign(aimDeltaX) *
           (gMOBASkillCorrectX * xUp + gMOBASkillCorrectXDown * xDown) * aimLengthScale
outAimY += gMOBASkillCorrectY * yUp + gMOBASkillCorrectYDown * yDown
```

`gMOBASkillCorrectX` / `gMOBASkillCorrectY` scale the up/forward terms, while
`gMOBASkillCorrectXDown` / `gMOBASkillCorrectYDown` scale the downward terms, so
each direction can have a different correction strength. They default to the same
values (`1.8` for X, `0.5` for Y), which preserves the previous behavior.

The defaults `55 / 90 / 115` for `YStart / YFull / YEnd` leave straight-forward
(`0`) and straight-down (`180`) aim untouched while counteracting the aim line
sitting above the cursor around horizontal aim. The defaults `90 / 135 / 180` for
`YDownStart / YDownFull / YDownEnd` fade the downward term in at horizontal, peak
it around `135`, and fade it back out at straight down.

Short, near-vertical shots get an extra Y boost so the aim line catches up to the
cursor. The boost is strongest at straight up and for short aim vectors, and fades
out by `YUpBoostEnd` (angle) and `YUpBoostLengthEnd` (aim length):

```text
yUpBoost = YUpBoost
         * (1 - SmoothStep(YUpBoostStart, YUpBoostEnd, |azimuth|))
         * (1 - SmoothStep(YUpBoostLengthStart, YUpBoostLengthEnd, aimLength))

outAimY += sign(aimDeltaY) * yUpBoost   // extends the aim along its direction
```

The defaults are `0 / 45` for the angle and `0 / 12` for the aim length, with a
strength of `4`. A negative `gMOBASkillCorrectYUpBoost` reverses the correction.
Both ranges must satisfy `Start < End`.

Short, near-horizontal shots get the same treatment on X. The boost peaks at
horizontal aim and fades out toward vertical aim and as the aim vector grows:

```text
xShortAimBoost = XShortAimBoost
               * SmoothPulse(XShortAimBoostStart, XShortAimBoostFull, XShortAimBoostEnd, |azimuth|)
               * (1 - SmoothStep(XShortAimBoostLengthStart, XShortAimBoostLengthEnd, aimLength))

outAimX += sign(aimDeltaX) * xShortAimBoost
```

The defaults are `45 / 90 / 135` for the angle pulse and `0 / 8` for the aim
length, with a strength of `4`. A negative `gMOBASkillCorrectXShortAimBoost`
reverses the correction. The angle pulse must satisfy `Start < Full < End` and the
length range `Start < End`.

The X correction uses the same pattern with `XStart / XFull / XEnd` and
`XDownStart / XDownFull / XDownEnd`. The default X-down ramp is
`70 / 90 / 180`: it peaks at horizontal (`90`), fades to zero toward straight
down (`180`), and fades back in below `90` so the transition into the downward
term is smooth.

The whole X correction is additionally multiplied by a pair of vertical fades so
it is zero at both straight up (`0`) and straight down (`180`) regardless of the
up/down ramps:

```text
xVerticalFade   = 1 - SmoothStep(XVerticalFadeStart, XVerticalFadeEnd, |azimuth|)
xUpVerticalFade = SmoothStep(XUpVerticalFadeStart, XUpVerticalFadeEnd, |azimuth|)
```

The down fade defaults to `160 / 180`: the X correction stays at full strength
until `160`, then fades to zero by `180`. The up fade defaults to `0 / 90`: it is
zero at straight up, then ramps back to full strength by horizontal. This removes
the left/right jitter that appears when `aimDeltaX` approaches zero while aiming
straight up or straight down.

All four ramps must satisfy `Start < Full < End`. Invalid values are logged by the
wrapper and rejected by the Wrapper Settings dialog, because `Start > Full` makes
the pulse evaluate to zero for the whole range.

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
MOBASkill pos=... aimDelta=... edgeZones=(...) aim=(...)->(...) xBias=0.99 aimLen=25.58 lengthScale=1.02 azimuthDeg=4.42 ystrength=0.50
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
