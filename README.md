# FASTDOWN1.0 A21

A21 continues A20 with packages A, B and C. It targets Visual Studio 2022, C++17, the v143 toolset and the Windows SDK. The UI uses native Win32 controls and English labels.

## Open and build

Extract the complete ZIP and open FASTDOWN.sln in Visual Studio 2022. Select Release and x64, then Build Solution. The executable is bin\Release\FASTDOWN1.0.exe. Install the Desktop development with C++ workload if v143 or the Windows SDK is missing. BUILD_RELEASE_X64.cmd provides the equivalent build in the x64 Native Tools Command Prompt.

For a new project created by hand, select the C++ Windows Desktop Application template. Use the included FASTDOWN.vcxproj to see every compilation unit and linker dependency. TEST_*.cpp files are separate test programs. VERIFY_A21_X64.cmd builds and verifies the supplied solution, including the SDK-only configuration. Python 3.9 or later is optional for the loopback test.

## Protocols

| Source | Default handling |
|---|---|
| HTTP and HTTPS | WinHTTP downloads, with verified ranges and durable resume where supported |
| FTP | WinINet anonymous binary download |
| Magnet and local .torrent | Registered Windows BitTorrent client |
| ED2K, FTPS and SFTP | Registered protocol client |

The default project needs no third-party library. Set /p:FastdownTorrent=true in MSBuild with a compatible x64 libtorrent-rasterbar installation integrated through vcpkg to enable the internal BitTorrent engine. The client selected by Windows owns destination and progress for links handed off to it. A registered handler is required for successful handoff.

## Eight new functions

1. Hold and release new starts while current transfers run.
2. Move a waiting transfer to the front of the queue.
3. Move a waiting transfer to the back of the queue.
4. Schedule new links 15 minutes ahead or for next local midnight. The schedule runs while FASTDOWN is open.
5. Choose and save a shared HTTP request cap.
6. Load a copy of a selected transfer into the composer to edit its URL and destination.
7. View in-flight HTTP slots, attempts and retries under Connection activity.
8. Pass FTPS and SFTP links to registered Windows clients.

Queue commands live under Tools and in the queue context menu. Ctrl+Enter submits the open composer. Auto Detect accepts any supported source.

## Twenty engineering changes

1. Replace per-item threads with a reusable worker pool.
2. Start workers only as pending work requires them.
3. Bound concurrent jobs by the selected transfer mode.
4. Dispatch timed jobs using condition-variable deadlines.
5. Remove cancelled pending items before their callbacks run.
6. Index active duplicates by source and destination.
7. Find jobs by binary search on stable IDs.
8. Share an HTTP request gate across probes, streams and ranges.
9. Wake HTTP permit waiters on cancellation or sibling failure.
10. Release request slots before retry delay or checkpoint writes.
11. Reuse HTTP body buffers on each transfer thread.
12. Coalesce socket fragments into checked disk writes.
13. Batch checkpoint records after flushing their payload.
14. Count durable bytes incrementally as records become durable.
15. Use a sparse list of missing segments during resume.
16. Skip range workers when all segments are already durable.
17. Create range connections only when their workers claim work.
18. Isolate WinINet from WinHTTP and validate FTP size and write boundaries.
19. Populate the native theme and layout dropdowns when first used.
20. Use shared DPI-independent window geometry with reflow for shorter windows.

## Appearance

The catalog adds 30 color families and 30 layout families, each with 10 variants. Layouts change sidebar direction, metric placement and order, row density and column allocation. Older named selections remain available. The supplied preview uses sample data. The full source viewer embeds every project file and supports copying or downloading each one.

## Performance and verification

A Linux loopback harness ran the actual C++ downloader engine through a libcurl HTTP adapter and a POSIX file adapter. Native WinHTTP, WinINet, registered handlers, optional libtorrent, Windows UI and the MSVC build require Windows-side verification. See VERIFICATION_A21.txt for recorded results. The call-count benchmark measures write coalescing. Internet throughput depends on the link, server, disk and chosen concurrency.
