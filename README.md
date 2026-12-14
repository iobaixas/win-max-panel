# WinMax Panel

A small quick-settings panel for the GPD Win Max 2 (2025, Ryzen AI 9 HX 370, model G1619-05).
It replaces GPDTool for TDP, fan, power mode, refresh rate, volume, brightness and keyboard lock,
without GPDTool's background sensor polling and virtual controller.

![Panel](docs/panel-preview.png)

## Open the panel

- Hold **View + Menu** on the controller for half a second (configurable, see `[Controller]` below)
- Click the tray icon

There is no keyboard shortcut.

In the panel: D-pad or left stick to move, **A** to select, **B** to close. The right stick cycles the TDP
(left/right) and changes the volume (up/down). Mouse, touch and keyboard (arrows, Enter, Esc) also work.
Clicking outside the panel closes it.

## What each control does

| Control | Options | How |
|---|---|---|
| TDP Limiter | Low 12 W, Medium 18 W, High 25 W, Full 35 W (editable) | Sets STAPM, fast and slow limits through the SMU (RyzenAdj's MP1 messages 0x14/0x15/0x16). Re-applied every 15 s and right after wake, AC plug/unplug and power mode changes. |
| Power mode | Efficiency, Balanced, Performance | Same setting as Settings > Power > Power mode |
| Refresh rate | Rates reported by the built-in screen | Cycles through them |
| Fan | Builtin, Quiet, Balance | Builtin = the EC decides, the app writes nothing. Quiet/Balance = GPDTool's curves for this model. |
| Keyboard | Locked / Unlocked | While locked, keys from every physical keyboard are blocked (built-in and external; meant for playing with the controller). Keys sent by software, mouse, touch and controller still work, so unlock from the panel with any of them. Esc still works while the panel is open, to close it. Windows does not allow disabling the built-in PS/2 keyboard, and a key filter cannot tell which keyboard a key came from, hence all keyboards. Back buttons mapped to keys are blocked too. Starts unlocked; if the app stops, Windows removes the filter. |
| Lid closed (automatic) | Devices listed in `config.ini` (touch screen, pen, touch pad by default) | Turned off while the lid is closed, back on when it opens. The dot at the bottom of the panel shows it: green = lid open, red = closed and touch input off, gray = Windows has not reported the lid yet. |
| CPU limit | Off, 3.5 GHz, 2.5 GHz | Power plan "maximum processor frequency"; the original values are restored when set to Off or on exit |

### Fan curves (defaults copied from GPDTool for G1619-05, editable)

| Temp | 30 °C | 50 °C | 60 °C | 70 °C | 80 °C | 90 °C | 100 °C |
|---|---|---|---|---|---|---|---|
| Quiet | 10% | 30% | 40% | 50% | 60% | 80% | 100% |
| Balance | 20% | 40% | 50% | 60% | 70% | 80% | 100% |

The temperature (CPU Tctl) is read every second. The fan speeds up at once, slows down only after the lower
target held for 3 s, and moves in 1/2/5% steps every 200 ms. If the temperature cannot be read 3 times
in a row, if the app exits or crashes, or before sleep, the fan goes back to Builtin.

### Hardware details

- Access goes through the signed PawnIO driver (see [PawnIO driver](#pawnio-driver)) and the official
  PawnIO modules `RyzenSMU`, `LpcIO` and `AMDFamily17` (LGPL-2.1, embedded in the exe).
- Fan EC: index/data ports 0x4E/0x4F; manual flag 0x0275, duty 0x1809 (1..184), RPM 0x0218/0x0219,
  setup registers 0x1841..0x1843 = 0xB8. Same as the Linux `gpd-fan` driver and GPDTool.
- Hardware access is guarded by the shared `Global\Access_PCI` and `Global\Access_ISABUS.HTP.Method` mutexes.

## What runs when

- **Panel hidden:** TDP re-apply every 15 s (a few microseconds), the fan curve once a second if Quiet/Balance
  is on, and a read of the one connected controller 20 times a second. No drawing, no sensor scanning.
- **Panel open:** live readings once a second (power, temperature, fan RPM, TDP limit), controller at 60 Hz,
  drawing only when something changes.

## Install

1. Stop GPDTool permanently (the app refuses to start while it runs). In an administrator PowerShell:
   ```powershell
   Stop-Service GPDToolService; Set-Service GPDToolService -StartupType Disabled
   ```
   To go back: `Set-Service GPDToolService -StartupType Automatic; Start-Service GPDToolService`.
2. Copy `build\WinMaxPanel.exe` somewhere permanent, for example `C:\Program Files\WinMaxPanel\`.
3. Start it once, then right-click the tray icon and tick **Start with Windows**. This creates a scheduled task
   that runs at logon with admin rights (no UAC prompt) and also starts on battery.

### PawnIO driver

TDP, fan and temperature readings need the PawnIO driver. GPDTool installs it, but it is an independent
open-source project, so GPDTool is not needed to get it back. To (re)install it on its own, in an
administrator PowerShell:

```powershell
winget install namazso.PawnIO
```

or run the signed installer from pawnio.eu or the GitHub releases of `namazso/PawnIO.Setup`. No test mode or
other system changes are needed.

- The panel needs only the driver and `PawnIOLib.dll`. It finds them through PawnIO's uninstall entry, or else
  in `C:\Program Files\PawnIO`, which is where the standard installer puts them.
- The PawnIO scripts it runs (`RyzenSMU`, `LpcIO`, `AMDFamily17`) are built into `WinMaxPanel.exe` from
  `res\modules`, so nothing else has to be installed.
- Install PawnIO before starting the panel, or restart the panel afterwards. If it is missing, the log says
  `PawnIOLib.dll not found` and TDP and fan control do nothing.
- Don't uninstall PawnIO while the panel is in use.

## Command line

- `--selftest` read-only check of every hardware path (shows a report)
- `--install` / `--uninstall` create or remove the logon task
- `--exit` close the running instance
- `--preview --png <file>` render the panel to an image (no hardware access)

## Settings file: TDP values and fan curves

`%LOCALAPPDATA%\WinMaxPanel\config.ini`, created with the defaults on first start. Open it from the tray menu
(**Edit settings file**), or the folder with the **Settings folder** link in the panel's footer (mouse only). Changes apply the next time the panel opens, or right away with **Reload settings**.

```ini
[TDP]
Low=12
Medium=18
High=25
Full=35            ; 5 to 40 W

[FanQuiet]
Points=30:10, 80:60, 100:100     ; temperature C : fan %, straight lines between points

[FanBalance]
Points=30:20, 90:80, 100:100
```

Below the first point and above the last, the fan stays at that point's speed. Temperatures must go up from point
to point. An invalid value keeps its default; the tray shows a warning and the log says which line.

```ini
[LidClosed]
Enabled=1          ; 0 = never turn anything off
Devices=HID\GXTP7385&COL01, HID\GXTP7385&COL02, HID\PNP0C50&COL02
```

`Devices` lists device instance paths, comma separated (Device Manager > device > Properties > Details >
Device instance path). The last part after the final `\` can be left out: it depends on where the device is
connected, so leaving it out keeps the entry working after a BIOS update or for a USB device on another port.
If `Devices=` is missing, it is filled once with the built-in touch screen, pen and touch pad found at that
moment, with a comment naming each one. An empty `Devices=` turns nothing off.

The lid state is re-checked every minute and after waking from sleep, which also turns off a device that
re-appeared while closed. Devices the app turned off are listed in `HKCU\Software\WinMaxPanel\LidDisabled`
and turned back on when the lid opens, when the app exits, and on the next start after a crash. A device you
disabled yourself in Device Manager is never touched. This replaces the separate LidGuard tool; don't run both.

```ini
[Controller]
OpenPanel=View+Menu   ; buttons held together: A B X Y LB RB LT RT View Menu LS RS Up Down Left Right
HoldMs=500            ; 100 to 3000
```

At least two buttons are needed, so a single press in a game never opens the panel. The ROG Ally X opens its
Command Center with a dedicated button; the Win Max 2 controller has no spare one, so the default is a held combo.

Other settings stay in `HKCU\Software\WinMaxPanel` (last chosen TDP step, fan mode, CPU limit). Log: `%LOCALAPPDATA%\WinMaxPanel\log.txt`.

## Build

Requires Visual Studio Build Tools (C++) and the Windows SDK. Run `build.cmd`.

The icon (`res/app.ico`) is the GPD logo, taken from the installed GPDTool. It belongs to GPD: keep this build for personal use.
