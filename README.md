
**NOTE**: This project is dead and has been archived. Thanks to those who have helped made it what it is for the last 12 years.

Further ideas and contributions should be made toward the following projects instead:

 * NotITG (more featureful and up-to-date fork of this project): https://notitg.heysora.net/
 * StepMania (parent project): https://github.com/stepmania/stepmania. 


# OpenITG

An open-source rhythm dancing game which is a fork of StepMania 3.95
with the goal of adding arcade-like ITG-style behavior and serving as a drop-in
replacement for the ITG binary on arcade cabinents.

* Project homepage: https://github.com/openitg/openitg/wiki
* Project bug tracker: https://github.com/openitg/openitg/issues
* Project IRC channel: #openitg on irc.badnik.com
* Project source code: https://github.com/openitg/openitg

## Browser port (Windows / desktop Chrome)

The browser target compiles the original OpenITG C++ engine to WebAssembly.
It uses the original game data and does not upload content to a remote server.

1. Install Python 3.9 or later and desktop Chrome.
2. Open the **Browser build** workflow in this fork's [Actions](https://github.com/broskbenny/openitg/actions/workflows/browser-build.yml). Choose a successful run and download the `openitg-browser` artifact.
3. Extract the artifact. Use an existing OpenITG installation's content root
   (the directory containing `Themes`, `NoteSkins`, `Songs`, and `Data`).
4. In PowerShell, from the extracted artifact directory:

```powershell
.\web\Start-OpenITG.ps1 -Build .\src -Content 'C:\Games\OpenITG'
```

5. Open **http://127.0.0.1:8000/** in Chrome. Press a key or click the
   page to allow audio output. Keep the PowerShell window open during play.
   Use **Fullscreen** to fit the original game to the display without changing
   its render resolution; press Escape to return. **Diagnostics** shows the
   latest engine log messages without cluttering the play area.

The server binds only to loopback. Content is served read-only in byte ranges;
writes are stored separately under `%LOCALAPPDATA%\OpenITG-Browser`.
Use `-State` for a different state directory or `-Port` for a different port.
Back up the state directory to preserve settings and profiles. Do not open the
HTML directly from disk: threaded WebAssembly needs the server's isolation headers.

Use the game's native input configuration for keyboards and pads. Standard
Gamepad API devices receive default Dance mappings for two independent players
when automatic joystick mapping is enabled. Nonstandard pads can be mapped
manually. Hardware latency calibration still needs to be performed on the
target PC, using the game's synchronization settings.

The browser target excludes network play, cabinet hardware, and USB memory-card
drivers. It is under active development; a successful startup smoke test does
not by itself verify complete gameplay or native visual/timing parity. Consult
the gameplay verification step and artifacts before relying on a given build.

### Private asset library in the browser

Keep personal or commercial assets out of the public GitHub repository.
Unpack a source installation to a folder containing `Songs`, `Themes`,
`RandomMovies`, and other assets, then use Python 3.9+:

```sh
python web/private_pack.py /path/to/extracted-content MyLibrary.itgpack
```

The importer fixes unambiguous chart music references, keeps existing public
files and the default theme intact, and omits executable files, stale
caches, incompatible compiled Lua overrides and charts with missing audio.
Its report records all skipped material. The original source is unchanged.
Keep the resulting `.itgpack` and report private.

Open [the private library launcher](https://broskbenny.github.io/openitg/?private=1)
and select your `.itgpack` from local storage. Browser reads use bounded
local file slices; the pack is never uploaded. Select the file again after
reloading. The public game and private settings/scores use separate stores.
The normal public page remains unchanged.

### Public browser demo (GitHub Pages)

Pages runs the same original engine with bundled theme assets, a generated
test song and songs uploaded to the repository's root **Songs/** directory.
A scoped service worker provides threaded WebAssembly isolation and asynchronous
IndexedDB persistence. Native content reads fetch immutable static chunks
directly; synchronous XHR cannot call service-worker virtual endpoints.
The engine keeps its writable state in a shared native memory overlay, with
asynchronous browser-local saves. Reopen the game after deployment updates.
The original OpenITG song loader
discovers uploaded songs without a custom chart parser.

Upload complete native song folders, for example:

```text
Songs/
  My Pack/
    My Song/
      My Song.sm
      music.ogg
      banner.png
      background.jpg
```

Upload using GitHub's Add file → Upload files inside Songs/ (drag in the
pack folder, retaining the group/song hierarchy) and commit to master.
Include the chart (.sm or .dwi), matching music file and any referenced
graphics/video. Preserve filenames and relative paths. Do not upload a ZIP
or audio alone. The reserved Browser Verification/Clock Test song is generated
at build time. Other native song groups may be added, changed or removed
directly in the repository. Only upload content you have permission to publish:
the repository and Pages files are public.

In repository Settings → Pages, select GitHub Actions as the source once.
Every master push automatically publishes the updated library after packaging
checks. The Browser build workflow fingerprints all repository inputs except
the root Songs/ directory. When a matching tested engine artifact is available,
song-only changes skip C++/WASM compilation and the redundant local/Windows
engine tests. Pages downloads the existing engine and repackages the current
Songs/ library. A changed engine input or an expired/missing engine artifact
triggers a full build automatically. Manual workflow runs always rebuild the
engine; check **publish_pages** to also publish. Pages publishes the compiled
test build after song-import and packaging checks.
Extended static-host gameplay verification runs after deployment; a failure
remains visible in Actions but does not prevent manual testing. This is a
preview build, not a fully verified release.

Open https://broskbenny.github.io/openitg/ in desktop Chrome after the Pages
deployment succeeds. The Pages executable omits compiler debug metadata
and downloads in verified 1 MiB chunks, retrying interrupted requests.
The entire browser viewport is the game surface; there is no separate visible
launcher or persistent HTML toolbar. A small canvas bootstrap presents startup
until the first native frame. First-time Pages isolation requires one reload
of the same URL. Alt+Enter toggles fullscreen; Ctrl+Shift+F8 opens diagnostic logs; plain F8 remains a native input.
Engine chunks are downloaded in a bounded parallel pool while the content
index and saved state load. Publication isolates song payloads from core
asset chunks and records the actual native cold-title read order. The
first visit uses this bounded startup prefetch plan rather than guessing;
return visits can reuse their own trace. Selected-song prefetch stays
single-flight and stops on leaving song selection.
Mobile browsers remain an experimental target; desktop Chrome is verified
by the integration tests. Reopen that root address after uploading songs; it
refreshes the deployed manifest and the engine scans its native library.
Publication generates the song and banner cache using the exact native WASM
engine and verifies a fresh cache-hit boot before deployment. Original chart,
duration and radar semantics are retained; song directory hashes still
invalidate changed data. Older derived local cache entries cannot shadow
published caches, and saved preferences/profiles remain separate. An already
running game must be restarted to discover changes. Song files remain packed
on Pages and are fetched in bounded chunks as the engine reads them. No Python backend or separate upload service is required. GitHub upload
and Pages site-size limits still apply.

### Build and verification

The existing [Browser build workflow](.github/workflows/browser-build.yml)
contains the reproducible Emscripten and FFmpeg build commands. Its server unit
tests, Chromium render test, and generated-song two-player gameplay test use
bundled theme assets and synthetic media rather than a user's song collection.
The Windows job uses the downloaded build, its packaged PowerShell launcher,
desktop Chrome in headless mode, and a generated Ogg chart. It verifies
gameplay, file paths containing spaces, and profile restoration. Linux
provides screenshot evidence using Xvfb and SwiftShader. Physical controller
and sound-device calibration must still be checked on the actual PC.

## TODOs

### Short-term

1. Getting Started Guide - build and development
2. self-contained cache-rebuilding solution
3. OpenGL Driver uses fix function pipeline rather than shader

### Long-term

1. StepMania 4.0 LUA Bindings
2. StepMania 4.0 Theme metrics

## How to check-out the source

```sh
git clone https://github.com/openitg/openitg.git
```

## How to contribute

1. Create an account at github.com
2. Goto https://github.com/openitg/openitg
3. Click "fork"
4. `git clone https://github.com/<username>/openitg.git`
5. Edit files...
6. `git add <filename>` for every file you add or edit
7. `git commit` # now your change is committed locally
8. `git push` # now your change is pushed to your github
9. From https://github.com/<username>/openitg, click "pull request".  Base branch is the
branch you want to put your changes on, and head branch is the branch you made
your changes to already.
10. Write a short description of your change.  Be sure to include the goal, any
bugs fixed, features added, etc, and any credit you wish to have.  Click "send
pull request".

## How to build for arcade

1. Choose a location for your chroot:  MY_CHROOT=/home/cmyers/chroot
2. Install debootstrap and chroot (on debian/ubuntu, apt-get install chroot debootstrap)
3. Set up chroot, from root dir of source, as the root user, run: ``./chroot-arcade.sh `pwd` $MY_CHROOT``
4. `cd /root/openitg-dev/ && ./build-arcade.sh`

NOTE: the chroot will be created in the location you choose for MY_CHROOT.  This
will build an entire Debian Sarge Linux system (the same OS used by arcade
machines).  This will take approximately 350MB.  A full clone of the repo is
about 300MB after you build all artifacts, so expect to have at least 650MB of
free space to work with.

## How to build for home on 32-bit linux:

TODO: No chroot necessary, need script to install dependencies on various
distributions...

## How to build for home on 64-bit Ubuntu:
```shell
# Install required dependencies
sudo apt install git build-essential autoconf automake \
libgl1-mesa-dev libglu1-mesa-dev libpng12-dev \
libjpeg62-dev liblua5.1-0-dev libvorbis-dev libmad0-dev \
libusb-dev libxrandr-dev libavcodec-dev libswscale-dev \
libavformat-dev libasound2-dev libavutil-dev

# Clone the software
git clone https://github.com/openitg/openitg.git

# Change to the OpenITG directory
cd openitg

# Build OpenITG
./build-home.sh
```

## How to build for home on windows:

1. Open visual studio (2010, 2013, and 2015 have been tested)
2. Select "File -> Open Project" and pick src\Stepmania-net2010.sln
3. 5 Projects will load in the solution explorer. Right click each and select properties.
4. For each of the project properties, under the configurations drop-down, select "All Configurations" and under Configuration "Options->General" select the appropriate platform toolset for your VS Version.
5. If you use Visual Studio 2013, depending on your edition of it, there is a bug, you will need to add the /FS flag to Additional Options under "C/C++ -> Command Line", or you can simply build twice the first time you build.
6. To compile the release, select the appropriate profile (usually the SSE2 build), then select "Build -> Rebuild Solution".

### Browser performance contract

Audio continuity, graphic fidelity, frame pacing and input-to-judgment latency
are first-class acceptance criteria for every future change. Do not trade
audio gaps, dropped graphics, delayed input or altered timing for faster
startup or prettier loading indicators. Do not download the full song library
to start or scan speculative media during gameplay. Preserve the native audio
clock, chart timing, texture quality and player input mappings. Keep buffering
bounded and prioritize the current screen/selected song; measure cold and
warm startup, bytes, cache misses, main-thread I/O stalls, gameplay frame gaps,
audio underruns and late queues with diagnostic captures. Retain the strict
native chart-scoring and visual regression tests. Measure before optimizing;
do not claim a target met without actual evidence.

The bootstrap is not a split native engine: WebAssembly still must be
downloaded and compiled before native rendering begins, and synchronous
native asset reads can stall the game. Browser audio uses a separate native
PCM mixer worker and AudioWorklet sharing a bounded 16,384-frame stereo
ring, with the original 80 ms writeahead target and hardware timestamp.
The old frame-serviced output is used only if worklet setup fails; that
fallback does not meet the stall-resilience goal. Gameplay tests require
the worklet to render nonzero PCM through a 350 ms blocked main thread
without source or output underruns, then complete the unchanged scored
chart. Next: staged native initialization, worker-side asset preparation,
slow-network stress and device-specific latency measurement. Report
failures, not just average FPS.


**Browser shared asset exchange.** Pages allocates a bounded 16 MiB shared Wasm chunk exchange at filesystem mount, alongside existing local LRU caches; loopback builds do not reserve this cache. Startup and selected-song prefetch can feed native decoder threads, and decoder reads can feed the rendering thread. Slot claims never wait on another thread or hold a lock during network I/O; contended or evicted chunks retain the existing checked range fallback. Track main/worker hits, cross-realm hits, worker HTTP misses/wait and contention separately. This does not yet eliminate synchronous misses or guarantee slow-link gameplay continuity.


The published startup plan records up to 24 actual native chunk accesses (bounded by the existing local LRU). Its fetches begin immediately after the content manifest, overlapping engine transfer and saved-state loading. The measured core dependencies are awaited asynchronously before native initialization, rather than imposing a fixed grace period. Untraced reads and failed requests retain the existing demand fallback. Publication measures cached startup both before and after the trace is attached. No full-library warmup or change to gameplay asset quality.

**Progressive native catalog.** For the Pages home theme/title-menu boot path, construct the actual native interface before catalog loading. Process native song discovery, song parsing, groups, courses and final profile/unlock/index/export phases in individual frame-boundary tasks. The title and style selection may precede catalog readiness; catalog-dependent choices wait for completion. Publication records per-task chunk dependencies, and the next boot requests them asynchronously using a coalesced fetch queue. This is not a split Wasm engine or a proof that every screen transition is network-stall-free. Desktop, loopback and other boot modes retain their prior initialization order. Native title and catalog readiness are measured separately.

**Confirmed-song delivery.** A regular Pages song confirmation reserves the selected directory, actual music path and native chart cache in a lazy 32 MiB shared Wasm reservation, independent of the 16 MiB evictable exchange. A native choice waits for asynchronous preparation, while navigation/Back can cancel it. Oversized selections keep bounded audio-first partial coverage and native streaming for remaining bytes; external referenced assets, courses and portals still require further work. Decoder source lookahead adapts to slow reads within a two-second capacity without changing the PCM output writeahead or native clock. The Pages regression now keeps a constrained link through selection readiness and intermittently denies actual pack requests during a full two-player scored chart.

**Measured screen dependencies.** Publication traverses the actual native two-player verification route and records file-relative core asset reads. Each pack maps those ranges to its own chunk offsets; changing song libraries does not invalidate common theme/noteskin dependencies. Menu transitions and native stage preparation wait asynchronously for the measured dependencies, and confirmed songs reserve stage/gameplay dependencies in the existing selected-song cache when capacity permits. No new cache allocation or graphical changes. Unmeasured theme paths, other modes and oversized media still retain native fallback reads. Gameplay diagnostics separate update/input/draw CPU times from frame interval; draw timing measures the native call, not GPU completion.

**Browser rendering submission.** Browser-only OpenGL state tracking skips redundant state dispatch and texture binding queries, preserving exact native texture sampling, blend/depth/alpha, matrix and geometry semantics. Dynamic uploads keep ordered GL commands without a per-upload flush; diagnostics report native update/input/draw and separate flush/swap times. SwiftShader CI requires at least 28 FPS and at most 2% intervals over 50 ms for its existing full-chart outage test (including deliberate stall). These are regression floors, not the 60 Hz production responsiveness target.

**Release verification.** The permanent Pages job now requires the existing native regression before publication, and then verifies the exact public HTTPS engine and content manifest in a fresh Chromium/SwiftShader context. The deployed test accepts a native title choice before catalog readiness, selects the fixture through the real wheel in the public library, scores the full two-player chart, and measures cold/warm startup, visible transfers, audio continuity and synthetic-input-to-native-judgment completion. Native scoring diagnostics record a successful score-counter change after input handling, rather than treating event dispatch age as judgment latency. A live-site failure remains a failed release verification, not a successful deployment claim.

Selected-song preparation resolves explicit native background, foreground, keysound and chart dependencies (including global RandomMovies) before pinning assets. For media larger than the fixed 32 MiB reservation, stage/route and decoder startup ranges take priority; remaining unreserved reads still use the existing native fallback.

Browser gameplay keyboard events now schedule native input dispatch independently of render frames; gamepads use a 4 ms polling interval during gameplay. Native mappings, timestamps, debounce, scoring and frame-driven hold/repeat timing remain in use. The scored-input latency gate remains p95 <= 20 ms, maximum <= 50 ms.

The Pages release gate also builds a separate 1,000-song native stress catalog (shared generated audio and banner; distinct charts). It exercises early native input, cached catalog completion under a constrained link, full scored two-player gameplay and warm restart. The stress pack is never published. Its explicit catalog budgets are zero synchronous misses, 256 MiB Wasm heap, p95 native presentation gap <= 50 ms and maximum <= 250 ms; these do not replace the stricter production gameplay goals.

Native cache publication compares the full uncached and cached song/course counts before accepting a release. Cached music validation uses the native asset resolver for shared/root-relative audio. Ready catalog song tasks are batched within a 3 ms CPU slice (maximum 32 tasks); unresolved async dependencies still yield immediately. Catalog diagnostics include the 12 slowest native tasks.

Static pack addresses are 64-bit across native reads, JavaScript and shared chunk tags; each individual file still obeys the legacy signed 32-bit RageFile size limit. The nonpublished 1,000-song fixture uses a sparse logical media address above 2 GiB to exercise real native decoding without transferring a multi-gigabyte filler file. Hosting-provider storage limits still apply.

Public engine chunks use lossless gzip where smaller, with separate immutable URLs, verified wire hashes, decoded-chunk hashes and the original full executable SHA-256. Chromium's native decompression streams keep the three-request bound. The packaged desktop executable is unchanged. The Pages regression requires at least a 50% reduction in engine payload bytes.
