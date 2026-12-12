# CLAUDE.md

- Work follows [PLAN.md](PLAN.md). After finishing each step (one `- [ ]` item), tick it off in PLAN.md (`- [x]`) and make a git commit containing that step's changes plus the updated PLAN.md. Commit message: the step number and a short summary, e.g. `2.1: Hook TrackedDevicePoseUpdated`.
- Push every commit to `origin` (GitHub, public) right after making it.
- Steps marked 👤 need the user in VR. Don't do or tick them on your own: stop before the first 👤 step of a phase, tell the user, and wait.
- Integration tests restart SteamVR and temporarily change `steamvr.vrsettings`. Only run them through `scripts/steamvr-test.ps1`, which refuses if SteamVR is already running and always restores the settings.
- Text files are checked out with LF line endings (see `.gitattributes`).
