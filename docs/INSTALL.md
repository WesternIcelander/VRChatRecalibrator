# Installing vrchatrecal

(The full installation guide follows in step 13.2.)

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
