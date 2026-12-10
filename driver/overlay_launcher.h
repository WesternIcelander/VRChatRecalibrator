// Starts the dashboard overlay (vrchatrecal_overlay.exe, next to the driver
// DLL) with SteamVR and stops it with SteamVR (step 12.1).
//
// Start (from the driver's Init): skipped if an overlay is already running
// (its single-instance mutex Local\VRChatRecalibratorOverlay exists) or the
// EXE is missing. Otherwise the EXE is started suspended in its own folder,
// put into a Job Object with JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE and resumed:
// vrserver holds the only job handle, so if vrserver exits without Cleanup
// (crash, killed) Windows closes the handle and kills the overlay - no orphans.
//
// Stop (from Cleanup): the caller has already made the IPC status say
// overlay_should_quit; Stop keeps serving IPC (pump) while it waits up to
// `waitMs` for the overlay to exit, then terminates it and closes the job.
//
// All functions run on the driver's Init/RunFrame/Cleanup thread, log what
// they do and never throw.
#pragma once

#include <functional>

namespace vrcr::overlay_launcher {

// Starts the overlay unless one is running. Returns true if it was started.
bool Start();

// True while the overlay process this driver started is running.
bool Running();

// Waits (calling `pump` about every 20 ms) up to waitMs for our overlay to
// exit, then terminates it. No-op if we didn't start one.
void Stop(const std::function<void()>& pump, unsigned waitMs = 2000);

} // namespace vrcr::overlay_launcher
