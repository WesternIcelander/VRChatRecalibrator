# User guide: calibrating full-body tracking from bed

VRChat needs a full-body calibration every session: you stand in a T-pose, match the avatar and
pull both triggers. With vrchatrecal you **record your standing T-pose once**. After that you can
calibrate while lying in bed or sitting: for a few seconds SteamVR reports the recorded standing
T-pose instead of your real pose, VRChat calibrates on it, and real tracking comes back.

Installation: [INSTALL.md](INSTALL.md).

## The dashboard page

Open the SteamVR dashboard (system button on a controller) and pick the **T-Pose Calibrator** tab
in the bottom bar. The page has:

- a banner with the current state (ready, armed, fake T-pose active, recording),
- three buttons: **Fake T-pose**, **Cancel**, **Record T-pose**,
- **Recorded T-pose**: when it was recorded, the head height, and every device with its role and
  serial: ✓ recorded and connected, ✗ recorded but not connected now, "not in snapshot" for a
  connected device that wasn't recorded (it keeps its real pose),
- **Status**: driver connection, pose hook, floor, trigger detection,
- **Settings**: how fake mode ends (both triggers or a timer), timer length, heading.

## 1. Record your T-pose (once, standing)

Do this with tracking set up exactly as for a normal standing VRChat calibration:

1. Put on everything, **including elbow trackers** if you ever use them (devices that are missing
   on a later day are simply left out; devices that weren't recorded can't be faked).
2. Make sure tracking is right while standing: do your usual SlimeVR full reset, and if you use
   OpenVR Space Calibrator, it should be calibrated.
3. If you use OpenVR Advanced Settings: **reset space drag / play space offsets** (Play space →
   Reset). The page warns "play space is offset: reset it first" if the floor is moved.
4. Stand where you have room, open the dashboard page and press **Record T-pose**. (If a T-pose is
   already recorded, the button asks "Overwrite?": press it again within 5 seconds.)
5. Close or ignore the dashboard and get into a T-pose during the 3-second countdown: stand
   straight, arms straight out to the sides at shoulder height, controllers held as you hold them
   in VRChat, look straight ahead. Hold still until the banner says the recording is done (half a
   second of averaging after the countdown).
6. Check **Recorded T-pose**: every device you wear is listed, and the head height is about your
   eye height.

The recording is stored per device serial number in `%APPDATA%\VRChatRecalibrator\snapshot.json`;
the previous one is kept as `snapshot.prev.json`.

## 2. Calibrate from bed (every session)

Lie or sit down with all trackers on. Yaw resets in SlimeVR are fine while lying down; don't do a
full reset lying down (SlimeVR assumes standing for that).

1. **In VRChat**, start the calibration as usual (Calibrate FBT in the quick menu). VRChat now
   waits in calibration mode.
2. **Open the SteamVR dashboard** with the system button, go to the **T-Pose Calibrator** tab and
   press **Fake T-pose**. The banner turns to "ARMED: now close the dashboard". (Arming expires after
   2 minutes if you don't continue.)
3. **Let go of the trigger, then close the dashboard with the system button** (not with the laser
   pointer). The moment it closes, the fake T-pose starts: SteamVR reports your recorded standing
   T-pose, under your real head position. In VRChat your avatar stands in a T-pose.
   While it is active the laser pointers come out of the faked hands, so menus can't be used; you
   don't need them.
4. **Press both triggers and let go** (release them first if you are holding them; a quick press is enough). VRChat takes this as the
   calibration confirm; vrchatrecal sees the same press and, a moment after you let go of both,
   switches back to real tracking.
5. Your view and hands jump back to where they really are. That is expected. Check the avatar:
   arms, elbows, hips and feet should follow you as after a standing calibration.

If something goes wrong, fake mode always ends by itself after 30 seconds (safety stop).

## Timer mode

Under **Settings → Ends by** you can choose **Timer** instead of **Both triggers**. Then fake mode
ends after the time set under **Timer** (5 to 120 seconds, default 10), no matter what the triggers
do. Pull both triggers in VRChat to confirm the calibration **before** the timer runs out; the banner
counts down.

Use timer mode if your controllers' triggers aren't detected (Status shows "Triggers: not
detected: timer is used") or if you prefer it. When trigger detection isn't available, vrchatrecal
uses the timer automatically even in triggers mode.

## Cancel

- **While armed** (before you closed the dashboard): press **Cancel** on the page. Nothing happens
  to tracking.
- **While the fake T-pose is active**, the pointer comes out of the faked hands, so the Cancel
  button is hard to hit. Just wait: it ends by the triggers, the timer, or the 30-second safety
  stop.
- SteamVR going into standby, or quitting, also ends it at once.

## Heading (which way the T-pose faces)

**Auto** (default): the T-pose faces the way the top of your head points while lying (toward the
headboard), or the way you look when sitting upright. **Fixed angle**: always the angle set under
**Angle** (in 15° steps, in SteamVR's room coordinates). The direction doesn't matter to VRChat's
calibration; change it only if the faked pose ends up in an awkward place in your room.

## When to record again

Record a new T-pose (standing, as in step 1) when:

- your body proportions in SlimeVR changed (new measurements, different skeleton settings),
- you use a new or replaced tracker, controller or headset (devices are matched by serial number;
  a new one shows as "not in snapshot"),
- you start using elbow trackers that weren't recorded,
- your floor height in SteamVR changed (new room setup),
- the avatar fits worse after a calibration from bed than after a normal standing calibration.

Recalibrating OpenVR Space Calibrator later is fine, as long as its calibration was correct while
you recorded.

## Good to know

- With elbow trackers, the controllers are faked together with the elbows, so VRChat fits the arms
  correctly. Without elbow trackers on a given day, the recorded elbow entries are just skipped.
- Only devices in the recording are faked. Anything else (e.g. a new tracker) keeps its real pose.
- vrchatrecal runs inside SteamVR, not in VRChat, and only changes the poses SteamVR reports for a
  few seconds; it doesn't touch the game.
- Logs for bug reports: `%APPDATA%\VRChatRecalibrator\driver.log` and `overlay.log`.
