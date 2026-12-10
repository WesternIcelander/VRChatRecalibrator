# PLAN: Fake T-pose for VRChat FBT calibration

Source spec: [handoff.md](handoff.md). This plan turns it into ordered, checkable steps.

## Decisions

| Topic | Choice | Why |
|---|---|---|
| Language / build | C++20, CMake, MSVC (VS 2022, x64) | OpenVR driver must be a native DLL; one toolchain for driver and overlay. CMake, VS 2022 and SteamVR are already installed on this machine. |
| Dependencies | `FetchContent`: OpenVR SDK (headers + `openvr_api.lib`), MinHook, nlohmann/json, Dear ImGui | All small, permissive, used by OpenVR Space Calibrator or similar tools. |
| Hooking | MinHook on the vtable entries of the host objects returned by `GetGenericInterface` | Same approach as OpenVR Space Calibrator's `InterfaceHookInjector`. |
| Overlay UI | Dear ImGui rendered offscreen into a D3D11 texture, submitted with `SetOverlayTexture` | No window needed, easy buttons/text, ships as one `.exe`. |
| IPC | Named pipe `\\.\pipe\VRChatRecalibrator`, line-delimited JSON messages | Local only, no firewall prompts, trivial in both processes. |
| Snapshot / config storage | `%APPDATA%\VRChatRecalibrator\snapshot.json`, `snapshot.prev.json`, `config.json` | User-writable regardless of where the driver is installed. |
| Floor reference | An OpenVR app (overlay, or the CLI during development) sends the raw-to-standing transform (`IVRSystem::GetRawZeroPoseToStandingAbsoluteTrackingPose`) to the driver | Driver poses are in raw tracking space; only an app can read the chaperone's standing zero, which is needed for "height above floor". |
| Testing without a person | A test-only SteamVR driver (`testrig`) with a virtual headset, controllers and body trackers whose poses and buttons are scripted, plus a probe app that reads what apps see | Lets almost every step be verified automatically, so the user is only needed in two grouped sessions (👤). |

Working names: driver `vrchatrecal`, DLL `driver_vrchatrecal.dll`, overlay `vrchatrecal_overlay.exe`.

Steps marked **👤** need the user (wearing the gear, standing or lying). Everything else is verified automatically.

## Target layout

```
VRChatRecalibrator/
  CMakeLists.txt
  cmake/                       # dependency fetch helpers
  common/                      # shared by driver, overlay and tools
    ipc_protocol.h             # message names + JSON schema
    pose_math.h/.cpp           # quaternion/vector helpers, heading, frame transforms
    snapshot.h/.cpp            # snapshot load/save (JSON)
    config.h/.cpp              # config load/save
  driver/
    driver_main.cpp            # HmdDriverFactory, IServerTrackedDeviceProvider
    hooks.h/.cpp               # MinHook install/remove, interface lookup
    pose_state.h/.cpp          # latest real pose per device, serial map
    state_machine.h/.cpp       # IDLE / ARMED / ACTIVE / RECORDING + timers
    recorder.h/.cpp            # countdown + averaging window
    replay.h/.cpp              # pose substitution
    trigger_watch.h/.cpp       # read-only input hooks, trigger detection
    ipc_server.h/.cpp          # named pipe server thread
    overlay_launcher.h/.cpp    # start/stop overlay process
    log.h/.cpp                 # VRDriverLog wrapper + file log
  overlay/
    main.cpp                   # VR_Init(VRApplication_Overlay), event loop
    renderer_d3d11.*           # offscreen ImGui -> texture
    ui.cpp                     # the dashboard page
    ipc_client.*
    resources/thumbnail.png
  testrig/                     # TEST ONLY, never shipped
    driver_testrig.cpp         # virtual HMD, 2 controllers, body trackers, scripted via pipe
    presets/*.json             # standing_tpose, seated, lying_back, lying_side, ...
  tools/
    ipc_cli/                   # talks to the driver pipe (status, record, arm, ...)
    vrprobe/                   # OpenVR app: device list, poses as apps see them, overlay image dump
  tests/
    unit/                      # ctest unit tests (math, snapshot, config)
    integration/*.ps1          # SteamVR + testrig scenario tests
  scripts/
    steamvr-test.ps1           # start/stop SteamVR in test mode (settings backup/restore)
    run-integration.ps1        # runs tests/integration/*.ps1
  package/
    driver.vrdrivermanifest
    resources/settings/default.vrsettings
  docs/
    INSTALL.md
    USER_GUIDE.md
    TESTING.md
```

Built package (output of the `package` CMake target):

```
build/package/vrchatrecal/
  driver.vrdrivermanifest
  bin/win64/driver_vrchatrecal.dll
  bin/win64/vrchatrecal_overlay.exe
  bin/win64/openvr_api.dll
  resources/thumbnail.png
  resources/settings/default.vrsettings
```

## State machine (driver)

```
IDLE --arm--> ARMED --dashboard closed--> ACTIVE --both triggers (after release) + delay--> IDLE
                |                           |--timer elapsed (timer mode)----------------> IDLE
                |                           |--hard timeout (30 s)-----------------------> IDLE
                |--cancel-----------------> IDLE   ACTIVE --cancel--> IDLE
IDLE --record--> RECORDING (countdown, then 0.5 s averaging) --> IDLE (snapshot saved)
```

`arm` is refused without a snapshot. `record` is refused unless state is IDLE. ARMED also times out (e.g. 120 s) so a forgotten arm doesn't fire later.

## Pose math (reference for steps below)

- Each submitted `DriverPose_t` is converted to a world (raw tracking space) pose: `world = worldFromDriver * (pos, q) * driverFromHead`. Recording uses this world pose.
- Headset heading ψ: take the headset's up vector `u` and forward vector `f` in world space. If `|u_xz| > |f_xz|` (head tilted back beyond ~45°, i.e. lying), use `atan2` of the horizontal projection of `u`; otherwise use `f`. Recording always happens standing, so it uses `f`.
- Snapshot frame `S`: origin at headset X/Z on the floor (Y from the standing-zero transform), rotated by −ψ around Y. Every device stored as pose in `S`. Headset height = headset Y above floor.
- Replay: anchor frame `A` = real headset X/Z, floor Y, heading ψ_replay (auto from the formula above, or fixed angle from config). Replayed world pose = `A * snapshotPose`. Submitted as world pose with identity `worldFromDriver`/`driverFromHead`, zero velocities/acceleration, `poseIsValid=true`, `deviceIsConnected=true`, `result=TrackingResult_Running_OK`.

## Test mode

- `scripts/steamvr-test.ps1 start` refuses to run if SteamVR is already running and wasn't started by the script (the user may be in VR). Otherwise it backs up `steamvr.vrsettings`, sets `forcedDriver: "testrig"`, `activateMultipleDrivers: true`, registers `testrig` and `vrchatrecal` with `vrpathreg`, and starts SteamVR. `stop` closes the SteamVR it started, unregisters `testrig` and `vrchatrecal` (`vrpathreg removedriver`) and always restores the settings backup, even after a failed test, so a normal SteamVR start never loads the test drivers. The script also checks the registrations and settings at `start`, so it can clean up after an interrupted run.
- `testrig` adds `testrig-hmd`, `testrig-left`, `testrig-right` (controllers with `/input/trigger/value`, `/input/trigger/click`, `/input/system/click`) and body trackers `testrig-hip`, `-chest`, `-left_foot`, `-right_foot`, `-left_knee`, `-right_knee`, `-left_elbow`, `-right_elbow`. Its pipe `\\.\pipe\VRChatRecalibratorTestRig` accepts `preset <name>`, `set_pose`, `set_input`, `remove_device`, `add_device`, `lose_tracking`, and an option to delay device creation (for load-order tests).
- `vrprobe` prints JSON: the device list and each device's pose in standing space as an app sees it (`GetDeviceToAbsoluteTrackingPose`). It can also open the dashboard on an overlay (`ShowDashboard`) and save an overlay's image to PNG (`GetOverlayImageData`).

---

## Implementation steps

### Phase 0 — Project skeleton

- [x] **0.1** Add `.gitignore` (`build/`, `.vs/`) and make the first commit of the existing repo (`handoff.md`, `PLAN.md`, `CLAUDE.md`, `.gitattributes`).
- [x] **0.2** Build at below-normal process priority with limited parallelism (helper `scripts/build.ps1`), so building doesn't make VR stutter. Root `CMakeLists.txt` (x64, C++20, `/W4`, static MSVC runtime for the DLLs), `FetchContent` for OpenVR, MinHook, nlohmann/json, ImGui; empty targets for driver, overlay, testrig, tools and unit tests; `package/driver.vrdrivermanifest` (`"name": "vrchatrecal"`, `"alwaysActivate": true`, `"resourceOnly": false`, `"hmd_presence": []`) and a `package` target that assembles `build/package/vrchatrecal/`. Verify: configures, builds, package folder matches the layout.

### Phase 1 — Minimal driver that loads and logs

- [x] **1.1** `HmdDriverFactory` returning an `IServerTrackedDeviceProvider` (no devices) and `log.*` (wraps `VRDriverLog()`, also writes `%APPDATA%\VRChatRecalibrator\driver.log` with timestamps, rotated at ~1 MB).

### Phase 2 — Test tooling

- [x] **2.1** `testrig` driver: virtual HMD, controllers and body trackers as described under "Test mode", scripted over its pipe, with the presets `standing_tpose`, `seated`, `lying_back`, `lying_side` (known exact poses, so tests can compare against numbers).
- [x] **2.2** `vrprobe` tool: device list and poses as JSON (`VRApplication_Background`).
- [x] **2.3** `scripts/steamvr-test.ps1` (start/stop with settings backup/restore, refusal if SteamVR is in use) and `scripts/run-integration.ps1`. First integration test: SteamVR starts in test mode, `vrprobe` lists every testrig device at the preset poses, `driver.log` shows `vrchatrecal` loaded, `steamvr.vrsettings` is identical to the backup after `stop` and neither driver is still registered in `openvrpaths.vrpath`.

### Phase 3 — Pose hook (pass-through only)

- [x] **3.1** `hooks.*`: get `IVRServerDriverHost` via `GetGenericInterface` (`IVRServerDriverHost_Version`, log every version string tried), hook `TrackedDevicePoseUpdated` with MinHook; unhook in `Cleanup` (`MH_DisableHook`, `MH_RemoveHook`, `MH_Uninitialize`) with an atomic "enabled" flag checked first in the detour. On any failure: log and continue with features disabled, never crash.
- [x] **3.2** `pose_state.*`: in the detour, store the latest `DriverPose_t` + timestamp per device index (cheap: lock-free or a short mutex), then call the original unchanged.
- [x] **3.3** Serial map: read `Prop_SerialNumber_String`, `Prop_DeviceClass_Int32`, `Prop_ControllerRoleHint_Int32`, `Prop_ModelNumber_String` on first pose from an index and refresh when an index is re-activated; log the device list every 5 s. Integration test: all testrig serials appear; `vrprobe` poses with `vrchatrecal` loaded equal the poses without it (pass-through is exact).

### Phase 4 — Math, snapshot and config (unit-tested)

- [x] **4.1** `pose_math.*` + unit tests: quaternion ops, pose compose/inverse, `DriverPose_t` → world pose, quaternion averaging (sign-aligned), heading from the up/forward rule, snapshot frame `S`, anchor frame `A` and replayed pose `A * snapshotPose`. Tests: round trips, heading for upright / lying on back / lying on side, averaging with flipped quaternion signs, record-then-replay at a different position/heading gives the expected world poses.
- [x] **4.2** `snapshot.*` and `config.*` + unit tests. Snapshot: `version`, `recorded_at`, `headset_height`, `heading_source`, `devices[] { serial, device_class, role, model, position[3], rotation[4] }`; atomic write (temp + rename), previous file kept as `snapshot.prev.json`. Config: `auto_end` (`triggers`/`timer`), `timer_seconds` (10), `hard_timeout_seconds` (30), `arm_timeout_seconds` (120), `heading_mode` (`auto`/`fixed`), `fixed_heading_deg`, `trigger_threshold` (0.8), `trigger_confirm_delay_ms` (300), `record_countdown_seconds` (3), `record_window_ms` (500). Tests: round trips, defaults on missing/corrupt files.

### Phase 5 — IPC

- [x] **5.1** `common/ipc_protocol.h`: requests `status`, `arm`, `cancel`, `record`, `set_config`, `dashboard {open}`, `floor {raw_to_standing[12]}`, plus debug-build-only `activate`; responses `{ok, error?, status}`. Status: state, countdown/remaining seconds, snapshot summary, config, hook health, trigger-detection health, connected devices covered / not covered by the snapshot.
- [x] **5.2** `driver/ipc_server.*`: background thread, overlapped named pipe, one client at a time, reconnects, stops cleanly in `Cleanup`. Commands are queued and applied on the `RunFrame` thread.
- [x] **5.3** `ipc_client` (shared by overlay and CLI) with connect retry and timeouts, and `tools/ipc_cli`, which also reads the floor transform via `VR_Init(VRApplication_Background)` and sends `floor` before `record`/`arm`/`activate`. Integration test: `ipc_cli status` answers in test mode.

### Phase 6 — State machine and recording

- [x] **6.1** `state_machine.*`: IDLE / ARMED / ACTIVE / RECORDING with all timers and refusals from the state machine section, driven from `RunFrame`, every transition logged. Unit tests with a fake clock.
- [x] **6.2** `recorder.*`: countdown, collect world poses of all connected valid devices for `record_window_ms`, average, build frame `S`, compute `headset_height`, save snapshot. Refuse without HMD or without a floor transform; skip devices with too few samples and log them.
- [x] **6.3** Integration test: testrig `standing_tpose` → `ipc_cli record` → `snapshot.json` matches the preset's known geometry within tolerance, every testrig serial present, previous snapshot kept as `.prev`.

### Phase 7 — Replay

- [x] **7.1** `replay.*`: in the detour while ACTIVE, replace poses of snapshot devices with `A * snapshotPose` (anchor from the latest real HMD X/Z, heading latched at activation), filled as described in the pose math section; other devices pass through; real poses still stored in `pose_state`.
- [x] **7.2** While ACTIVE, re-submit the last replayed pose of each snapshot device every frame from `RunFrame` (covers drivers that only send on change); when leaving ACTIVE, re-submit the latest real pose once per replayed device.
- [x] **7.3** Integration tests (debug `activate`): with presets `lying_back`, `lying_side`, `seated`, `vrprobe` shows the recorded T-pose at standing height under the real HMD X/Z; heading stays fixed while the testrig HMD rotates; hard timeout returns real poses after 30 s; `cancel` returns real poses at once.

### Phase 8 — Trigger detection (read-only)

- [x] **8.1** Hook `IVRDriverInput::CreateScalarComponent`/`CreateBooleanComponent` (map handle → container + path for `/input/trigger/value` and `/input/trigger/click`, container → device index → hand role) and `UpdateScalarComponent`/`UpdateBooleanComponent` (record latest trigger value per hand). Arguments and return values always pass through untouched.
- [x] **8.2** Load order: if trigger components were created before the hooks were installed, report "trigger detection unavailable" in status so timer mode is used. Integration test both orders with the testrig's delayed device creation; investigate whether `vrchatrecal` can load before controller drivers and document the result.
- [x] **8.3** End logic in ACTIVE: both triggers released (< 0.2) → both above `trigger_threshold` → wait `trigger_confirm_delay_ms` → IDLE; timer mode ignores triggers; hard timeout always applies.
- [x] **8.4** Integration tests with testrig trigger input: left/right mapping correct; held triggers at activation don't end fake mode until released and pulled again; one trigger alone doesn't end it; timer mode ends after `timer_seconds`.

### Phase 9 — Robustness and coexistence

- [x] **9.1** Space Calibrator: detect whether its hook is present on `TrackedDevicePoseUpdated` (installed driver + patched function prologue) and log which detour runs outermost. Record the finding in `docs/TESTING.md`.
- [x] **9.2** Based on 9.1: make our hook the outermost (re-hook after SC's hook is detected) or, if not reliable, document that the snapshot must be recorded with the same SC calibration active. Write the result into `docs/INSTALL.md`. **Result:** the order needed is the opposite of "outermost": our hook must run *last* (installed first), so it records calibrated poses and its replayed poses reach SteamVR unchanged; re-hooking under an earlier hook is not possible safely. Done by `loadPriority` 10000 (SC ships 9999), re-submission through our trampoline, a safe Cleanup that never removes a hook chained over, and a status warning otherwise (see `docs/TESTING.md`, `docs/INSTALL.md`).
- [x] **9.3** Failure handling: every detour body inside `try/catch(...)` falling through to the original; no allocations in the detour when idle. Integration test: simulated hook failures (wrong version string, forced `MH_CreateHook` failure via a debug setting) leave vrserver running and status reports "hooks unavailable".
- [x] **9.4** Measure pass-through overhead over 10 s idle (target well under 1 µs per call) and log it.
- [x] **9.5** Edge-case integration tests: elbow trackers removed (others still replayed), extra device not in snapshot (passes through), HMD loses tracking during ACTIVE (last anchor held), `arm` without snapshot (refused), SteamVR standby during ACTIVE (cancels).
- [x] **9.6** Space drag (OpenVR Advanced Settings moves the play space through the chaperone: `IVRChaperoneSetup` working copy + preview, so raw→standing changes at runtime): the overlay checks `GetRawZeroPoseToStandingAbsoluteTrackingPose` at ~4 Hz and resends `floor` when it changed (besides the chaperone events); the driver applies a new floor during ACTIVE at once (height follows, heading latched); recording warns in the overlay and status when the live standing zero is vertically offset from the saved chaperone ("play space is offset (space drag?): reset it before recording"); `vrprobe space-drag` (uncommitted preview like ASettings) and integration test `17_space_drag`.

### Phase 10 — 👤 Checkpoint A: real hardware (~15 min, all steps in one sitting)

Purpose: catch real-hardware surprises (SlimeVR update pattern, real controller trigger components, Space Calibrator) before building the overlay. Uses `ipc_cli` from the desktop; no overlay yet.

- [ ] **10.1** Claude: install the current build with `vrpathreg`, check `activateMultipleDrivers`, start SteamVR in normal mode; check from the logs that all real devices (HMD, controllers, SlimeVR trackers) are seen and that trigger detection is available for the real controllers. Also check that vrchatrecal (`loadPriority` 10000, step 9.2) is loaded first in `vrserver.txt` without affecting HMD selection, and `hooks: pose hook order` in `driver.log`.
- [ ] **10.2** 👤 Wear everything incl. elbow trackers; confirm tracking feels unchanged while idle.
- [ ] **10.3** 👤 Stand in a T-pose; Claude runs `ipc_cli record` (countdown) and checks `snapshot.json` (all serials, sane height and arm span).
- [ ] **10.4** 👤 Sit or lie down; Claude runs `ipc_cli activate` (debug build, timer mode 20 s); confirm in the SteamVR mirror / VRChat mirror that the T-pose appears at standing height under the head and real tracking returns. Then once more after a vertical space drag in OpenVR Advanced Settings (step 9.6): the T-pose must stand on the dragged floor (at the recorded height above it), and the overlay / `ipc_cli status` must warn that the play space is offset.
- [ ] **10.5** 👤 Same as 10.4 with trigger mode: release, then pull both triggers; confirm it ends and the log shows the correct left/right values.
- [ ] **10.6** Claude: write findings to `docs/TESTING.md`; adjust the plan if anything failed.

### Phase 11 — Dashboard overlay

- [x] **11.1** `overlay/main.cpp`: `VR_Init(VRApplication_Overlay)` with retry for up to ~30 s if vrserver isn't ready, `CreateDashboardOverlay("vrchatrecal.dashboard", "T-Pose Calibrator", ...)`, thumbnail, mouse input method and scale, single-instance mutex `Local\VRChatRecalibratorOverlay`, exit on `VREvent_Quit`.
- [x] **11.2** `renderer_d3d11.*` part 1: D3D11 device on the adapter from `GetDXGIOutputInfo`, render a static test image into a texture, `SetOverlayTexture`. Integration test: `vrprobe` opens the dashboard on the overlay and saves its image; image matches.
- [x] **11.3** `renderer_d3d11.*` part 2: ImGui rendered into the texture (only while visible, low rate otherwise), mouse events from `VREvent_MouseMove`/`MouseButtonDown`/`MouseButtonUp` fed to ImGui. Add a debug-build `--test-click x,y` input path so UI clicks can be tested without a laser pointer.
- [x] **11.4** `ui.cpp`: **Fake T-pose** (arm), **Cancel**, **Record T-pose** (countdown shown); status panel (snapshot time, devices with role/serial and connected ✓/✗, state, remaining time, heading mode, hook/trigger health, driver connected); settings (auto-end mode, timer seconds, heading mode + fixed angle) sent via `set_config`.
- [x] **11.5** Dashboard events → driver (`dashboard {open}`; ARMED → ACTIVE only on close), status polling at ~4 Hz, floor transform sent on start, on chaperone change events and before `record`/`arm`.
- [x] **11.6** Integration tests: overlay image dumps of idle / armed / active / no-snapshot states (Claude reviews the PNGs); test-click on **Fake T-pose** → ARMED; closing the dashboard (testrig system button) → ACTIVE; settings persist across overlay restarts.

### Phase 12 — Overlay lifecycle

- [x] **12.1** `overlay_launcher.*`: in `Init`, locate the driver folder (`GetModuleFileName`), skip if the overlay mutex exists, else `CreateProcess` the EXE in its own folder inside a Job Object with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`. In `Cleanup`, send quit over IPC, wait ~2 s, then terminate.
- [x] **12.2** Integration test: overlay starts with SteamVR and exits with it; 3 SteamVR restarts leave no orphan `vrchatrecal_overlay.exe`; a manually started second copy exits at once.

### Phase 13 — Packaging and docs

- [ ] **13.1** `zip` target producing `vrchatrecal-<version>.zip` from the package folder (release build, no debug commands).
- [ ] **13.2** `docs/INSTALL.md` (build, install via `vrpathreg adddriver` or copy into `SteamVR/drivers/`, `activateMultipleDrivers`, uninstall, Space Calibrator note, log/snapshot locations), `docs/USER_GUIDE.md` (record once standing; calibration flow from bed; timer mode; when to re-record), root `README.md` (description, links, known limitations).
- [ ] **13.3** Full regression: unit tests + all integration tests pass on the release package.

### Phase 14 — 👤 Final session: real use (~45 min, all steps in one sitting)

Follows `docs/USER_GUIDE.md`, so the guide gets tested too.

- [ ] **14.1** Claude: replace the dev install with the release package per `docs/INSTALL.md`, start SteamVR, check the logs and that the overlay is running.
- [ ] **14.2** 👤 Standing, elbow trackers on: record via the dashboard's **Record T-pose** button (real laser pointer).
- [ ] **14.3** 👤 In VRChat: press Calibrate, open and close the SteamVR dashboard; confirm VRChat stays in calibration mode.
- [ ] **14.4** 👤 From bed, with elbow trackers: full flow (Calibrate → dashboard → **Fake T-pose** → close with system button → release, pull both triggers); check the avatar afterwards (arms, elbows, hips, feet while moving).
- [ ] **14.5** 👤 From bed, without elbow trackers, in timer mode; also **Cancel** while ARMED.
- [ ] **14.6** 👤 Compare with a normal standing calibration.
- [ ] **14.7** Claude: write the results in `docs/TESTING.md`, file follow-ups for anything that failed.
