# Windows x64 build

Use Visual Studio 2022 with Desktop development with C++, MSVC v143, Windows SDK, CMake 3.24+, Git, and PowerShell. Node.js 24+ is needed for the full offline broker tests.

- From a fresh checkout run pwsh -File .\tools\restore.ps1 to reconstruct pinned dependencies. Review the recipe and provenance before using a locally rebuilt libdatachannel SHA-256 as -DSHER_RTC_SHA. Do not overwrite an existing kit.
- See [Visual Studio](VISUAL_STUDIO.md) for the checked-in solution and full CMake solution.
- All product requests use the configured HTTPS v5 broker for authenticated session rendezvous, even on a LAN. Without a valid broker the app cannot establish connections. The app neither changes the router configuration nor transfers media through this broker.
- Audio uses native WASAPI endpoint loopback. Host permission is scoped to the active grant and off by default; no microphone is accessed. On the receiver, mute only controls local playback. Unlike actual speaker or headphone behavior, the automated fixtures only send generated audio samples.
- Run tools/Invoke-ReleaseGate.ps1 for Release and Debug using the configured CMake build directory. Generated images, generated samples and local loopback do not prove real WAN or actual-device sound.
- Distribution: authorized Microsoft CRT files plus applicable third-party notices. Portable package needs the application, six runtime DLLs and one bundled third-party notice text. There is no auto-update.

