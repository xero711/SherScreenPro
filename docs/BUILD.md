# Windows x64 build

Use Visual Studio 2022 with Desktop development with C++, MSVC v143, Windows SDK, CMake 3.24+, Git, and PowerShell. Node.js 24+ is needed for the full offline broker test.

- From a fresh checkout run pwsh -File .\tools\restore.ps1 to reconstruct the dependencies from pinned inputs. Do not overwrite an existing kit. Review the build recipe and generated provenance before using a locally rebuilt libdatachannel SHA-256 as -DSHER_RTC_SHA on the first configure. Keep the OpenSSL pins.
- [Visual Studio](VISUAL_STUDIO.md) explains the checked-in solution and the full CMake-generated solution.
- The release uses a configured HTTPS v5 broker for internet four-digit pairing. The public origin is not a credential; it handles only temporary connection metadata. Set -DSHER_BROKER_ORIGIN= to disable it, or provide a compatible self-hosted HTTPS origin. Do not compile tokens. LAN codes do not depend on it.
- Build both Release and Debug, then run tools/Invoke-ReleaseGate.ps1 for each using its configured CMake build directory. This covers generated images and local loopback tests, not real WAN or physical input-to-photon latency.
- For packaging use installer/New-Package.ps1 with a reviewed Release build, authorized Microsoft CRT redistributables and the applicable third-party notices. No auto-update is configured.

