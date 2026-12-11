# Testing

## testrig (test-only SteamVR driver)

`testrig/` builds `driver_testrig.dll` and assembles a registrable driver folder at
`build/testrig/testrig/` (target `testrig_package`, part of `ALL`):

```
build/testrig/testrig/
  driver.vrdrivermanifest            name "testrig", hmd_presence *.*
  bin/win64/driver_testrig.dll
  presets/*.json                     pose presets (copied from testrig/presets/)
  resources/settings/default.vrsettings
  resources/input/testrig_{hmd,controller,tracker}_profile.json
```

It is never shipped and only registered by `scripts/steamvr-test.ps1` for test runs.

### Devices

| Serial | Class | Role hint | Inputs |
|---|---|---|---|
| `testrig-hmd` | HMD | – | `/input/system/click` |
| `testrig-left` | Controller | LeftHand | `/input/system/click`, `/input/trigger/click`, `/input/trigger/value`, `/output/haptic` |
| `testrig-right` | Controller | RightHand | same as left |
| `testrig-hip`, `-chest`, `-left_foot`, `-right_foot`, `-left_knee`, `-right_knee`, `-left_elbow`, `-right_elbow` | GenericTracker | OptOut | – |

All devices: manufacturer `VRChatRecalibrator`, tracking system `testrig`, universe id `0x7E570001`,
model `testrig hmd` / `testrig controller` / `testrig tracker`.

Poses are submitted exactly as scripted: `qWorldFromDriverRotation` and `qDriverFromHeadRotation`
are identity, translations zero, velocities zero, `shouldApplyHeadModel = false`. So the raw
tracking-space pose an app sees (`TrackingUniverseRawAndUncalibrated`) equals the scripted pose.
By default all poses are resubmitted on every `RunFrame` (rate-limited to 250 Hz).

The HMD has an `IVRDisplayComponent` (an "on desktop", non-real display: vrcompositor opens a
small window, default 640x360 at 0,0), the same approach as SteamVR's `null` driver and the
OpenVR `simplehmd` sample. Without a display component vrcompositor has nothing to render to.

### Settings (`driver_testrig` section)

| Key | Default | Meaning |
|---|---|---|
| `initial_preset` | `standing_tpose` | preset applied at `Init` |
| `device_creation_delay_ms` | 0 | controllers and trackers are added this long after `Init` (the HMD always at `Init`) — for load-order tests |
| `manual_device_creation` | false | controllers and trackers are only added by `add_device` / `create_devices` |
| `display_component` | true | give the HMD a display component |
| `window_x/_y/_width/_height`, `render_width/_height`, `display_frequency` | 0, 0, 640, 360, 640, 720, 90 | display |

`scripts/steamvr-test.ps1 start -TestrigSettings @{ device_creation_delay_ms = 5000 }` writes
overrides into `steamvr.vrsettings` for the run.

### Presets (`testrig/presets/*.json`)

Raw tracking space, metres, OpenVR axes (+X right, +Y up, −Z forward), floor at y = 0.
Rotations are quaternions `[w, x, y, z]`. `a = 0.7071067811865476`.

**`standing_tpose`** — standing at the origin facing −Z, arms spread along X.

| Device | Position | Rotation |
|---|---|---|
| hmd | (0, 1.70, 0) | identity |
| left / right controller | (∓0.80, 1.45, −0.05) | left `[a,0,0,a]` (+90° about Z), right `[a,0,0,−a]` (−90° about Z) |
| left / right elbow | (∓0.45, 1.45, 0) | identity |
| chest | (0, 1.35, −0.10) | identity |
| hip | (0, 1.00, −0.08) | identity |
| left / right knee | (∓0.10, 0.50, −0.08) | identity |
| left / right foot | (∓0.12, 0.10, −0.05) | identity |

**`seated`** — on a chair at (0.50, 0, 0.30) facing −Z, all rotations identity: hmd (0.50, 1.20, 0.30),
hands (0.30 / 0.70, 0.70, 0), elbows (0.28 / 0.72, 0.85, 0.25), chest (0.50, 0.90, 0.30),
hip (0.50, 0.55, 0.38), knees (0.40 / 0.60, 0.55, −0.12), feet (0.38 / 0.62, 0.10, −0.20).

**`lying_back`** — on the back, every device `[a, a, 0, 0]` (+90° about X): forward points up (+Y),
top of the head points to +Z. Head at (0, 0.70, 0), body toward −Z, person's right = +X.
Expected replay heading from the up vector: +Z.

**`lying_side`** — on the right side, every device `[0.5, 0.5, −0.5, −0.5]` (= Rz(−90°)·Rx(+90°)):
forward +X, top of the head +Z, person's right −Y. Head at (0, 0.75, 0), body toward −Z.
Expected replay heading from the up vector: +Z.

See the JSON files for every device position of the lying presets.

### Pipe protocol (`\\.\pipe\VRChatRecalibratorTestRig`)

Line based (UTF-8/ASCII, `\n` or `\r\n`). One request line in, one response line out:
`ok`, `ok <payload>` or `error <message>`. One client at a time; a client may send many commands.
Commands run on the driver's `RunFrame` thread; the response is sent after the command has been
applied and the new pose submitted.

| Command | Effect |
|---|---|
| `ping` | `ok pong` |
| `list` | `ok <JSON array>`: serial, kind, created, index, connected, tracking, position, rotation, inputs |
| `preset <name>` | set poses from `presets/<name>.json` |
| `set_pose <serial> px py pz qw qx qy qz` | set one pose (quaternion is normalised) |
| `get_pose <serial>` | `ok px py pz qw qx qy qz` |
| `set_input <serial> <path> <value>` | scalar (`/input/trigger/value 0.9`) or boolean (`/input/trigger/click 1`, value ≥ 0.5 = pressed). Values set before a controller is created are applied when it activates. |
| `remove_device <serial>` | report as disconnected (`deviceIsConnected=false`, `poseIsValid=false`). OpenVR has no real device removal. |
| `add_device <serial>` | create the device if delayed, or reconnect it |
| `create_devices` | create every device not created yet |
| `lose_tracking <serial> [on\|off]` | `on`: `poseIsValid=false`, `TrackingResult_Running_OutOfRange`; `off`: back to OK |
| `submit_mode always\|on_change` | `on_change`: poses are only submitted when changed by a command (simulates drivers that only send on change) |
| `quit` | asks vrserver to shut SteamVR down gracefully (`VREvent_DriverRequestedQuit`); used by `steamvr-test.ps1 stop` |

PowerShell client: `Send-TestRig` in `tests/integration/lib/TestLib.ps1`.

## vrprobe

`build/bin/<Config>/vrprobe.exe` — an OpenVR `VRApplication_Background` app (never starts SteamVR)
that prints JSON: `raw_to_standing` (3x4 row-major) and every device with serial, class, role,
model, connection/validity/result and its pose in `raw` (`TrackingUniverseRawAndUncalibrated`)
and `standing` (`TrackingUniverseStanding`) space, zero prediction, quaternion `[w,x,y,z]` with
w ≥ 0. Usage: `vrprobe [devices] [--wait SERIAL,...|testrig] [--timeout SECONDS] [--out FILE]`.
`--timeout` also retries `VR_Init` while vrserver starts. Exit codes: 0 ok, 1 usage,
2 `VR_Init` failed, 3 `--wait` timed out (JSON still written).


## ipc_cli

`build/bin/<Config>/ipc_cli.exe` — client of the driver pipe `\\.\pipe\VRChatRecalibrator`
(shared client code: `common/ipc_client.*`, library `vrcr_ipc_client`).

```
ipc_cli [--no-vr] [--floor n1 ... n12] [--json] [--timeout MS] [--pipe NAME] <command>
  status | arm | cancel | record | activate | set_config <json> | dashboard open|close | floor
```

Before `record`, `arm` and `activate` (and for `floor`) it reads `GetRawZeroPoseToStandingAbsoluteTrackingPose`
via `VR_Init(VRApplication_Background)` (never starts SteamVR) and sends a `floor` request first;
`--floor` sends the given 3x4 row-major matrix instead, `--no-vr` skips SteamVR. `--json` prints the
response as JSON, otherwise `status` is pretty-printed. Exit codes: 0 ok, 1 usage, 2 driver unreachable
(no pipe, busy, timeout), 3 refused by the driver, 4 no floor transform (`floor` command).
In Windows PowerShell, escape the quotes of a JSON argument: `set_config '{\"timer_seconds\":20}'`.

The driver serves up to 4 clients at once (one pipe instance and thread each, so the overlay can keep
its connection open while `ipc_cli` is used); a client that finds every instance busy retries until
its connect timeout. Integration helpers: `Invoke-IpcCli`, `Wait-IpcStatus` in `TestLib.ps1`.

## Test mode and integration tests

Run everything (build, start SteamVR in test mode, run `tests/integration/NN_*.ps1`, stop, verify):

```
powershell -ExecutionPolicy Bypass -File scripts/run-integration.ps1 [-Config Debug|Release] [-Filter 01_*] [-NoBuild] [-KeepOtherDrivers]
```

Exit code 0 = all passed, 1 = failures, 2 = refused because SteamVR is in use.

Manual control: `scripts/steamvr-test.ps1 start|stop|status` (`start` options: `-TestrigSettings '<json>'`,
`-DriverSettings '<json>'`, `-NoVrchatrecal`, `-KeepOtherDrivers`, `-Config`).

What `start` does:

1. Refuses (exit 2) if any SteamVR process (`vrserver`, `vrmonitor`, `vrcompositor`, `vrdashboard`,
   `vrwebhelper`, `vrstartup`, ...) is running that this script did not start. A test-mode SteamVR
   left over from an interrupted run is stopped and cleaned up first.
2. Finds Steam/SteamVR through `%LOCALAPPDATA%\openvr\openvrpaths.vrpath` (`runtime`, `config`),
   falling back to `HKCU\Software\Valve\Steam\SteamPath`.
3. Copies `steamvr.vrsettings`, `chaperone_info.vrchap`, `openvrpaths.vrpath` and every file of
   `<config>\vrappconfig\` to `%LOCALAPPDATA%\VRChatRecalibrator\steamvr-test\` (copies verified by
   hash) and writes `state.json` there *before* changing anything. It also records whether
   `<config>\testrig\` and `<config>\vrchatrecal\` exist (vrserver creates a config folder for every
   loaded driver).
4. Writes test settings: `steamvr.forcedDriver = "testrig"`, `activateMultipleDrivers = true`,
   `requireHmd`, no home app / mirror, `driver_testrig` and `driver_vrchatrecal` sections (plus
   overrides), tracker roles `/devices/testrig/testrig-*` (waist, chest, feet, knees, elbows), and
   `driver_<name>.enable = false` for every other installed or registered driver, so no real
   headset or SlimeVR/Virtual Desktop driver is activated.
   `driver_vrchatrecal.launch_overlay = false` (tests start their own overlay; `-DriverSettings
   '{"launch_overlay": true}'` lets the driver start the package's overlay as in normal use).
   `driver_vrchatrecal.data_dir` points to `%LOCALAPPDATA%\VRChatRecalibrator\steamvr-test\data\`,
   which is emptied first (see "Driver data folder" below).
   Adds a chaperone universe for the testrig HMD to `chaperone_info.vrchap` (see below).
   Sets `"autolaunch": false` in every `vrappconfig\*.vrappconfig` that has `true`, so SteamVR does
   not start the user's overlay apps (see below).
5. `vrpathreg adddriver` for `build/testrig/testrig` and `build/package/vrchatrecal` (other
   registered folders whose manifest is named `testrig`/`vrchatrecal` are unregistered for the run).
6. Starts `vrstartup.exe` and waits (vrprobe) until `testrig-hmd` is tracked, records the PIDs and
   start times of the SteamVR processes, then waits until the session has **settled** (≤ 60 s,
   typically ~10 s after launch): `vrcompositor` running, no new SteamVR process for 5 s (dashboard
   web helpers), `testrig-left`/`-right` have their hand roles, the vrchatrecal pipe exists. It fails
   if `vrserver.txt` logs an `auto launch dashboard` line for this session or SteamVR started a child
   process outside the SteamVR folder (an auto-launched app). On failure it runs `stop` and exits 1.

What `stop` does (also after failed tests): records the apps SteamVR launched (non-SteamVR child
processes of the session), closes only this session's SteamVR processes (the recorded `vrserver`
and everything started during its lifetime): gracefully first with the testrig pipe command `quit`
(falls back to closing the `vrmonitor` window), then terminates what is left after ~30 s. Leftover
processes of this repository's `build\` (overlay, vrprobe, ipc_cli) are terminated. It then waits up
to 40 s for the launched apps to exit (never kills them; warns) and watches until 10 s after the
last one is gone for a relaunched SteamVR (see below), which it adopts and closes too. Then
`vrpathreg removedriver` for both folders (re-adds temporarily removed ones), restores the backed-up
files byte-identically (`vrappconfig\`: every file put back, files created during the run deleted),
removes `<config>\testrig\` / `<config>\vrchatrecal\` unless they existed before, verifies hashes and
registrations, and reports a SteamVR that was started after the quit and is still running. If
anything is off it keeps `state.json` and exits 1; otherwise the backups move to `last-run\`.
`run-integration.ps1`'s `post_stop_restore` checks the same (settings, chaperone, vrappconfig,
driver config folders, registrations, no SteamVR running).

Real SteamVR behaviour found in the first test-mode runs:

- Closing the `vrmonitor` window (`CloseMainWindow`) only quits SteamVR while it is still starting;
  once it is up, the window just closes and SteamVR keeps running. `stop` therefore asks the testrig
  driver to send `VREvent_DriverRequestedQuit` (`VendorSpecificEvent`), which makes vrserver shut
  down gracefully ("[vrserver] Graceful exit" in `vrserver.txt`): every driver's `Cleanup` runs
  (vrchatrecal logs `hooks: removed (N pose calls seen)` while other drivers are still loaded) and
  apps get `VREvent_Quit`. A killed vrserver never runs `Cleanup`.
- SteamVR auto-launches every app whose `<config>\vrappconfig\<app key>.vrappconfig` has
  `"autolaunch": true` (here OpenVR-AdvancedSettings `steam.overlay.1009850`, OVR Toolkit
  `steam.overlay.1068820`, Desktop+ `steam.overlay.1494460`), also in test mode: once the compositor
  is up it sends `VRMsg_StartAutolaunchOverlays` and vrserver logs `Started auto launch dashboard
  <app key>.` There is no global setting for this (the only related keys in `default.vrsettings` /
  `settingsschema.vrsettings` are `autoLaunchSteamVROnButtonPress` and
  `dashboard/allowDashboardAutoLaunchWithSteamVRHome`). Apps without a vrappconfig file are not
  auto-launched. Hence `start` turns the flags off for the run and `stop` restores the folder (which
  also undoes the `last_launch_time` vrserver writes there, e.g. for room setup). Removing the
  manifests from `appconfig.json` would also work but that file is owned and rewritten by the Steam
  client while SteamVR starts.
- Without chaperone data for the HMD's tracking universe SteamVR launches `steamvr_room_setup`
  (`-popupwindow`, a scene app, with a `UnityCrashHandler64` child). **While room setup runs, the
  dashboard ignores every request**: `IVROverlay::ShowDashboard` (for our overlay and even for
  `system.desktop.1`) and the system button are logged by the dashboard UI
  (`[ShowDashboardOverlay] ... bOpenDashboard true` in `vrwebhelper_systemui.txt`) but nothing
  happens; once closed (by the system button) the dashboard cannot be opened again, and
  `IsActiveDashboardOverlay`/`IsOverlayVisible` stay false. Closing room setup made `show-dashboard`
  work at once. So `start` adds a chaperone universe for testrig (`universeID` `2119630849` =
  `0x7E570001`, standing and seated zero at the raw origin, i.e. the same identity raw-to-standing
  transform apps saw before, 2 x 2 m play area) to `chaperone_info.vrchap` (backed up and restored
  byte-identically); room setup is no longer launched. Room setup stays in the script's SteamVR
  process list (it can outlive a SteamVR that quit during startup).
- Every start of SteamVR makes the Steam client rewrite `<config>\config.vdf`,
  `steamapps.vrmanifest`, `appconfig.json` and `virtualgamepadinfo.txt` (same content in a
  start/stop cycle; these are Steam's files and normal SteamVR starts do the same, so they are not
  restored).
- Before autolaunch was disabled: an auto-launched app that is still starting while SteamVR quits
  calls `VR_Init`, which starts a **new** SteamVR. If the settings are not restored yet, that SteamVR runs in test mode (testrig and
  vrchatrecal loaded, every other driver disabled) and writes the test settings back into
  `steamvr.vrsettings` while running and when it exits (it also records the testrig HMD as
  `LastKnown` HMD). `stop` (see above) waits for the launched apps to exit and adopts any SteamVR
  process started since the quit into the run (state file), closes it the same way and only then
  restores the files.
  If such a SteamVR is ever left running, close it and run `steamvr-test.ps1 stop` again
  afterwards (`state.json` is kept until a clean restore).
- vrserver writes `steamvr.vrsettings` during every test-mode run (GPU speed, `LastKnown` HMD), so
  the byte-identical restore after the processes have exited is required, not just a precaution.
- Controller roles (`GetControllerRoleForTrackedDeviceIndex`) are assigned a moment after the
  devices are activated; right after the HMD appears vrprobe may still report `none` (`start` now
  waits for them while settling; 01 still checks).

Tests are PowerShell scripts that throw on failure; helpers are in
`tests/integration/lib/TestLib.ps1` (`Send-TestRig`, `Invoke-VrProbe`, `Wait-ProbeMatchesPreset`,
`Assert-Pose`, `Get-DriverLogLines`, ...), driver helpers (`Set-DriverConfig`,
`Wait-DriverState`, `Invoke-Record`) and pose math matching `pose_math.h` (`Get-QuatMul`,
`Get-QuatRotate`, `Get-YawQuat`, `Get-HeadingAuto`, `Get-FloorYRaw`, `Get-ReplayedPose`). `run-integration.ps1` adds a final `post_stop_restore`
check (settings and chaperone files byte-identical, no test driver registered).

## Pose hook (driver)

`driver/hooks.*` hooks `IVRServerDriverHost::TrackedDevicePoseUpdated` with MinHook at `Init`:

- The vtable index is not hard-coded: `hooks::VtableIndex<Iface>(lambda)` calls the method on a
  fake object whose vtable slots record their index, so it follows the declaration order of the
  `openvr_driver.h` in use (`TrackedDevicePoseUpdated` = 1). Logged at `Init`.
- Versions tried, newest first: `IVRServerDriverHost_006` (header version), `IVRServerDriverHost_005`.
  Every `GetGenericInterface` call and its result is logged. If two versions share one function
  it is hooked once; distinct functions get their own detour/trampoline.
- Why this sees every driver's poses: vrserver gives each driver its own `IVRDriverContext`, and the
  host objects it hands out are instances of the same vrserver class, i.e. one vtable and one
  function body per method. We take the function address from the vtable of *our* host object
  and patch the function's code (MinHook), not our object's vtable slot, so calls made by other
  drivers on their own host objects run through the detour too. Same approach as OpenVR Space
  Calibrator's `InterfaceHookInjector` (which hooks `_005`/`_006` at vtable index 1).
  Confirmed in test mode when `driver.log` shows testrig's devices with pose rates (test
  `03_passthrough`).
- The log line `hook target ... first bytes ...` notes when the function already starts with a
  jump (another hook such as Space Calibrator's, or an incremental-link thunk in debug builds
  of a test harness) — input for step 9.1.
- Detours start with `hooks::DetourGuard`: counts calls in flight (`Uninstall` waits up to 0.5 s
  for them before MinHook is uninitialized and the DLL unloads) and is inactive while hooks are
  disabled or when re-entered on the same thread (a `_005` host forwarding into the hooked
  `_006` function), so a pose is processed once. The original is always called with the
  unchanged arguments.
- Any failure (MinHook, no host interface) is logged as `pose hook NOT active: <reason>` and the
  driver keeps running without the feature (`hooks::GetStatus().error`).

Offline check without SteamVR: a scratch harness that compiles `driver/hooks.cpp`,
`pose_state.cpp`, `log.cpp` with fake `IVRDriverContext` / `IVRServerDriverHost` (two objects of
one class plus a `_005` shim class) / `IVRProperties` / `IVRDriverLog`, or loads
`driver_vrchatrecal.dll` through `HmdDriverFactory` with the same fakes, then submits poses and
compares what the fake host's original function receives byte for byte. (Note that
`VR_INIT_SERVER_DRIVER_CONTEXT` needs non-null `IVRSettings`, `IVRDriverManager` and
`IVRResources` too.)

`driver/pose_state.*` keeps the latest submitted `DriverPose_t` per device index (64 slots,
one cache line aligned slot each) with a timestamp (QPC ns) and an update counter. The detour
writes with a sequence lock (writer claims the slot by CAS, so two threads writing one index
can't interleave; after ~1000 spins the sample is dropped instead of blocking); readers
(`pose_state::Latest`) retry until they get a consistent copy. No allocation, no locks in the
detour. Harness results (Debug build, fake host): two writer threads + one reader on one index
for 0.5 s, ~3.7 M stores / 2.9 M reads, 0 torn reads; overhead of the hooked call ~90 ns
(hook + guard + store incl. `QueryPerformanceCounter`) vs. ~25 ns for the plain virtual call.

`driver/device_map.*` is the index → serial map. The detour only flags an index (first pose, or
`deviceIsConnected` false → true); `RunFrame` reads `Prop_SerialNumber_String`,
`Prop_DeviceClass_Int32`, `Prop_ControllerRoleHint_Int32`, `Prop_ModelNumber_String` through
`vr::VRProperties()` (property reads stay off other drivers' threads), retries unreadable
serials once per second, and also refreshes on `VREvent_TrackedDeviceActivated`. driver.log:

```
device [3] new: serial=testrig-left class=controller role=left model="testrig controller"
devices (11): 0:testrig-hmd(hmd,-,250Hz), 1:testrig-left(controller,left,250Hz), ..., 7:testrig-left_elbow(tracker,optout,0Hz,disconnected,invalid)
```

The `devices` line is written every 5 s from `RunFrame` (rate = poses per second since the
previous line). `changed` instead of `new` when a refresh finds different properties.

Integration test `tests/integration/03_passthrough.ps1`: hook active, every testrig serial in the
serial map with class/role/model, device list with rates > 10 Hz, `vrprobe` raw poses equal the
scripted poses within float precision for all presets and an arbitrary `set_pose`, and
`remove_device`/`add_device` shown as disconnected/connected.

## Driver data folder

The driver keeps `config.json`, `snapshot.json` (+ `snapshot.prev.json`) and `driver.log` in
`%APPDATA%\VRChatRecalibrator\` unless the string setting `driver_vrchatrecal.data_dir` is set
(environment variables such as `%LOCALAPPDATA%` are expanded). `scripts/steamvr-test.ps1 start`
sets it to `%LOCALAPPDATA%\VRChatRecalibrator\steamvr-test\data\` and empties that folder, so
integration tests never read or overwrite the user's snapshot, config or log. TestLib:
`Get-TestDataDir`, `Get-TestSnapshotPath`, `Get-TestConfigPath`; `Get-DriverLogPath` returns the
test folder's `driver.log`. The folder is logged at `Init` (`data folder: ...`,
`data folder from setting driver_vrchatrecal.data_dir`).

## Driver wiring (controller)

`driver/controller.*` runs on the `RunFrame` thread: it loads config and snapshot at `Init`,
starts the IPC server (`ipc: listening on ... (4 instances)`), executes queued requests every
frame (`IpcServer::ProcessPending`) and ticks the state machine. `set_config` validates the whole
partial config first (an invalid key refuses the request and changes nothing), then applies and
saves it. `floor` stores the raw-to-standing transform. Status: hooks health from
`hooks::GetStatus()`, devices from `device_map` (connected = connected and valid pose,
`in_snapshot` by serial), snapshot devices with their current connection, triggers
`available=false` ("not implemented" until phase 8). `Cleanup` stops the IPC server before the
hooks are removed.

Offline check: a scratch harness loads `driver_vrchatrecal.dll` through `HmdDriverFactory` with
fake `IVRDriverContext` / `IVRServerDriverHost` / `IVRProperties` / `IVRSettings` (returns
`data_dir`) / `IVRDriverLog`, runs a `RunFrame` thread and a "device driver" thread that submits
poses on another host object, and drives the driver with `ipc_cli --no-vr --floor ...`. It refuses
to run if `\\.\pipe\VRChatRecalibrator` already exists (a real driver is loaded).

## Recording (driver)

`driver/recorder.*` (pure, unit-tested in `tests/unit/test_recorder.cpp`) + `controller.cpp`:
`record` is refused unless the pose hook is active, a floor transform is known and a headset is
connected with a valid pose. After the countdown, the averaging window starts: every device that
is connected and tracked at that moment is registered, and every `RunFrame` adds one sample per
device whose `pose_state` update counter changed (world pose via `WorldPoseFromDriverPose`,
only `deviceIsConnected && poseIsValid` poses). At the end of the window (after one last
collection) each device's samples are averaged (`AveragePoses`), frame S is built from the
averaged headset (`FloorFrame(position, HeadingFromForward(rotation), rawToStanding)`), every
device is stored as `Inverse(S) * average`, `headset_height` = averaged headset height above the
floor, and the snapshot is saved atomically with the old one kept as `snapshot.prev.json`.
Devices with fewer than 3 samples are skipped and logged
(`recording: skipped <serial> (<n> samples): too few poses in the window`); no headset (or fewer
than 3 headset samples) fails the recording (`RECORDING -> IDLE (recording failed: ...)`). A
headset tilted more than 45° is logged as a warning. Success is logged as
`recording: snapshot saved to <path>: N devices (...), headset height X m, ...`. Snapshot roles:
`hmd`, `left_hand`, `right_hand` (controller role hint), empty for trackers.

## Replay (driver)

`driver/replay.*` (unit-tested in `tests/unit/test_replay.cpp`), called from the pose detour in
`hooks.cpp` right after `pose_state::Store`:

- At ACTIVE entry (`Controller::EnterActive`, RunFrame thread) the anchor headset is chosen (the
  snapshot's headset serial if it has submitted a pose, else any headset), the heading is
  latched (`heading_mode` auto: `HeadingAuto` of the real headset rotation; fixed:
  `StandingYawToRaw(fixed_heading_deg)`), and an immutable table (index → pose in S, heading,
  headset index, raw-to-standing) is published through an atomic pointer. Log:
  `replay: active, heading 180.0 deg (up), anchor headset [0] at (...); replayed: serial[index], ...; not connected: ...`.
- The detour computes `A * snapshotPose` itself (cheap math, no lag behind the headset):
  `A = FloorFrame(headset X/Z, heading, rawToStanding)`. For the headset's own pose the submitted
  real pose is the anchor; other devices use the headset's latest real pose from `pose_state`.
  If the headset pose is invalid/disconnected, the held anchor is used (last tracked headset
  position, refreshed by `RunFrame`; at activation the headset's position then). The replayed
  headset keeps the real X/Z at the recorded height. Devices whose real pose says
  `deviceIsConnected=false` and devices not in the snapshot pass through unchanged. The
  substituted pose is `MakeWorldDriverPose` (identity frames, zero velocities, valid, connected,
  `Running_OK`), passed with `min(caller's struct size, sizeof(DriverPose_t))`.
- No allocation, lock or throw in the detour: the replayed pose is a stack `DriverPose_t`; tables
  are never freed while hooks are installed (`replay::ReleaseRetired()` in `Cleanup` after
  `hooks::Uninstall`). The held anchor is a single-writer sequence lock.
- Twice a second during ACTIVE the controller re-checks the serial → index mapping; a snapshot
  device that appears later is added by re-publishing the table (heading and held anchor kept).
- Re-submission (7.2): every `RunFrame` while ACTIVE, each replayed device whose driver hasn't
  submitted for 4 ms (drivers that only send on change) and wasn't re-submitted in the last 4 ms
  gets its current replayed pose (`replay::CurrentReplayedPose`, anchor from the latest headset
  pose) through `hooks::SubmitPoseUnprocessed` on the host object the device's own driver used
  (`pose_state::HostOf`). That call runs with the detour depth raised, so the detour neither stores
  nor substitutes it (`pose_state` keeps only real poses).
- Leaving ACTIVE (any cause, also `Cleanup`) unpublishes the table, waits up to 5 ms for detours
  still running (one may have loaded the table just before), then re-submits each replayed
  device's latest real pose once the same way:
  `replay: stopped (<cause>), real poses re-submitted for N devices`.
- Arm/activate are refused without an active pose hook, a floor transform or a headset.

Heading note: in the `lying_side` preset the headset's forward (+X) and up (+Z) vectors are both
exactly horizontal, a tie that the up/forward rule resolves to *forward* (+X), not +Z as the
preset description suggests; any slight tilt decides it. The replayed body is self-consistent
either way (every device, headset included, is replayed with the same heading).

Offline check (harness, Debug DLL): record a standing T-pose via `ipc_cli record`, move the fake
devices to a lying pose, `ipc_cli activate`: the fake host receives `A * snapshot` for every
snapshot device (heading 180° from the up vector, anchor under the real headset, headset at
recorded height), a device not in the snapshot passes through, the anchor follows the headset and
is held while it reports invalid poses with a garbage position, `cancel` and timer mode bring
real poses back, fixed heading 90° turns the T-pose to face −X.
Re-submission offline check: with the fake device driver paused during ACTIVE, the fake host keeps
receiving the replayed poses of the snapshot devices (on the device driver's host object) and
nothing for the device outside the snapshot; after `cancel` each replayed device received exactly
its last real `DriverPose_t` (byte-identical) and nothing after that.

Integration test `tests/integration/06_record.ps1` (6.3): `standing_tpose` →
`ipc_cli record` (1 s countdown shown in status, second `record` refused) → `snapshot.json` in the
test data folder has all 11 serials with class/role, `heading_source` forward, `headset_height` =
the headset's standing height, and every device at its preset raw pose moved to the floor under the
headset (frame S); a second recording keeps the first file byte-identical as `snapshot.prev.json`;
an untracked device (`lose_tracking`) is left out; `record` without a tracked headset is refused and
leaves the snapshot unchanged; the user's `%APPDATA%` snapshot is untouched.

Integration test `tests/integration/07_replay.ps1` (7.3; Debug builds only, it uses
`activate`): records `standing_tpose` with the right elbow untracked (outside the snapshot), then
for `lying_back`, `lying_side` and `seated` activates and checks with `vrprobe` that every
snapshot device is at `A * snapshotPose` under the real headset X/Z with the heading the driver
logged (compared with the up/forward rule; the exact `lying_side` tie may go either way), the
replayed headset at the recorded standing height, the elbow passing through; turning and moving
the headset keeps the heading and moves the anchor; `cancel` brings the real poses back within
2 s. Also: arm + dashboard close → ACTIVE, testrig `submit_mode on_change` (replay and the return
to real poses via re-submission), timer mode (3 s) and the 30 s hard timeout (with `timer_seconds`
60: in the default test mode trigger detection is unavailable, so the 8.2 timer fallback would
otherwise end ACTIVE after 10 s, before the hard timeout).

## Trigger detection (driver)

`driver/trigger_watch.*` hooks `IVRDriverInput::CreateBooleanComponent`, `CreateScalarComponent`,
`UpdateBooleanComponent` and `UpdateScalarComponent` at `Init` (right after the pose hook, same
MinHook registry, removed by `hooks::Uninstall`):

- Vtable indexes are probed from the header (`VtableIndex`, 0-3 in every `IVRDriverInput` version).
  Versions looked up, newest first: `IVRDriverInput_005` (header), `_004`, `_003`, `_002`, `_001`;
  every `GetGenericInterface` result is logged and each distinct function is hooked once (a version
  whose functions are the same as an earlier one's is logged as "already hooked"). Same reasoning as
  the pose hook: the function bodies are patched, so every driver's calls on its own input object
  run through the detours. Log: `trigger: input hooks active (IVRDriverInput_005, ...)`.
- Detours start with `DetourGuard` (a shim of an old version forwarding into the hooked newest
  function is processed once) and pass every argument and return value through untouched. Create:
  after the original returned `VRInputError_None`, the handle is recorded in `driver/trigger_state.*`
  (core, unit-tested): a fixed 4096-entry lock-free hash set of every boolean/scalar handle created
  since `Init`, plus up to 32 trigger slots for `/input/trigger/value` and `/input/trigger/click`
  (handle, property container, kind). Update: hash lookup, then an atomic store of the value (click:
  1/0) and an update counter. No allocation, no lock, no logging in the detours.
- `RunFrame` (`trigger_watch::RunFrame`, after `device_map::RefreshDeviceInfo`) maps each trigger
  component's property container to a device index by comparing with
  `TrackedDeviceToPropertyContainer(index)` of the devices `device_map` knows (at most every 250 ms
  while something is unmapped), logs `trigger: /input/trigger/value of testrig-left [1] (role left), handle ...`,
  and computes each hand's level from the devices whose role hint is LeftHand / RightHand
  (`CombineHand` in `driver/trigger_logic.*`: the highest value component; the click, 1/0, when the
  hand has no value component or its value never updated while the click did). Status `triggers`:
  `left` / `right` levels, `available` when both hands have a trigger component.

Offline check (harness 3 = harness 2 + fake `IVRDriverInput`: a `_005` object and a `_003` shim class
with its own functions forwarding into the `_005` object, `_004`/`_002`/`_001` not offered): 8 hooks
installed (4 per distinct class); components created through either object are mapped to the fake
left/right controllers and a tracker (ignored for the hands); the fake receives exactly the
arguments the caller passed (handle, value, time offset, scalar type/units) exactly once even through
the shim, and the caller gets the fake's handle and error codes (`InvalidParam` on a failing create,
`InvalidHandle` on a bad update); status shows `left` 0.5 / `right` 1.0 (click only) and follows
changes. Components created before the DLL's `Init` are not seen (status unavailable).

### Load order and "trigger detection unavailable" (8.2)

Our hooks only see input components created after vrchatrecal's `Init`. A driver that is loaded
earlier and creates its controllers in its own `Init` (or any time before ours) has already called
`Create*Component`; those handles can't be mapped afterwards (the API has no way to enumerate them).

- Detection: an `Update*Component` call for a handle that was never seen created is counted
  (`trigger_state::UnknownUpdates`, logged once: `trigger: input updates for components created before
  the hooks ...`), and every hand controller (role hint left/right) that sends poses but has no mapped
  trigger component is listed. `EvaluateAvailability` (`trigger_logic.*`, unit-tested) builds the
  status: `available` only when both hands have a trigger component; otherwise `reason` per hand, e.g.
  `left: trigger of testrig-left created before vrchatrecal loaded (driver load order); right: ...
  (input updates seen from components created before the hooks)`, `left: no controller`, or (no
  unknown updates seen, so not provably the load order) `left: no trigger component seen for X`.
  `input hooks not active: <error>` when the hooks couldn't be installed. Changes are logged
  (`trigger: detection available (left: ..., right: ...)` / `trigger: detection unavailable: ...`).
- Decision: **automatic fallback to the timer.** When ACTIVE is entered with `auto_end = triggers`
  and detection is unavailable at that moment, that ACTIVE period ends by `timer_seconds` like timer
  mode (state machine callback `triggers_available`, unit-tested); the transition says so:
  `ARMED -> ACTIVE (dashboard closed: trigger detection unavailable, ending by timer after 10 s: <reason>)`,
  and `remaining_seconds` counts down the timer. The config is not changed; the next activation
  checks again. Rationale: without trigger input the user could only wait for the 30 s hard timeout
  (or reach the overlay's Cancel button), which is worse than the configured timer. If detection is
  lost during ACTIVE in triggers mode, the hard timeout still ends it.

Offline check (harness 3, stage `triggers_early`): components created on the fake input object before
the DLL is loaded, then updated → status unavailable with the reason naming `dev-1`/`dev-2` and the
unknown updates; `activate` in triggers mode with `timer_seconds` 1.5 →
`IDLE -> ACTIVE (activate: trigger detection unavailable, ending by timer after 1.5 s: ...)`, IDLE by
`timer` after 1.5 s.

Integration test `tests/integration/08_trigger_load_order.ps1` (passes) restarts test mode with
`Restart-TestMode` (TestLib; `steamvr-test.ps1 stop` + `start -TestrigSettings ...`, so settings are
backed up and restored as usual; the test data folder is emptied by each start):
A) defaults (testrig, the forced HMD driver, is loaded before vrchatrecal and creates its controllers
in `Init`): unavailable with the load-order reason, updates counted, arm + dashboard close in triggers
mode ends by the 3 s timer even with both triggers pulled; B) `device_creation_delay_ms = 4000`:
available, value and click components of both controllers mapped with the right roles, levels follow
`set_input`; C) `manual_device_creation`: `left: no controller; right: no controller` until
`create_devices`, then available. The session stays in mode C for the following tests;
`run-integration.ps1` passes `-Config`/`-KeepOtherDrivers` to the restarts through
`$global:VrcrConfig` / `$global:VrcrKeepOtherDrivers`.

#### Can vrchatrecal load before the controller drivers?

Findings (read-only look at the installed SteamVR and its logs, 2026-12; SteamVR 2.x):

- SteamVR orders drivers by the per-driver setting `driver_<name>.loadPriority` (higher loads
  earlier; default 0 from `resources/settings/driver_defaults.vrsettings`), ties alphabetically by
  driver name. A driver can ship its own default in its `resources/settings/default.vrsettings`, and
  users can override it in `steamvr.vrsettings`. Values seen: Virtual Desktop's driver ships
  `loadPriority: 1000`, `vrlink` 110, `gamepad` -50, `ivry` -100, `kinoni` -800, `amdwvr` -900,
  `null` -999 (SteamVR's `default.vrsettings` and the drivers' own files). Valve's patch note for the
  setting: "Add a per-driver loadPriority (higher is earlier loading) to control the order that we
  check drivers for available HMDs"; OpenVR v1.5.17 release notes: users can override it in
  `steamvr.vrsettings`, equal priorities load alphabetically. Before `loadPriority`, the alphabetical
  order was the only lever (which is why OpenVR Space Calibrator's driver folder is named
  `01spacecalibrator`).
- `vrserver.txt` of this machine (Quest via the `oculus` driver, Virtual Desktop and SlimeVR
  installed): `VirtualDesktop` (1000), `vrlink` (110), `lighthouse`, `oculus` are loaded first while
  SteamVR looks for an HMD (oculus adds the headset inside its `Init`), then the remaining
  `alwaysActivate` drivers (`oculus_legacy`, `slimevr`, ...) - vrchatrecal (`alwaysActivate`,
  priority 0) would load in that second group. The Touch controllers were added later
  (`1PASH5D1P17365_Controller_Right` ~0.85 s after the drivers loaded, `_Left` minutes later when it
  woke up), Virtual Desktop's `HANDL`/`HANDR` likewise; i.e. on this setup the controllers'
  components are created after our `Init` and are seen. Controllers that already exist while their
  driver's `Init` runs (e.g. a driver that creates them synchronously, or the testrig default) are
  missed.
- `steamvr.forcedDriver` (test mode: `testrig`) is loaded first regardless.
- Applied in 9.2: the package ships `"loadPriority": 10000` in
  `package/resources/settings/default.vrsettings` (`driver_vrchatrecal` section), above Space Calibrator's
  9999 and Virtual Desktop's 1000, so vrchatrecal is initialized before the HMD/controller drivers
  (their trigger components are seen) and its pose hook is the innermost one (see "Coexistence" below).
  It provides no devices and has no `hmd_presence`, so it should not affect HMD selection; to confirm
  on real hardware at checkpoint 10.1 (driver order in `vrserver.txt`, headset found, `trigger:
  detection available` in `driver.log`).

### Ending ACTIVE with the triggers (8.3)

`TriggerEndDetector` (`driver/trigger_logic.*`, unit-tested with a fake clock in
`tests/unit/test_trigger.cpp`) runs in `Controller::RunFrame` before `StateMachine::Tick`, only while
ACTIVE in triggers mode (`StateMachine::UsesTriggers()`: not in timer mode, not after the 8.2
fallback). `Controller::EnterActive` resets it. Per frame it gets each hand's level from
`trigger_watch` (value, click 1/0 as fallback, `nullopt` when the hand has no trigger):

1. `wait_release`: each trigger must be seen below 0.2 once since activation (latched per hand, so
   triggers held while entering ACTIVE count only after they are let go; the two needn't be released
   at the same moment).
2. `wait_pull`: both at or above `trigger_threshold` (default 0.5) at the same time.
3. `pressed`: latched once both were pulled together, however briefly. Nothing happens while they
   are held.
4. `confirming`: both let go (below 0.2; a hand that becomes unavailable counts as let go). After
   `trigger_confirm_delay_ms` (default 100) it ends, even if a trigger is pulled again in the
   meantime. Fake mode therefore ends on triggers up, so VRChat sees the whole press and release
   with the T-pose. History: until Phase 14 the triggers had to be held for 300 ms, and the user's
   quick presses were dropped. Commit 97ac37d then ended fake mode 300 ms after triggers down. The
   user asked for it to end on triggers up plus a tiny delay instead.
5. `confirmed` → `StateMachine::TriggersConfirmed` → `ACTIVE -> IDLE (triggers)`.

The hard timeout (30 s) always applies; timer mode never looks at the triggers. driver.log:
`triggers: both released, waiting for both >= 0.50 (left 0.10, right 0.00)`,
`triggers: both pulled (left 0.90, right 1.00), ending when both are let go`,
`triggers: both let go (left 0.00, right 0.00), ending in 100 ms`,
`triggers: confirmed (left 0.00, right 0.00; left dev-1, right dev-2)`.

Offline check (harness 3, stages `record triggers`; done before the triggers-up change): left hand =
value + click, right hand = click only (through the `_003` shim): activation with both held → still
ACTIVE after 0.8 s; released, then each trigger alone → ACTIVE; both held → IDLE (triggers), replay
stopped; timer mode with both pulled → IDLE (timer) after `timer_seconds`.

Integration test `tests/integration/09_triggers.ps1` (8.4): restarts test mode with
`device_creation_delay_ms = 3000` unless trigger detection is already available (after `08` it is);
mapping (status `left`/`right` follow `testrig-left`/`-right`, driver.log roles); arm + dashboard
close in triggers mode with both triggers held → no end; released, each trigger alone, one below the
threshold → no end; both pulled and held → still ACTIVE; one let go → still ACTIVE; both let go →
IDLE (triggers) after ≥ 300 ms (the test's delay) with the right values per hand in the log and the
real (`lying_back`) poses back; with a 1.5 s delay, a 150 ms press of both ends it 1.5 s after the
release; timer mode (4 s) ignores pulled triggers and ends by the timer.

## Dashboard overlay tests (11.2, 11.6)

Helpers: `tests/integration/lib/OverlayLib.ps1`. The overlay under test is
`build\bin\<Config>\vrchatrecal_overlay.exe`, started by the tests (`--log`, `--dump-png`,
`--test-image`, debug-only `--test-click <widget id|x,y>`); `vrprobe show-dashboard` opens the
dashboard on it and `vrprobe overlay --png` saves what SteamVR holds (`GetOverlayImageData`).
Review images: `%LOCALAPPDATA%\VRChatRecalibrator\steamvr-test\overlay-images\`.

- `11_overlay_texture`: the test image (four quadrants, 1600x1100) read back through
  `GetOverlayImageData` matches; overlay log shows VR_Init, renderer adapter, thumbnail,
  `SetOverlayTexture` ok.
- `12_overlay`: restarts test mode with `device_creation_delay_ms = 3000` (trigger detection
  available). Record T-pose clicked → floor sent before record, countdown, snapshot saved; settings
  clicked (auto-end timer, timer +5 s) → `set_config`, `config.json`, shown again after an overlay
  restart; Fake T-pose → ARMED, testrig system button closes the dashboard → ACTIVE
  (`dashboard closed` reported by the overlay); Cancel → IDLE; a second instance exits with code 4.
  Images: `no_snapshot` (usually already in the countdown, the click is quick), `recording_countdown`,
  `idle`, `settings_timer`, `armed`, `active`.

Findings from the first runs:

- Room setup blocks the dashboard (see "Real SteamVR behaviour" above); test mode adds a chaperone
  for the testrig universe so it isn't launched.
- `--test-click` targets are resolved from the layout of the last rendered frame. Clicks start as
  soon as the overlay is visible and has a status, which can be before a frame with the settings
  section was rendered (`test-click: unknown target 'auto_end_timer'` 12 ms before the first
  texture). `TestClicker` now retries an unresolved target for 30 frames before giving up.
- When an overlay is restarted while the dashboard is open, SteamVR shows the new overlay with the
  same key again, so it is visible (and clicks start) before `Show-OverlayDashboard` is called.

## Overlay lifecycle (12.1, 12.2)

`driver/overlay_launcher.*`: at the end of `Init` the driver starts
`vrchatrecal_overlay.exe` from its own `bin\win64\` folder (found with `GetModuleHandleEx` +
`GetModuleFileName` on the DLL), unless the overlay's single-instance mutex
`Local\VRChatRecalibratorOverlay` exists (an overlay is already running) or the bool setting
`driver_vrchatrecal.launch_overlay` is `false` (default `true`, in the package's
`default.vrsettings`; test mode sets it to `false`). The process is created suspended (working
folder = its own folder, no arguments), put into a Job Object with
`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` and resumed. vrserver holds the only job handle, so when
vrserver ends without `Cleanup` (crash, killed) Windows closes the handle and kills the overlay.
driver.log: `overlay: started <path> (pid N, job: kill on close)`.

The overlay is started while vrserver is still loading drivers; its `VR_Init` retry (Background
init first, so it never starts SteamVR itself) now waits up to 60 s.

`Cleanup`: the controller sets `overlay_should_quit` in every status it answers, then
`overlay_launcher::Stop` keeps serving IPC requests (`Controller::ServeIpc`, since `RunFrame` no
longer runs) for up to 2 s while waiting for the overlay to exit (it polls status at ~4 Hz), then
terminates it and closes the job. On a normal SteamVR quit the overlay has usually already exited
on `VREvent_Quit` (`overlay: had already exited (pid N, exit code 0)`).

Integration test `18_overlay_lifecycle` (runs in Debug and Release; restarts test mode with
`launch_overlay = true` and delayed controller creation, three times):

1. the overlay runs from `build\package\vrchatrecal\bin\win64\`, its parent is vrserver, driver.log
   names its pid, `overlay.log` (test data folder) shows `driver connected`; the user-guide flow
   with no debug features: dashboard opened (vrprobe), the overlay reports it, `ipc_cli record`,
   `ipc_cli arm`, testrig system button closes the dashboard → ACTIVE (headset replayed at the
   recorded height), one trigger alone doesn't end it, release + both pulled → IDLE (triggers); a
   manually started second copy exits with code 4 while the first keeps running. Then a graceful
   quit (testrig `quit`): overlay gone within 5 s of vrserver, `VREvent_Quit` in overlay.log,
   Cleanup logged that it had exited.
2. graceful quit again.
3. "crash": every SteamVR process of the session is killed (vrmonitor/vrstartup first); Cleanup
   never runs, the overlay is gone within 5 s (job object).

After each: no `vrchatrecal_overlay.exe` left. Finally test mode is restarted with the defaults
and the log shows `overlay: not started (driver_vrchatrecal.launch_overlay is false)`.

Found while writing it: with both testrig triggers held (value 1, click 1) the testrig system
button did not close the SteamVR dashboard (the driver stayed ARMED); with the triggers released
it does. In real use the trigger that pressed **Fake T-pose** is released before the system
button is pressed, so this doesn't matter, but the user guide says to let go of the triggers first.

## Coexistence with other pose hooks / Space Calibrator (9.1, 9.2)

### Space Calibrator on this machine

Not installed (2026-12): no `01spacecalibrator` folder in `SteamVR\drivers`, not registered in
`openvrpaths.vrpath` (registered: Virtual Desktop's `OpenVRDriver`, `Documents\driver_asvr\asvr`), no
`driver_01spacecalibrator` section in `steamvr.vrsettings`, never mentioned in `vrserver.txt`. So the
interaction was tested with a stand-in driver (`testhook`, below) built from Space Calibrator's source.

### How Space Calibrator hooks (source read 2026-12)

Same scheme in pushrax/OpenVR-SpaceCalibrator (`OpenVR-SpaceCalibratorDriver/InterfaceHookInjector.cpp`,
`Hooking.h`) and the maintained hyblocker fork (`src/driver/interface_hook_injector.cpp`, `hooking.h`;
also the Steam release):

- Driver `01spacecalibrator` (`alwaysActivate`). The hyblocker fork ships
  `driver_01spacecalibrator.loadPriority = 9999` in its `default.vrsettings`, so it loads before nearly
  every driver; pushrax's original relies on the `01` name (alphabetical order at equal priority).
- `Init` → `InjectHooks`: `MH_Initialize`, then MinHook on `IVRDriverContext::GetGenericInterface`
  (vtable slot 0 of its own context object, i.e. the function body shared by every driver's context).
- That detour calls the original and, the first time anyone asks for `IVRServerDriverHost_005` / `_006`,
  hooks `TrackedDevicePoseUpdated` (vtable slot 1 of the returned object) with
  `MH_CreateHook(vtable[1], ...)` + `MH_EnableHook`: the function code is patched, like ours. So its pose
  hook is installed **lazily, during the first `GetGenericInterface(IVRServerDriverHost_00x)` call after
  its Init** — by whichever driver asks next (in our `hooks::Install` too, if SC loaded first).
- Pose detour: copies the pose (only when `unPoseStructSize == sizeof(DriverPose_t)`), sends it to its
  app over IPC (calibration / continuous calibration read these poses), applies the device's
  transform to `qWorldFromDriverRotation` / `vecWorldFromDriverTranslation` (or moves "hidden" trackers
  9001 m up), may drop the pose (`HandleDevicePoseUpdated` returns false), then calls the original.
- `Cleanup` → `DisableHooks`: `MH_RemoveHook` for each hook (restores the bytes it saved when it hooked)
  and `MH_Uninitialize`.

### Hook order

MinHook chaining: a second `MH_CreateHook` on an already patched function copies the existing `jmp`
into its trampoline and patches the function again, so **the hook installed last runs first**; each
detour passes its (possibly changed) pose on to the earlier one, the first-installed hook runs last,
right before vrserver's code.

What we need: our hook must run **last** ("innermost", installed first):

- recording must see the final poses (with SC's calibration applied), the ones apps see;
- the replayed poses must reach vrserver unchanged.

If ours runs first ("outermost", SC installed first), we record uncalibrated tracker poses and SC then
applies its offset `T` on top of the replayed pose: the tracker ends up at `T·A·S⁻¹·p` instead of
`A·S⁻¹·T·p`. With a yaw rotation in `T` and an anchor `A` far from where the snapshot was recorded,
the difference is `(R_T − I)·t_A − (R_A − I)·t_T` — e.g. 30° of SC yaw and 2 m to the bed puts the
trackers ~1 m away from the replayed headset. Recording "with the same SC calibration active" does
not fix this, so the plan's fallback (document that) is not enough; the order has to be right.

### Detection (driver)

- At hook time `hooks.cpp` follows the target's jump chain (`E9`/`EB`/`FF 25`/`48 FF 25`, also through
  a MinHook relay) to the module it ends in. A jump into another module = a hook installed before ours:
  `hook X: already hooked by driver_01spacecalibrator.dll; ours is installed over it, so ours runs FIRST ...`.
- After `MH_EnableHook` the first 16 bytes (our jump) are kept; `hooks::CheckChain()` (RunFrame, once a
  second) compares them: a jump into another module = someone hooked over ours
  (`hook chain: X was hooked over ours by driver_testhook.dll (installed after ours): ... runs first, ours
  runs after it`), no jump = our patch was removed.
- Status `hooks.order`: `only`, `innermost` (others hooked after ours: good), `outermost` (others hooked
  before ours: they change our replayed poses), `middle`; `hooks.hooked_before` / `hooked_after` (module
  names) and `hooks.warning` (outermost / removed). Logged at Init (`hooks: pose hook order: ...`) and on
  change. The overlay shows the warning under "Pose hook".

### Forwarding thunks (found while testing 9.1)

The 16-byte dumps of the hook targets showed that vrserver's older interface versions are one-line shims
into the newest object, and that the linker folded identical shims of different interfaces into one
function:

```
IVRServerDriverHost_005::TrackedDevicePoseUpdated  48 8B 49 08 48 8B 01 48 FF 60 08   mov rcx,[rcx+8]; mov rax,[rcx]; jmp [rax+8]
IVRDriverInput_004::UpdateBooleanComponent         (same address)
IVRDriverInput_004::CreateBooleanComponent         48 8B 49 08 48 8B 01 48 FF 20      ... jmp [rax]
IVRDriverInput_004::CreateScalarComponent          48 8B 49 08 4C 8B 11 49 FF 62 10   ... jmp [r10+10h]
IVRDriverInput_004::UpdateScalarComponent          48 8B 49 08 48 8B 01 48 FF 60 18   ... jmp [rax+18h]
```

`IVRServerDriverHost_006::TrackedDevicePoseUpdated` and `IVRDriverInput_005`/`_003`/`_002`/`_001` are real
functions. A detour on a folded shim also receives every other interface's calls through that code (the
`_005` pose detour would get `UpdateBooleanComponent(handle, bool, double)` calls and read a pose from the
bool) — a latent crash before 9.1, also present in Space Calibrator's `_005` hook. Now an **older**
version (a newer one is already hooked) is not hooked when it is a forwarding thunk
(`hooks::IsForwardingThunk`) or already starts with another module's jump (can't be checked; most likely
such a thunk): `hooks: IVRServerDriverHost_005::TrackedDevicePoseUpdated at ... is a forwarding thunk
(...): not hooked (a shim's calls reach the hooked IVRServerDriverHost_006)`. Its calls still reach our
detour through the hooked newest function.

### `testhook` (test-only Space Calibrator stand-in)

`testrig/testhook/driver_testhook.cpp`, folder `build/testrig/testhook/` (target `testhook_package`).
Hooks exactly like Space Calibrator (`GetGenericInterface` detour, lazy pose hook on `_005`/`_006`,
`MH_RemoveHook` + `MH_Uninitialize` at Cleanup) and applies a calibration offset (default 30° yaw,
translation (0.4, 0, −0.25)) to every `GenericTracker`. Settings `driver_testhook`: `loadPriority`
(default 9999 like the hyblocker fork), `pose_hook_delay_ms` (0: asks for `IVRServerDriverHost_006`
itself in Init, like a driver loaded right after it; > 0: from RunFrame after that delay),
`offset_yaw_deg`, `offset_x/_y/_z`, `log_path` (test mode: `data\testhook.log`).
`steamvr-test.ps1 start -TestHook [-TestHookSettings '<json>']` registers it for the run (unregistered,
config folder removed at stop like the others); TestLib `Restart-TestMode -TestHook -TestHookSettings @{...}`.

Findings with it (SteamVR 2.x, test mode):

- `loadPriority` from a driver's own `resources/settings/default.vrsettings` is honoured for drivers
  registered with `vrpathreg` (testhook 20000 loaded before vrchatrecal 0, testhook −10 after it).
- Cleanup runs in reverse load order (`vrchatrecal cleanup` before `testhook: cleanup` when testhook
  loaded first), and SteamVR exits gracefully with both hooks installed in either order.

Integration test `tests/integration/13_hook_order.ps1`: A) testhook loaded first → `order` outermost,
`hooked_before` = `driver_testhook.dll`, warning, testhook's offset visible to apps; B) testhook loaded
after vrchatrecal and hooking 6 s later → `innermost` via the RunFrame check, no warning, the `_005` and
`IVRDriverInput_004` thunks not hooked.

### Decision (9.2): load first, never unhook a chained hook

Re-hooking cannot put us *under* a hook that was installed before ours: that needs the other module's
trampoline, which isn't discoverable, and its patch must not be removed (its own `MH_RemoveHook` would
later write back stale bytes). Instead:

- **Load before Space Calibrator.** The package's `default.vrsettings` sets
  `driver_vrchatrecal.loadPriority = 10000` (hyblocker SC: 9999; pushrax SC and most drivers: 0). Our
  Init then hooks first, SC's lazy pose hook is installed later over ours, and ours runs last. Verified
  with testhook at its default 9999 (test 13 C): order `innermost`, the snapshot contains the calibrated
  tracker poses (what apps see), replayed poses reach apps without the offset, also the ones re-submitted
  for an only-on-change driver.
- **Re-submission bypasses hooks above ours.** `hooks::SubmitPoseUnprocessed` (7.2 re-submission and the
  real poses after ACTIVE) now calls our trampoline for the host's function instead of the vtable, so the
  pose continues exactly where our detour's output would: SC (installed after ours) doesn't apply its
  offset to a replayed pose, and doesn't apply it a second time to the stored real pose (which already
  has it).
- **Safe Cleanup.** `hooks::Uninstall` only disables/removes a hook whose function still starts with our
  jump. If another hook was chained over ours, removing ours would write MinHook's saved bytes over the
  other jump, and that module's own cleanup would later restore a jump into our freed trampoline. Such a
  hook is left installed as a pass-through (detours inactive), MinHook stays initialized and the DLL is
  pinned (`GET_MODULE_HANDLE_EX_FLAG_PIN`) for the rest of the vrserver process:
  `hooks: removed N, left 1 installed as pass-through because another hook was installed over ours: ...
  (hooked over by driver_testhook.dll); DLL pinned`. With vrserver's reverse-load-order cleanup this
  only happens when the other hook was installed over ours although its driver loaded earlier (test 13 D,
  testhook with `lazy_hook = false`); the normal SC case cleans up SC first, which restores our jump.
- **If the order is still wrong** (a user override of `loadPriority`, or another tool that hooks before
  us), status/overlay show the warning from 9.1; the fake T-pose would then be distorted for every device
  SC calibrates (test 13 A shows the trackers replayed with testhook's offset on top).

## Hook failure handling (9.3)

- Every detour body (pose and the four input detours) runs inside `try { } catch (...)` and falls through
  to the original with the caller's arguments. (`catch (...)` with `/EHsc` catches C++ exceptions, not
  access violations; the detours don't dereference anything the caller didn't pass for this call, and the
  forwarding-thunk rule of 9.1 keeps calls of other interfaces out of them.)
- No allocation in the detours: idle path = `DetourGuard` (an atomic counter and a `thread_local int`),
  `pose_state::Store` (sequence lock in a static slot), `replay::Substitute` (one atomic load, returns at
  once without a replay table); input detours: lock-free fixed hash table.
- Failures leave vrserver running: status `hooks.pose_hook = false` with `hooks.error`, triggers
  `input hooks not active: ...`; `record`/`arm`/`activate` are refused with "pose hook not active"; the
  overlay shows "Pose hook unavailable". `hooks.error` now keeps the first pose-hook failure (input hook
  failures no longer overwrite it).
- Fault injection for tests, string setting `driver_vrchatrecal.debug_hook_failure` (read at Init, logged
  `hooks: debug_hook_failure = <mode>: hook installation will fail on purpose`; harmless in release
  builds, nobody sets it): `interface_version` (only `IVRServerDriverHost_999` / `IVRDriverInput_999`
  are looked up), `create_hook` (every `MH_CreateHook` reported as `MH_ERROR_NOT_EXECUTABLE`),
  `minhook_init` (`MH_Initialize` fails). `steamvr-test.ps1 start -DriverSettings
  '{"debug_hook_failure":"create_hook"}'`, TestLib `Restart-TestMode -DriverSettings @{...}`.

Integration test `tests/integration/14_hook_failures.ps1` (both modes, one test-mode restart each):
status as above, driver.log `pose hook NOT active` / `input hooks NOT active`, vrserver running and
testrig poses reaching vrprobe unchanged, `record` and `activate` refused.

## Pass-through overhead (9.4)

The pose detour reads the TSC (`__rdtsc`) on entry and right before calling the original and adds the
difference to relaxed atomics (time, calls, max). `Controller::LogOverhead` takes them every 10 s,
converts with the TSC rate measured against `QueryPerformanceCounter` over the same window, and logs:

```
pose hook overhead (10.0 s, idle): 10483 calls (1048/s), mean 87 ns, max 3.0 us per call in our detour before the original (TSC 4.69 GHz)
```

`idle` = the state was IDLE during the whole window (else `not idle`). What is measured: `DetourGuard`,
`pose_state::Store` (incl. its `QueryPerformanceCounter` timestamp), `replay::Substitute` (returns at once
when not ACTIVE) and the size check; not included: MinHook's jump/trampoline (a few ns) and the
measurement's own atomics (~10-20 ns).

Numbers (this machine, test mode, testrig: 11 devices at ~98 Hz, 2026-12-10):

| Build | Calls / 10 s | Mean | Max |
|---|---|---|---|
| Release | 10483 | **87 ns** | 3.0 µs |
| Debug | 10604 | 275 ns | 6.3 µs |

Well under the 1 µs target (the max is a single preempted call). Integration test
`tests/integration/15_overhead.ps1` waits for an idle window, prints the line and checks mean < 1 µs
(`run-integration.ps1 -Config Release -Filter 15_*` for the release numbers).

## Edge cases and standby (9.5)

Standby: SteamVR enters standby when the headset hasn't moved for `power.turnOffScreensTimeout`
(user setting; with 0.1 it took ~10 s in test mode, the testrig headset being still). vrserver logs
`0 - entering standby` / `leaving standby`; drivers get `VREvent_EnterStandbyMode` /
`VREvent_LeaveStandbyMode` through `PollNextEvent`, and `IServerTrackedDeviceProvider::LeaveStandby()` is
called, but **`EnterStandby()` was not called** on our provider (SteamVR 2.x, test mode). So the driver
handles both: the event and `EnterStandby()` set a flag, and `RunFrame` calls `Controller::OnStandby`,
which cancels ARMED / ACTIVE / RECORDING (`ACTIVE -> IDLE (cancel: SteamVR standby)`, replay stops, real
poses re-submitted). Moving the headset (any changed pose) leaves standby. Note: during ACTIVE the
replayed headset pose only follows the real headset's X/Z, so lying still in fake mode can trigger
standby after the user's timeout (default 5 min here, far longer than the 30 s hard timeout).

Integration test `tests/integration/16_edge_cases.ps1` (arm + dashboard close, so it also runs in
Release): `arm` without a snapshot → refused (`no snapshot recorded`); snapshot recorded with the chest
disconnected → the chest passes through at its real pose; both elbows `remove_device`d → the other 8
snapshot devices are replayed, the elbows stay disconnected, an elbow added during ACTIVE is replayed;
`lose_tracking testrig-hmd` + moving the invalid headset → every device stays at the held anchor and
ACTIVE continues, tracking back → the anchor follows; then a test-mode restart with
`power.turnOffScreensTimeout = 0.1` (`steamvr-test.ps1 start -ExtraSettings '<json>'`, TestLib
`Restart-TestMode -ExtraSettings @{ power = @{ ... } }`): ACTIVE with a still headset is cancelled by
standby after ~10 s.

## Space drag / play-space offsets (9.6)

OpenVR Advanced Settings (source: `MoveCenterTabController.cpp`) moves the play space with
`IVRChaperoneSetup::SetWorkingStandingZeroPoseToRawTrackingPose` + `ShowWorkingSetPreview` (yaw-only
universe; it commits `EChaperoneConfigFile_Live` only on some resets). `vrprobe space-drag --dy M
[--dx/--dz] --hold S` does the same (preview only, nothing committed; then
`HideWorkingSetPreview` + `RevertWorkingCopy`). Measured in test mode:

- Preview of the standing zero 0.3 m up in raw space: every app's
  `GetRawZeroPoseToStandingAbsoluteTrackingPose` gets m[1][3] = -0.3 (the overlay saw it ~1.1 s after
  the call, right after a `VREvent_ChaperoneFlushCache`: clients cache the transform until that event
  is processed). `GetLiveSeatedZeroPoseToRawTrackingPose` moves too.
- `ExportLiveToBuffer` (= the saved chaperone) does **not** change with a preview: its universe's
  `standing.translation` stays. After a commit (one-off experiment, `CommitWorkingCopy(Live, true)`,
  restored by `steamvr-test.ps1 stop`) the export had `translation[1] = -0.2` for a standing zero 0.2 m
  up, i.e. `translation` is the raw→standing translation. So the vertical offset of the live play space
  against the saved chaperone is `raw_to_standing m[1][3] - standing.translation[1]` (yaw about Y
  doesn't change it), for the universe `Prop_CurrentUniverseId_Uint64` (`common/chaperone.h`,
  unit-tested). A committed drag can't be detected this way; it is then the saved chaperone.
- `RevertWorkingCopy` in another process while a preview runs returns the previewed standing zero, so
  the working copy can't be used for detection (and vrprobe `chaperone` no longer touches it).
- The preview ends when the previewing process hides it / exits; the chaperone file is unchanged
  (checked with `cmp` after `stop`).

Implementation: the overlay sends `floor` with `play_space_offset` on connect, chaperone events,
before arm/record, and from a ~4 Hz check whenever the transform changed (> 1e-4) or the offset
(re-read every second) changed by > 5 mm; `ipc_cli` sends the offset with its floor too. The driver
re-publishes the replay table with the new floor during ACTIVE (`replay: floor changed during ACTIVE`,
held anchor and raw-space heading kept), and reports `play_space_offset` / `floor_warning` in the
status (above 2 cm; `record` logs it). Overlay: health panel row "Floor: play space offset (space
drag?)" and the Record button's sub-text.

Integration test `tests/integration/17_space_drag.ps1`: overlay started with the test option
`--ignore-chaperone-events` (so only the ~4 Hz check can notice the drag), snapshot recorded, ACTIVE,
`vrprobe space-drag --dy 0.3`: the overlay sends `floor sent (changed)` within ~0.6 s, every replayed
device moves up 0.3 m in raw space and the replayed headset's standing Y stays the recorded height;
status `play_space_offset` -0.3 with the warning; the saved chaperone is unchanged; `record` logs the
warning; when the drag ends the floor, the replay and the warning go back.

## Release zip (13.1)

`scripts/build.ps1 -Config Release -Zip` builds the `zip` target (`cmake/Package.cmake`,
`cmake/MakeZip.cmake`): `build/vrchatrecal-<version>.zip` (version = `project(VERSION)` in the root
`CMakeLists.txt`) containing the `vrchatrecal/` driver folder from the `package` target plus
`README.md`, `docs/INSTALL.md` and `docs/USER_GUIDE.md` (same paths as in the repository, so their links
work). The target fails for any other
configuration ("The zip is made from a Release build only"), so the zip never contains debug
commands: `VRCR_DEBUG_COMMANDS` is only defined for Debug (`common/CMakeLists.txt`), the Release
driver refuses `activate` (`ipc_cli activate` exit 3, checked by `05_ipc_status` in Release) and
the Release overlay rejects `--test-click` in VR mode (exit code 1, usage error; checked by hand).
Note: `build/package/vrchatrecal/` is shared by both configurations and holds whatever was built
last; the zip is assembled right after a Release `package` build.

## Full regression (13.3)

Run on 2026-12-10 with the release package (the same Release binaries as
`build/vrchatrecal-0.1.0.zip`) and with a Debug build:

- Unit tests (`ctest`): pass in Debug and Release.
- `run-integration.ps1 -Config Release`: all pass. `07_replay` (debug-only `activate`) and
  `12_overlay` (debug-only `--test-click`) skip cleanly; Release still covers recording (`06`),
  arm + dashboard + triggers/timer (`09`, `16`, `17`), replay geometry (`16`, `17`, `18`), the
  refused `activate` (`05`), hook coexistence/failures (`13`, `14`) and the driver-started overlay
  with a real dashboard close and trigger end (`18`).
- `run-integration.ps1 -Config Debug`: all pass.

Found in the first Release run: `13_hook_order` scenario A failed its "SteamVR exited gracefully"
check although the quit was graceful. SteamVR moves `vrserver.txt` to `vrserver.previous.txt` when
it has grown large at a SteamVR start, so counting `[vrserver] Graceful exit` lines in
`vrserver.txt` before and after a restart could go down. The test now counts those lines by
timestamp in both files (`Get-GracefulExitCount -Since`).

## Checkpoint A: real hardware (10.1–10.5, 2026-12-10)

Setup: Meta Quest 3 through Virtual Desktop (SteamVR driver `VirtualDesktop`, HMD
`oculus.1PASH5D1P17365`), Quest 3 Touch controllers, 8 SlimeVR trackers (waist, chest,
knees, feet, both elbows), OVR Advanced Settings, Desktop+, OVR Toolkit. Debug build
installed with `vrpathreg adddriver` from `%LOCALAPPDATA%\VRChatRecalibrator\dev\vrchatrecal`
(a copy, so rebuilding doesn't fight over a DLL that vrserver has loaded).
`activateMultipleDrivers` was already true.

- **Load order / HMD selection (10.1):** `VirtualDesktop` still loads before
  vrchatrecal despite our `loadPriority` 10000. vrchatrecal loads before `slimevr`.
  SteamVR keeps using the Quest as the HMD ("Using existing HMD
  oculus.1PASH5D1P17365").
- **Virtual Desktop hooks the same functions:** it hooks
  `IVRServerDriverHost_006::TrackedDevicePoseUpdated` and the four `IVRDriverInput_005`
  functions, and it installs those hooks *after* ours, during device activation. The
  hook-chain check logs this and reports our pose hook as `innermost`. VD runs first and
  ours runs last before vrserver, which is the order replay needs (see 9.2). Recording
  and replay both see poses after VD's processing, so they are consistent.
- **Devices:** HMD at about 120 Hz, controllers at about 120 Hz, SlimeVR trackers at
  about 380 Hz. SlimeVR trackers report role hint `optout`; the snapshot keys on
  serial, so that doesn't matter. VD's hand-tracking devices `HANDL`/`HANDR` exist as
  controllers but are disconnected and invalid while Touch controllers are in use. The
  recording skips them, and status lists them as "not in snapshot".
- **Trigger detection (10.1, 10.5):** available. The Touch controllers create their
  `/input/trigger/value` components after our hooks are in, so the left and right
  mapping is correct (`1PASH5D1P17365_Controller_Left` and `_Right`).
- **Tracking while idle (10.2):** the user noticed no difference.
- **Recording (10.3):** 11 devices, headset height 1.76 m, hands at x = −0.94 / +0.91 m
  (span 1.85 m) and y ≈ 1.63 m, elbows at x ≈ ±0.43 m and y ≈ 1.57 m, feet at y ≈ 0.01–0.02 m.
- **Replay seated (10.4):** heading from forward (1.2°), anchored under the real head
  (raw y 1.07 m). The user confirmed in the mirror: standing T-pose at full height under
  the head, and real tracking back after the 20 s timer.
- **Space drag (10.4):** the user dragged the play space up by 1.83 m in OVR Advanced
  Settings. The driver followed the floor within about 0.1 s steps while the drag was
  in progress. Status and the overlay warned "+1.83 m vertically from the saved
  chaperone". The replayed T-pose stood on the dragged floor at the recorded height, as
  the user confirmed.
- **Trigger end (10.5):** both triggers were released at activation. Fake mode ended
  1.1 s after the first full pull. In between, the left trigger dipped to 0.78 during
  the 300 ms confirm, below the 0.80 threshold, which restarted the confirm once. It
  works, but a firm, not full, pull on Quest controllers hovers around 0.8. Lowering
  `trigger_threshold` to about 0.7 would be more forgiving. The user chose 0.5 as the new default.
- Nothing failed; the plan needs no changes.

## Final session: real use (14.1–14.6, 2026-12-10)

Same hardware as Checkpoint A. The Release package (`vrchatrecal-0.1.0.zip`) was installed as
`docs/INSTALL.md` describes, in `C:\VRTools\vrchatrecal`, registered with `vrpathreg`. The dev
install was unregistered first. SteamVR was closed and restarted by the user.

- **14.1:** the driver loaded, both hooks were active, config and snapshot were loaded from
  `%APPDATA%\VRChatRecalibrator`, the overlay was started from the install folder, trigger
  detection was available, and all 13 devices were seen. Idle overhead was 119 ns mean per pose
  call at about 3350 calls/s.
- **14.2:** the user recorded with **Record T-pose** using the laser pointer: the overwrite
  confirm, a 5 s countdown that the user set with the **+** button, 11 devices, head 1.76 m. The
  geometry matched the 10.3 recording within a few cm.
- **14.3:** VRChat stays in calibration mode while the SteamVR dashboard is opened and closed.
- **14.4:** from bed, sitting up (headset about 0.96 m above the floor, so the heading came from
  forward), with elbow trackers. The full flow ran four times, plus one Cancel while ARMED. Every
  run went ARMED → ACTIVE on dashboard close, replayed 11 devices, and ended by triggers. The
  avatar afterwards looked right to the user. The first run took 15 s to end, because the user
  presses and releases both triggers at once: three presses shorter than the 300 ms confirm delay
  were dropped. **Changed after the session:** pulling both together is latched, and fake mode
  now ends when both triggers are let go, plus 100 ms (any press length). The default
  `trigger_threshold` was lowered to 0.5 before this session.
- **14.5:** from bed without elbow trackers, in timer mode. SlimeVR reports switched-off elbow
  trackers as `disconnected,invalid` at 0 Hz, so they passed through and only the other 9
  devices were faked. The timer ended ACTIVE after 10 s. The replay log line wrongly listed the
  disconnected elbows as "replayed"; fixed in 8fd4c92 (log text only, behaviour was right).
- **14.6:** the user compared with a normal standing calibration and saw no difference.
- Lying flat on the back (the heading rule that uses the headset's up vector) was not tried in
  real use; it is covered by the testrig `lying_back` / `lying_side` integration tests.

Follow-ups:
- Done 22:17: build with the triggers-up end installed; a quick press (0.13 s down) ended fake mode
  107 ms after both were let go; the user confirmed it worked in VRChat.
- Done: integration suite rerun (Release) after the triggers-up change: 15/16 first, `09_triggers` failing on
  a test artifact (`Set-Triggers` sends left before right, so (0, 1) -> (0.85, 0.5) briefly read (0.85, 1)
  as a press); fixed in the test, `09_triggers` then passed and every other test passed in the full run.
