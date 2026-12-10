# Handoff: Fake T-pose for VRChat FBT calibration (SteamVR driver + dashboard overlay)

## Goal

Calibrate full-body tracking in VRChat while lying in bed (or seated), without standing up or holding out both arms. During calibration, SteamVR should report a recorded standing T-pose for the headset, both controllers, and all body trackers. Once calibration is confirmed, real tracking resumes.

Deliver this as **one installable SteamVR driver package**. No modifications to SlimeVR or any other tracking software.

## Context

- Body tracking is SlimeVR. Its SteamVR driver submits computed bone poses (not raw IMU data), so a standing T-pose produces the same tracker output from session to session as long as body proportions don't change.
- Elbow trackers are used sometimes, not always.
- VRChat has no saved calibration. Every session needs a calibration: enter calibration mode from the quick menu, match the avatar, pull both triggers to confirm.
- VRChat stores per-tracker offsets relative to avatar bones. If the poses it sees during calibration match a real standing T-pose, the stored offsets stay valid after real tracking resumes. The view and hands snapping back to their real positions afterwards is expected and harmless.
- With elbow trackers, VRChat fits the arm between shoulder and hand (controller). So the controller poses must be faked together with the elbows, or the arm offsets come out wrong.

## Approach: record once, replay later

1. **Record (standing once):** the user stands in a real T-pose with tracking set up normally, elbow trackers on. The driver captures the pose of every tracked device relative to the headset, with the headset's yaw removed so the snapshot is heading-independent. It saves the snapshot to disk keyed by **device serial number**.
2. **Replay (in bed):** in fake mode, the driver places the snapshot at the real headset's horizontal (X/Z) position and a chosen heading. Every device whose serial is in the snapshot gets its recorded pose instead of its real one. Devices not in the snapshot pass through unchanged. If elbow trackers are absent on a given day, their serials just don't match.

The snapshot holds the correct standing height, consistent hand-to-elbow geometry, and elbow rotations. Nothing has to be computed from body proportions.

## Components

### 1. SteamVR driver (runs inside vrserver)

- Hook `vr::IVRServerDriverHost::TrackedDevicePoseUpdated` so every driver's pose submissions pass through it: the headset driver, controller driver, and SlimeVR's driver. OpenVR Space Calibrator does this with MinHook (`InterfaceHookInjector`) and is a good reference for which interface/version to hook and how to get the host pointer.
- **Recording:** keep the latest real pose of each device. On a record command, after a countdown, average poses over a short window (e.g. 0.5 s) to reduce jitter. Store each device's pose relative to the headset (position and rotation in a yaw-normalized headset frame), plus the headset's absolute standing height above the floor. Map device index to serial via the property container (`Prop_SerialNumber_String`).
- **Replay:** while fake mode is active, replace the poses of matching devices. Anchor = real headset X/Z plus chosen heading. Set the headset to the recorded standing height with level pitch/roll. Zero the velocities and keep `poseIsValid` / `deviceIsConnected` / `result` sane.
- **Heading when lying down:** the headset's forward vector points at the ceiling when lying on the back, so its yaw is meaningless. Use the horizontal projection of the headset's **up** vector (top of the head, toward the headboard), falling back to forward when the head is upright. Make it configurable (auto / fixed). Any heading works as long as every replayed device uses the same one.
- **Trigger detection (optional, for auto-end):** hook `vr::IVRDriverInput::UpdateScalarComponent` (and/or `UpdateBooleanComponent`) **read-only** to see the trigger values of the two controllers. When both triggers pass a threshold, wait a short delay so VRChat registers the confirm, then end fake mode. Only read input, never change it. Fallback if this hook is too fragile: fake mode lasts N seconds (configurable), then ends.
- **Safety:** add a hard timeout (e.g. 30 s) so fake mode can never stay on indefinitely. The overlay also needs a way to cancel, but see the pointer problem under "Flow".
- Launch the overlay process from the driver's `Init` (from the driver's own folder) and shut it down cleanly on `Cleanup`. Don't launch a second copy if one is already running.
- Driver must coexist with other drivers: document that `activateMultipleDrivers` must be `true` in steamvr.vrsettings.

### 2. Dashboard overlay (separate process, shipped inside the driver folder)

- Runs as a `VRApplication_Overlay` and creates a **dashboard overlay** with a thumbnail, so it gets its own tab in the SteamVR dashboard.
- Laser pointer input arrives as mouse events via `PollNextOverlayEvent`.
- UI:
  - **Fake T-pose**: arms fake mode (see Flow).
  - **Record T-pose**: starts a 3–5 s countdown, then the driver records.
  - **Status**: whether a snapshot exists, when it was recorded, which devices it includes (show role or serial, so it's obvious whether elbow trackers are covered), current state (idle / armed / active), and the heading mode.
  - Settings: auto-end mode (triggers / timer), timer length, heading mode.
- Talks to the driver over a local IPC channel (named pipe or localhost socket). Keep the protocol small: `arm`, `cancel`, `record`, `status`, `set_config`.
- Choose whatever language/toolkit fits best for an OpenVR overlay and for packaging it next to the driver.

## Flow (the pointer problem)

While fake mode is active, the controllers are faked, so the laser pointers point from the T-pose hands. VRChat's menu and the dashboard can't be operated by pointer during that time. So the button **arms** fake mode instead of starting it right away:

1. User presses **Calibrate** in VRChat's quick menu (real controllers, pointer works). VRChat waits in calibration mode.
2. User opens the SteamVR dashboard and presses **Fake T-pose** → state = armed.
3. User closes the dashboard with the system button (a button, not the pointer). The overlay receives `VREvent_DashboardDeactivated` → tells the driver → fake mode becomes **active**.
4. User pulls both triggers → VRChat confirms calibration → driver detects both triggers (or the timer runs out) → fake mode ends, real tracking resumes.

Pressing a button in the dashboard uses a trigger, so make sure arming can't be confused with the confirming trigger pull. Fake mode only becomes active after the dashboard closes, and trigger detection should only start once fake mode is active, ideally after the triggers have been released once.

## Snapshot file

- Store in a user-writable location (e.g. alongside the driver's settings or in the user's app data), as JSON or similar.
- Contents: version, timestamp, standing headset height, and a list of `{serial, role/description if available, position, rotation}` in the yaw-normalized headset frame.
- Re-recording overwrites (optionally keep the previous one as a backup).

## Known caveats / things to verify

- **Space Calibrator coexistence:** if OpenVR Space Calibrator is installed, it hooks the same function, and the hooks chain. If this driver's hook runs before Space Calibrator's, the calibration offset is applied on top of the replayed poses. Determine the hook order and either ensure this hook runs last or document that the snapshot must be recorded with the same Space Calibrator calibration active.
- **Hook fragility:** internal hooks can break with SteamVR updates. Use the interface version strings the host actually exposes, fail gracefully (log + disable the feature) if hooking fails, and never crash vrserver.
- **Unverified:** that VRChat's calibration accepts the replayed poses exactly as if they were real. That's the expectation, since it only sees device poses, but it needs testing. Also verify behaviour when VRChat's calibration mode stays open while the SteamVR dashboard is open and closed.
- **Unverified:** the best way to detect the right/left controller trigger in the input hook (component handles have to be mapped to paths like `/input/trigger/value` when the controller driver creates them, which may need hooking `CreateScalarComponent` too).
- The hook runs in vrserver, not in VRChat, so it doesn't touch VRChat's anti-cheat. Don't inject anything into the game.
- SlimeVR's own full reset still assumes standing; that's outside this project. Yaw resets while lying down are fine.

## Testing plan

1. Driver loads alongside the headset driver and SlimeVR with `activateMultipleDrivers`; poses pass through unchanged while idle (no added latency/jitter).
2. Record a snapshot while standing; check the file contents and serials.
3. Activate fake mode while seated/lying and check in SteamVR (and a mirror in VRChat) that every device shows the standing T-pose at the right height, anchored under the real head position, with a stable heading.
4. Arm → close dashboard → active → triggers → back to real tracking; also test the timer mode and the hard timeout.
5. Full VRChat calibration from bed, with and without elbow trackers; compare the resulting avatar behaviour with a normal standing calibration.
6. Overlay starts with SteamVR and stops with it; restarting SteamVR doesn't leave orphan processes.

## Deliverables

- Driver source + build instructions, producing a SteamVR driver folder (with `driver.vrdrivermanifest`, binaries, the overlay app and its resources).
- Install instructions (register with `vrpathreg adddriver` or copy into SteamVR's `drivers` folder; enable `activateMultipleDrivers`).
- Short user guide: record once standing, calibration flow from bed.
