# Windows x64 build

Use Visual Studio 2022 with Desktop development with C++, MSVC v143, Windows 10 SDK 10.0.26100 or compatible, CMake 3.24+, Git, and PowerShell. Node.js 24+ is needed for the full offline broker test.

- From a fresh checkout run `pwsh -File .\tools\restore.ps1` to reconstruct the dependencies from pinned inputs. Do not overwrite an existing dependency kit. Because the local libdatachannel build can produce a different DLL hash, review its recipe and generated provenance, then pass that locally reviewed hash as `-DSHER_RTC_SHA=<hash>` on the first configure. Pinned OpenSSL, Cloudflare and library checks remain in place. Do not take the checksum alone as proof of unreviewed binaries.
- See [Visual Studio](VISUAL_STUDIO.md) for the checked-in solution and the full CMake-generated solution.
- Cloudflare Quick Tunnel is optional at compile time. To make Internet invite text available, restore the pinned helper with `pwsh -File .\installer\Restore-Cloudflared.ps1` and configure/build again. The app starts the helper only after the host explicitly creates an Internet invite.
- The default build contains no Internet four-digit signaling origin. An operator that has deployed the compatible v5 broker can configure their own HTTPS origin using `-DSHER_BROKER_ORIGIN=https://your-broker.example`; never compile tokens. The broker code and tests are in `broker/`. Local network codes and Internet invite text don't require this v5 broker.
- To run the release tests: build both Release and Debug and call `tools/Invoke-ReleaseGate.ps1` for each on the CMake build directory. It runs only generated and loopback cases. Never use that result as evidence of real Discord capture, physical input-to-photon delay, or real WAN performance.
- For packaging, use the script at `installer/New-Package.ps1` with a reviewed Release build, authorized CRT redist files and the applicable third-party notices. No auto-update is configured.

