# VRChatRecalibrator: T-Pose Calibrator for SteamVR

Calibrate full-body tracking in VRChat while lying in bed or sitting, without standing up and
holding a T-pose.

You record your standing T-pose once. Later, when VRChat asks for a calibration, you press **Fake
T-pose** on a SteamVR dashboard page and close the dashboard: for a few seconds SteamVR reports the
recorded standing pose for your headset, controllers and body trackers, VRChat calibrates on it,
you pull both triggers, and real tracking comes back. Because the recording holds your real
standing pose (height, arm span, elbow positions), the calibration matches a normal standing one.

It is a SteamVR driver (`vrchatrecal`) with a dashboard page, installed as one folder. It works with
any tracking SteamVR supports and was made for SlimeVR (with or without elbow trackers). Nothing
is changed in VRChat, SlimeVR or other software.

## Documentation

- [docs/INSTALL.md](docs/INSTALL.md): install, uninstall, files and logs, OpenVR Space Calibrator
  and OpenVR Advanced Settings notes, building from source
- [docs/USER_GUIDE.md](docs/USER_GUIDE.md): recording the T-pose, calibrating from bed, timer
  mode, when to record again
- [docs/TESTING.md](docs/TESTING.md): how it works inside and how it is tested (for developers)
- [PLAN.md](PLAN.md), [handoff.md](handoff.md): design and implementation plan

## How it works (short)

- The driver hooks SteamVR's `IVRServerDriverHost::TrackedDevicePoseUpdated` inside vrserver, so it
  sees every driver's pose updates. While idle it only passes them through (about 0.1 µs per
  update).
- **Record:** after a countdown it averages every device's pose for half a second and stores it
  relative to the headset, without the headset's turn angle, plus the head height above the floor,
  keyed by device serial (`%APPDATA%\VRChatRecalibrator\snapshot.json`).
- **Replay:** while active it replaces the poses of the recorded devices with the recording,
  placed under your real head position at the recorded height above the floor. Devices not in the
  recording keep their real pose.
- **End:** both triggers pulled (read-only look at the controllers' trigger input), or a timer,
  and always a 30-second safety stop.

## Known limitations

- Windows and SteamVR only.
- It relies on SteamVR-internal functions (the same approach as OpenVR Space Calibrator). A SteamVR
  update can break it; it then reports "Pose hook unavailable" and leaves tracking alone.
- While the fake T-pose is active the laser pointers come from the faked hands, so menus can't be
  used; that's why it is armed in the dashboard and starts when the dashboard closes.
- Trigger detection needs vrchatrecal to load before the controller drivers (its `loadPriority`
  10000 does that). If it can't see the triggers, fake mode ends by its timer instead.
- With OpenVR Space Calibrator, vrchatrecal must load first (it does by default); see INSTALL.md.
- Record with the play space where room setup put it (reset OpenVR Advanced Settings space drag
  first).
- A recording is only valid for the devices (serial numbers) and body proportions it was made
  with; record again when they change.
- Status: tested automatically with a simulated SteamVR headset, controllers and trackers; testing
  with real hardware and VRChat is still to be done.
