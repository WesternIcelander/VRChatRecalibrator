# Installing vrchatrecal (T-Pose Calibrator)

vrchatrecal is a SteamVR driver with a SteamVR dashboard page ("T-Pose Calibrator"). It ships as one
folder, `vrchatrecal`, that SteamVR loads like any other driver. How to use it:
[USER_GUIDE.md](USER_GUIDE.md).

```
vrchatrecal/
  driver.vrdrivermanifest
  bin/win64/driver_vrchatrecal.dll     the driver (runs inside SteamVR's vrserver)
  bin/win64/vrchatrecal_overlay.exe    the dashboard page (started by the driver)
  bin/win64/openvr_api.dll
  resources/thumbnail.png
  resources/settings/default.vrsettings
```

## Requirements

- Windows 10 or 11 (64-bit) and SteamVR.
- Any headset, controllers and trackers SteamVR supports. It was made for SlimeVR body tracking,
  with or without elbow trackers.
- Nothing else: no Visual C++ redistributable is needed.

## Get the package

Either download `vrchatrecal-<version>.zip` and unzip it, or build it yourself (see
[Building from source](#building-from-source)). The zip contains the `vrchatrecal` folder and these
documents.

## Install

**Close SteamVR first** (SteamVR rewrites its settings when it exits). Then use one of the two ways:

### A) Register the folder with vrpathreg (recommended)

1. Move the `vrchatrecal` folder to a permanent place, for example `C:\VRTools\vrchatrecal`. SteamVR
   loads it from there, so don't move or delete it later without unregistering it first.
2. Open a command prompt and run (adjust the Steam path if Steam is installed elsewhere):

   ```
   "C:\Program Files (x86)\Steam\steamapps\common\SteamVR\bin\win64\vrpathreg.exe" adddriver "C:\VRTools\vrchatrecal"
   ```

3. Check: `vrpathreg.exe show` lists the folder under "External Drivers".

### B) Copy it into SteamVR's drivers folder

Copy the `vrchatrecal` folder to `C:\Program Files (x86)\Steam\steamapps\common\SteamVR\drivers\`,
so that you get `...\SteamVR\drivers\vrchatrecal\driver.vrdrivermanifest`. SteamVR loads every
driver in that folder. Note that a SteamVR update or "Verify integrity of tool files" in Steam can
remove it again; way A doesn't have that problem.

Use only one of the two ways; two copies of the driver can't both run.

### Allow several drivers at once (`activateMultipleDrivers`)

vrchatrecal runs next to your headset's driver (and SlimeVR's), so SteamVR must be allowed to
activate several drivers. Most full-body setups already have this. With SteamVR closed, open
`C:\Program Files (x86)\Steam\config\steamvr.vrsettings` in a text editor and make sure the
`"steamvr"` section contains `"activateMultipleDrivers" : true`:

```json
"steamvr" : {
    "activateMultipleDrivers" : true,
    ...
}
```

Keep the file valid JSON (commas between entries). If the line is missing, add it to the
`"steamvr"` section.

### Check that it works

1. Start SteamVR. The driver starts the dashboard page by itself; you don't add anything to
   SteamVR's startup apps.
2. Open the SteamVR dashboard: a **T-Pose Calibrator** tab appears in the bottom bar. Its status
   panel should say "Driver connected" and "Pose hook: working".
3. If the tab is missing, see [Troubleshooting](#troubleshooting).

In SteamVR's **Settings → Startup / Shutdown → Manage Add-ons** vrchatrecal shows up as an add-on;
it must stay **On**.

## Files and logs

Everything vrchatrecal writes is in `%APPDATA%\VRChatRecalibrator\` (for example
`C:\Users\<you>\AppData\Roaming\VRChatRecalibrator\`; type `%APPDATA%\VRChatRecalibrator` into the
Explorer address bar):

| File | What |
|---|---|
| `snapshot.json` | the recorded T-pose (one entry per device serial) |
| `snapshot.prev.json` | the previous recording (kept when you record again) |
| `config.json` | the settings from the dashboard page |
| `driver.log`, `driver.log.1` | the driver's log (rotated at about 1 MB) |
| `overlay.log` | the dashboard page's log |

SteamVR's own log is `C:\Program Files (x86)\Steam\logs\vrserver.txt`; vrchatrecal's messages appear
there as well.

To go back to an older recording, copy `snapshot.prev.json` over `snapshot.json`. SteamVR can stay
running: **Fake T-pose** reads `snapshot.json` again each time it is clicked. If there was no valid
snapshot when SteamVR started, the button stays greyed out until you record one or restart SteamVR.

## Driver settings (`steamvr.vrsettings`)

The package's `resources/settings/default.vrsettings` sets the defaults; normally nothing needs to
be changed. To override one, add it to a `"driver_vrchatrecal"` section in `steamvr.vrsettings`
(SteamVR closed):

| Key | Default | Meaning |
|---|---|---|
| `loadPriority` | `10000` | Makes SteamVR load vrchatrecal before the other drivers. Needed for trigger detection and for OpenVR Space Calibrator (below). Don't lower it. |
| `launch_overlay` | `true` | `false`: the driver doesn't start the dashboard page (you can start `bin\win64\vrchatrecal_overlay.exe` yourself while SteamVR runs). |
| `enable` | `true` | `false` disables the driver (same as turning the add-on off in SteamVR's settings). |
| `data_dir` | (unset) | Another folder for the files above instead of `%APPDATA%\VRChatRecalibrator`. |

## OpenVR Space Calibrator and other pose hooks

OpenVR Space Calibrator (driver `01spacecalibrator`) hooks the same SteamVR function as vrchatrecal
(`IVRServerDriverHost::TrackedDevicePoseUpdated`) to apply its calibration offsets. Both hooks chain,
and the hook that was installed **last runs first**. vrchatrecal's must run last, after Space
Calibrator's, so that

- the T-pose snapshot records the calibrated poses (what games see), and
- the fake T-pose reaches SteamVR unchanged (otherwise Space Calibrator would apply its offset on top
  of it and the calibrated trackers would end up away from the body).

vrchatrecal makes sure of this by loading before Space Calibrator: its `default.vrsettings` sets
`driver_vrchatrecal.loadPriority` to **10000** (Space Calibrator ships 9999). Nothing needs to be
configured. Don't set a lower `loadPriority` for `driver_vrchatrecal` in `steamvr.vrsettings`, and don't
give another pose-hooking driver a higher one.

With this order the snapshot does not depend on Space Calibrator's calibration staying the same:
recalibrating Space Calibrator later is fine, as long as the calibration was correct while recording.
(Space Calibrator's continuous calibration keeps seeing the real tracker poses during fake mode, since
its hook runs before ours.)

How to check: the dashboard's **Status** panel shows "Pose hook: working". If another hook was there
before ours, it shows a warning instead ("TrackedDevicePoseUpdated was already hooked by
driver_01spacecalibrator.dll ... give driver_vrchatrecal a higher loadPriority"), and `driver.log`
(`%APPDATA%\VRChatRecalibrator\driver.log`) has a `hooks: pose hook order: outermost` line. In that
case check `steamvr.vrsettings` for a `loadPriority` override of either driver. `hooks: pose hook order:
innermost` (another hook runs before ours) or `only` (no other hook) are fine.

## OpenVR Advanced Settings: space drag / play space offsets

Space drag (and the offset sliders) in OpenVR Advanced Settings move the whole play space by moving
SteamVR's standing zero; it isn't saved to your chaperone. vrchatrecal follows it:

- **During fake mode** a drag is applied at once: the T-pose stays at its recorded height above the
  (moved) floor, under your head; its facing direction doesn't change.
- **Recording** should be done with the play space where Room Setup put it. If the floor is moved up
  or down by more than 2 cm against your saved chaperone, the dashboard page shows "Floor: play space
  offset (space drag?)" with the amount, the Record T-pose button says "play space is offset: reset it
  first", and `ipc_cli status` prints a WARNING line. Reset the offsets in OpenVR Advanced Settings
  (Play space → Reset) before recording, otherwise the recorded heights are off by that amount.

## Updating

Close SteamVR, replace the contents of the `vrchatrecal` folder with the new version's (same place,
so the registration stays valid), start SteamVR. Your recording and settings in
`%APPDATA%\VRChatRecalibrator\` are kept.

## Uninstall

1. Close SteamVR.
2. If you installed with vrpathreg:

   ```
   "C:\Program Files (x86)\Steam\steamapps\common\SteamVR\bin\win64\vrpathreg.exe" removedriver "C:\VRTools\vrchatrecal"
   ```

   then delete the folder. If you copied it into `SteamVR\drivers\`, delete
   `SteamVR\drivers\vrchatrecal\`.
3. Optional: delete `%APPDATA%\VRChatRecalibrator\` (recording, settings, logs), and the
   `"driver_vrchatrecal"` section from `steamvr.vrsettings` if SteamVR or you added one. Leave
   `activateMultipleDrivers` as it is if your other drivers need it (they usually do).

Nothing else is installed: no services, no registry entries, nothing in VRChat.

## Troubleshooting

- **No T-Pose Calibrator tab:** check that the driver is registered (`vrpathreg show`) or copied
  correctly (`driver.vrdrivermanifest` directly inside `drivers\vrchatrecal\`), that the add-on is
  On in SteamVR's settings, and look at `%APPDATA%\VRChatRecalibrator\driver.log`. If the log has
  `overlay: started ...` but the tab is missing, see `overlay.log`.
- **"Driver not connected" on the page:** the driver isn't running (see above), or SteamVR was
  restarted and the page is still connecting.
- **"Pose hook unavailable":** SteamVR changed the internal interface vrchatrecal hooks (after a
  SteamVR update). Tracking is unaffected, but the fake T-pose can't work; `driver.log` has the
  details. Check for a newer vrchatrecal version.
- **Trigger detection unavailable:** the status panel shows why. Usually the controller driver
  created its controllers before vrchatrecal loaded (check that `loadPriority` isn't overridden).
  Fake mode then ends by the timer instead (see the user guide).

## Building from source

Needs Visual Studio 2022 (workload "Desktop development with C++") and CMake 3.24 or newer.
Dependencies (OpenVR SDK, MinHook, nlohmann/json, Dear ImGui, doctest) are downloaded by CMake.

```
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Zip -Test
```

builds everything at below-normal priority (so a running VR session doesn't stutter), runs the
unit tests and writes the driver folder to `build/package/vrchatrecal/` and the zip to
`build/vrchatrecal-<version>.zip`. The zip is only made from Release builds; Debug builds have
extra test commands and must not be given to users. Testing: [TESTING.md](TESTING.md).

