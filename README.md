# BrawlStacks

BrawlStacks adds runtime controls and image-detection fixes for Brawl Stars on BlueStacks 5 and provides a Windows editor for BlueStacks game-control configurations.

## BrawlStacks Wrapper

- **Live configuration reload.** Apply a saved Brawl Stars control config and its selected scheme while BlueStacks is running.
- **D-pad movement.** Give the most recently pressed direction priority when opposite keys are held. Keep the virtual stick fully deflected through turns with an optional setting.
- **MOBA skill aim compensation.** Tune directional reach, diagonal rotation, close-range aim, and screen-edge correction.
- **Charge and cancel controls.** Use Space for a centered charge and right-click to aim the same touch. Configure recharge timing and use Space or Shift to cancel with the appropriate bindings.
- **Image detection.** Fix color-marker matching, enable alternate vertex-color streams or RGB-only matching, and tune the detection interval. Inspect texture CRCs, atlas coordinates, and vertex colors through diagnostics.
- **Cursor and mouse settings.** Set custom cursors by role and optionally disable mouse-wheel gestures in the emulator.

See the [BrawlStacks Wrapper README](BlueStacksDInputWrapper/README.md) for bindings, runtime compatibility, and tuning details.

## BrawlStacks Editor

- Open BlueStacks `.cfg` and `.json` files and discover installed package configurations.
- Clone, rename, delete, and select control schemes.
- Edit D-pad, MOBA Skill, Tap, Tap Repeat, and Script controls with dedicated fields, an interactive 16:9 position preview, and an Advanced JSON tab.
- Save to a separate file or to the live BlueStacks config with a rolling `.bak` backup.
- Edit wrapper settings in `dinput8-config.json` and use TextureCRC Update to test Brawl Stars texture matches from captured dumps.
- Install or remove the bundled wrapper with the included batch scripts.

> Editing a live BlueStacks configuration can break a control scheme. Keep a known-good copy of important configurations.

<img src="./img/screenshot.png" alt="BrawlStacks Editor screenshot" width="500"/>

## Requirements

- Windows 10 or Windows 11
- [.NET 10 SDK](https://dotnet.microsoft.com/download/dotnet/10.0) to build from source
- BlueStacks 5 for live configuration discovery and saving

## Usage

Extract the release anywhere and keep the application files together:

```text
<release folder>\app\BrawlStacksEditor.exe
<release folder>\app\dinput8.dll
<release folder>\app\install-wrapper.bat
<release folder>\app\uninstall-wrapper.bat
```

On startup, the editor creates the wrapper settings file under the BlueStacks
user data folder when it does not already exist:

```text
<BlueStacks data directory>\Engine\UserData\dinput8-config.json
```

The wrapper DLL must also be installed in the BlueStacks application folder for
live functionality:

```text
<BlueStacks install directory>\dinput8.dll
```

Run `install-wrapper.bat` from the release `app` folder to install or update the
wrapper. Run `uninstall-wrapper.bat` from the same folder to remove it. The editor only warns when
the wrapper is missing or does not match the bundled wrapper.

Release zips may also include a `custom-cursors` folder. Those files are copied
from the cursor paths in the current wrapper settings, with the original setting
names recorded in `custom-cursors/cursor-manifest.json`.

The release zip also includes my personal Brawl Stars control config:

```text
com.supercell.brawlstars.cfg
```

You can import it directly in BlueStacks controls editor, 

or **Open Config** then **Save To Live** with BrawlStacks Editor,

or manually copy it to:

```text
<BlueStacks data directory>\Engine\UserData\InputMapper\UserFiles\com.supercell.brawlstars.cfg
```

1. Select **Open Config** to edit an existing `.cfg` or `.json` file, or select **Open Live** to load the configuration for the package shown in the package field.
2. Choose a control scheme and control from the left panel.
3. Edit supported properties, or use **Advanced JSON** for fields not exposed by the form.
4. Select **Save As** to write a separate file.
5. Select **Save To Live** only when you are ready to replace the package's active configuration.

BlueStacks is discovered from the `HKLM\SOFTWARE\BlueStacks_nxt` registry key. If that key is unavailable, the editor falls back to:

```text
C:\ProgramData\BlueStacks_nxt
```

Live configuration files are read from and written to:

```text
<BlueStacks data directory>\Engine\UserData\InputMapper\UserFiles\<package>.cfg
```

Wrapper settings are saved in the BlueStacks user data directory.

```text
<BlueStacks data directory>\Engine\UserData\dinput8-config.json
```

When replacing an existing live file, the editor creates or overwrites one backup beside it:

```text
<package>.cfg.bak
```

Wrapper settings use the same rolling backup pattern:

```text
dinput8-config.json.bak
```

## How to build

Clone the repository, then run:

```powershell
dotnet run --project BrawlStacksEditor.csproj
```

To create a release build:

```powershell
dotnet publish BrawlStacks.slnx --configuration Release
```

The release output is written to `bin/Release/net10.0-windows/win-x64/publish/` and produces a self-contained single-file executable.

To build the native wrapper, publish the editor, and create a GitHub release zip:

```powershell
.\scripts\package-release.ps1
```

The release zip is written to:

```text
artifacts\release\BrawlStacks-v<version>-win-x64.zip
```

## Wrapper source

The native BlueStacks wrapper source is included in:

```text
BlueStacksDInputWrapper\
```

Build that project first when you need a fresh `dinput8.dll`; the editor build copies
`BlueStacksDInputWrapper\x64\Release\dinput8.dll` into its output and publish folders
when the DLL exists.

## Limitations

- The editor currently exposes dedicated fields for a subset of BlueStacks control types. Other controls remain editable through the Advanced JSON tab.
- BlueStacks configuration formats are not officially documented and may change between releases.
- This project is not affiliated with or endorsed by BlueStacks.
##
To support my projects:
<br>
<a href="https://www.buymeacoffee.com/ninenines" target="_blank"><img src="https://cdn.buymeacoffee.com/buttons/v2/default-red.png" alt="Buy Me a Coffee" style="height: 40px !important;width: 145px !important;" ></a>
<br>
Join my discord for help, questions or suggestions: [discord.gg/mDx55QKT3s](https://discord.gg/mDx55QKT3s)
