# Windows x64 build

Use Visual Studio 2022 with Desktop development with C++, MSVC v143, Windows 10 SDK 10.0.26100 or compatible, CMake 3.24+, Git, and PowerShell. Node.js 24+ is needed for the full offline broker test.

- From a fresh checkout run `pwsh -File .\tools\restore.ps1` to reconstruct the dependencies from pinned inputs. Do not overwrite an existing dependency kit. Because the local libdatachannel build can produce a different DLL hash, review its recipe and generated provenance, then pass that locally reviewed hash as `-DSHER_RTC_SHA=<hash>` on the first configure. Pinned OpenSSL, Cloudflare and library checks remain in place. Do not take the checksum alone as proof of unreviewed binaries.
- See [Visual Studio](VISUAL_STUDIO.md) for the checked-in solution and the full CMake-generated solution.
- Cloudflare Quick Tunnel is optional at compile time. To make Internet invite text available, restore the pinned helper with `pwsh -File .\installer\Restore-Cloudflared.ps1` and configure/build again. The app starts the helper only after the host explicitly creates an Internet invite.
- The release uses a configured HTTPS v5 broker for Internet four-digit pairing. The origin is public, not a credential: it only handles temporary metadata. Set `-DSHER_BROKER_ORIGIN=` to disable the default or provide a compatible self-hosted HTTPS origin; never compile tokens. Local network codes and invite text don't depend on this broker.
- To run the release tests: build both Release and Debug and call `tools/Invoke-ReleaseGate.ps1` for each on the CMake build directory. It runs only generated and loopback cases. Never use that result as evidence of real Discord capture, physical input-to-photon delay, or real WAN performance.
- For packaging, use the script at `installer/New-Package.ps1` with a reviewed Release build, authorized CRT redist files and the applicable third-party notices. No auto-update is configured.

