# Browser rendering audit — resumable ledger

Goal: original OpenITG visual behavior in browser, not a JS recreation. Trace each visible element backwards from framebuffer through renderer, actor, texture/geometry source and theme/noteskin. Correct confirmed mismatches, add targeted tests, retain original assets and gameplay. Do not equate no exceptions or chart scoring success with visual parity.

## Verified baseline (2026-12-08)

- master `a44f526b31537af58e3dee3c3caef4d52344e02b`, Browser build run 48129028520: wasm, Windows and Pages all passed. Native diagnostic strip/normal/additive/no-color/depth-mask/light/GL all 1. Gameplay artifact 16198339319 includes actual 48-note fixture scoring and screenshots; Pages evidence 16198044888. The fixed masked UV path executed (protected_model_uv true). Engine artifact 16200265733 contains Emscripten 3.1.74 generated JS (605752 bytes; inspect artifact locally, do not edit generated JS).
- Browser banner format fix previously in 10900bf; UV scale fix 1064dff; hold-strip, light matrix, unsafe GL state-reuse fix a44f526. Browser still uses legacy GL emulation and one texture unit; desktop pixel parity unproved.
- Local Chromium/Playwright/Xvfb/SwiftShader about:blank probe: WebGL available, aliased line width range [1,1], alpha=false. Full live/loopback navigation restricted or timed out; use Actions for full-engine integration. Local probes are not whole-engine playtests.

## Ordered work queue (check all individual paths, not just groups)

| ID | Visible output and backwards trace | State |
|---|---|---|
| 01 | Canvas/frame presentation → SDL video context/viewport → RageDisplay_OGL BeginFrame/EndFrame, blend, cull, depth, alpha mask, matrix state | Partial: baseline RGB/depth tested; transparent texture depth and glow tests added, pending CI; resize/fullscreen/context loss not yet verified |
| 02 | Solid quads, quad strips, triangle strips/fans, thick line graphs, circles, polygon outlines → RageDisplay/RageDisplay_OGL → SDK GLImmediate | Partial: prior hold strip fixed; line fallback and repeated-point guard added; still test long quad batches, culling, fans, cel-shaded polygon outline (SDK glPolygonMode is no-op) |
| 03 | Every bitmap including transparency, banners, backgrounds, texture atlases, mipmaps, wrap/filter → RageBitmapTexture, RageTexture/ID/Manager, RageSurfaceUtils/Zoom/Palettize, PNG/JPEG/GIF/BMP loaders | Open: initial padded RGBA creation/update and glow tests added, pending CI; trace palette/alpha copy and all loaders next |
| 04 | 3D arrow/metal bracket/reflection, dancers, stage objects → Model/RageModelGeometry/ModelTypes/RageMath → compiled draw/material/UV/normal/lighting | Partial: fixed UV and light transforms verified; native material emission adapter added, pending CI; still audit blend/layer/depth, sphere mapping, animated bones, cel outline, per-vertex shading, mesh indices |
| 05 | Sprites, quads, clipping/crops/fades, animation frames, ActorFrame transforms/tween/ordering → Sprite/Actor/ActorFrame/ActorUtil, RageTextureID | Open |
| 06 | Glyphs, numbers, combo, labels, score strings → BitmapText/Font/FontManager → atlases/quad batching | Open |
| 07 | Receptors, taps/mines/lifts, holds/rolls, ghost/explosions, judgment, reverse/scroll/other modifiers → NoteField/NoteDisplay/ReceptorArrowRow/GhostArrowRow/ArrowEffects → model and sprite paths | Open: low-level strips fixed; real hold/roll/mines/modifier fixtures not yet exercised |
| 08 | Song/animated background, movie frame colors, frame size/pitch, timing/changes/foreground → Background/Foreground/BackgroundUtil/ActorUtil, FFmpeg helper and MovieTexture → texture updates | Open: existing fixture decodes AVI; no independent pixel oracle |
| 09 | Gameplay HUD: lifebars/battery/time, score/percent, combo, difficulty, stage/lights/overlays → ScreenGameplay/Player, LifeMeter*, ScoreDisplay*, Combo, Judgment | Open |
| 10 | Song wheel, group/course banners, CDTitle, artist/title/BPM, difficulty list, options → ScreenSelectMusic, MusicWheel*, Banner/FadingBanner/BannerCache, BackgroundLoader, metrics | Open: actual banner upload verified; image fidelity/layout/cache transitions not exhaustive |
| 11 | Evaluation: radar, life/score graphs, judgments, grade, high scores, profile/name entry → ScreenEvaluation, GraphDisplay/GrooveGraph/ComboGraph, BitmapText | Open |
| 12 | Other reachable screens (title, style, stage, course, options, instructions, tutorials, editor, debug, custom themes, unsupported screens marked out-of-scope) → ScreenManager/Screen classes → Actor paths and content assets | Open: inventory reachable screens and test each, report unavailable cabinet/network paths rather than changing them |
| 13 | End-to-end desktop comparison on matching theme/noteskin/chart/time/settings; resolutions, browser GPU/device differences, performance/frame pacing, actual live deployment | Open: no native desktop reference captures yet; do not claim parity until compared |

## Current batch (01/02, related 03/04 checks)

- Confirmed: baseline logs show two WebGL INVALID_ENUM getParameter warnings per startup immediately after renderer details. Source uses desktop GL_LINE_WIDTH_RANGE and GL_POINT_SIZE_RANGE; SDK passes them through. Use aliased WebGL ranges instead. Browser line/point smoothing unsupported; reuse original polygon line path; skip zero-length segment before division.
- Confirmed: compiled SDK `_glMaterialfv` throws on GL_EMISSION but initializes and uploads `GLEmulation.materialEmission` to its shader. Previous C++ combined ambient+emissive, which scales emission with ambient lighting. Browser-only guarded EM_JS bridge writes that existing uniform; no user asset changes. Private SDK contract explicitly tied to pinned Emscripten 3.1.74; fallback warning and native pixel oracle required.
- Added diagnostics-only pixel oracles for independent emission/reset, padded RGBA upload and subimage update, glow texture combine, transparent depth mask, wide line including duplicate vertex. Require native Linux/Windows and static Pages test results; check console for unsupported enums. Existing seven framebuffer checks retained. No timing-loop screenshots added.
- Known issue, not fixed yet: SDK glPolygonMode no-op means cel outline missing. Need portable, correct screen-space outlines (not merely a 1px line fallback). Texture filtering method inherited no-op; inspect callers and mipmap interactions. No evidence yet that these explain user's particular artifacts.

## Batch 03 — backwards from bitmap uploads to native image decoders

Inspected RageBitmapTexture::Create, RageTexture frame rects, RageSurface/RageSurfaceFormat, RageSurfaceUtils::{Blit,CorrectBorderPixels,BlitTransform,CopySurface,ConvertSurface}, Zoom, BannerCache::CacheBannerInternal, PNG/BMP/GIF/JPEG loaders and format dispatch.

Confirmed and corrected:
- Texture padding previously replicated just one row/column and left remaining logical texels uninitialized; mipmaps can sample those values. Fill all logical padding, never write partial pitch-only padding. Respect explicit width/height in Blit.
- Diagonal banner BlitTransform read index width/height (out of bounds) and extrapolated at negative edges. Clamp sample coordinates to centers and bound indexes.
- RageSurfaceFormat copy used memcpy of reference members (aliases pointed into original); RageSurface copy omitted format; palette equality compared wrong byte count. Deep copy and compare actual colors, initialize unused palette entries.
- Gray PNG tRNS raw keys were used as palette indices: wrong for 1/2/4-bit grayscale, out of bounds for 16-bit. Delegate tRNS expansion before sample conversion to libpng; preserve transparency, initialize palette, check dimensions.
- 4-bit BMP high/low nibbles reversed; top-down negative height interpreted as unsigned; unchecked truncated rows. Fix order, dimensions/pitch and short reads.
- GIF extension EOF loop never stopped on -1; LZW negative block count truncated to unsigned; short interlaced images skipped remaining rows; incomplete frames returned uninitialized pixels. Handle errors, bounds, short interlace passes, and incomplete image.
- Byte-exact fixture tests generated in web/gameplay_browser.py: gray1, gray16, indexed PNG; indexed4 and topdown BMP; tiny interlaced transparent GIF and truncated GIF. Native diagnostics require 10 surface checks (including copy, padding, edge transform). CI pending, not yet validated on native browser. First batch 9c0f8da build 48133150600 compiling at time of this commit.

Remaining 03: test JPEG (RGB/gray), real decoded-image GPU pixel output, alpha interpolation/resizing, texture atlas bleed, mipmap regeneration on updates, palette cache validation/invalid state, format hints/filtering/wrapping. Complete 02 outline path before declaring primitives done. No whole audit completion claimed.

## Verification and regression recovery

- 9c0f8da run 48133150600 completed successfully in Linux, Windows and Pages. All seven extended native framebuffer checks passed, including independent emission/reset, padded texture update, glow, transparent depth mask, and wide line.
- 936910a run 48134236224: compile and smoke passed, native gameplay initialization failed. Evidence artifact 16199359555 console shows all ten surface checks passed, followed by memory access out of bounds in malloc during the first framebuffer draw. No deployment of that revision. Live playtest success at that SHA does not establish that it was deployed; workflow tested the preceding live build.
- Root-cause evidence: compiled Emscripten JS from verified artifact 16200265733 initializes default thread stack to 65536 bytes; GIF ReadImage placed LWZState on stack, with tables + expansion stack alone 65536 bytes, before scalar members or callers. First GIF fixture exercised this latent stack-overflow risk. Move LZW state to heap and set 2 MiB WASM main/pthread stacks with stack-cookie checking. Also move PNG row pointer table off stack and check libpng output rowbytes equals destination pitch before writes. Keep all existing tests. Crash resolution pending exact new build.
- Next: verify no startup memory error and all surface + framebuffer assertions. Then continue texture sampling and filtering, cel outlines and models per queue. No change to uploaded songs.

## Batch 02/04 — native geometry submission

- Exact compiled Emscripten 3.1.74 JS in artifact 16200265733: _glDrawElements(mode,count,...) invokes GLImmediate.prepareClientAttributes(count,false), which repacks count vertices when planar arrays are used. count is index count, not number of vertices. Sparse or shared-index meshes can read outside source arrays or upload uninitialized vertices. SDK fixed restride buffer is 2097152 bytes. GLImmediate.flush uses actual min/max indices for the upload, too late to fix the repack.
- Previous software OGL path also added each mesh's cumulative vertex start to uint16 indices, wrapping at 65536 combined vertices. Browser-only interleaved model vertices (32 bytes), mesh-local uint16 indices, bounded triangle index batches; preserve per-vertex UV/sphere transform and desktop paths. Browser sprite vertices interleaved (36 bytes) with correct RGBA channel order; cap draw batches at 24576 vertices, aligned primitive boundaries, overlapping strips/fans. This removes JS restride overhead and bounds temporary vertex/index uploads.
- Added native framebuffer oracle with a sparse triangle in the second mesh (first mesh occupies 65536 vertices), and visible last quad after a 24576-vertex batch boundary. Require both pixel checks and no GL error in Linux/Windows/Pages. Pending CI.
- Remaining geometry work: cel-shaded polygon outline (glPolygonMode is SDK no-op), model parser/normal seams, animated material timing and blend restoration, per-vertex lighting and sphere-map comparison. Continue 03 texture sampling first: filtering/mipmaps, alpha-resize, filename hints and frame grid, cache validation, JPEG oracle.

## Batch 03 — texture sampling, alpha resize, metadata, cache

- Confirmed locally: exact SDK prepareClientAttributes with sparse indices 9,10,11 and twelve vertices produced background only using planar arrays; interleaved path produced correct triangle, both zero GL errors. Chromium/Playwright/Xvfb/SwiftShader screenshot sparse-index-regression.png (container audit-evidence; isolated SDK test, not full engine). Geometry commit 8ccef79, run 48139115787 pending at time of writing.
- Texture filtering was a no-op; dynamic UpdateTexture left old mipmap levels. Preserve each texture's configured mip filter, implement point/linear switching, regenerate mip levels for mipmapped updates. Fix GetImgPixelFormat using global DISPLAY during initialization (member method is valid before global assignment).
- Correct GetRGBAV/GetRGB full-range packed-channel expansion (1-bit opaque alpha 255, not 128). Premultiply during CPU resize, unpremultiply for native straight-alpha blending. Canonicalize RGBA byte layout before resize, including 32-bit RGBX. This prevents dark interpolated edges around transparent graphics.
- Texture atlas dimension tokens and texture/resolution hints previously searched entire path; use image basename, reject nonpositive/overflow atlas and resolution metadata, reject grids larger than source pixels.
- Validate cached surface dimensions, pitch, bpp, palette count and palette indexes before use; return cache miss for invalid file so BannerCache regenerates.
- Added CPU fixtures for RGB/gray JPEG, packed channels, alpha-resampling, filename isolation and corrupt cache; GPU checks for decoded palette alpha, nearest/linear sampling, mipmapped update. All existing pixel checks retained; exact full-engine CI pending.
- Remaining texture checks: actual atlas neighbor bleed and mipmap atlas minification, hotpink hidden-color dilation, context loss/reload/resize, format hint alphamap semantics; inspect actual font/sprite layout before changing coordinates (font pages already crop glyph margins). Next 04 models: cel outlines, per-mesh blend mode, animated texture clock, normal seams, bone transforms and sphere mapping. Then 05 sprite rotated UV cropping and 06 bitmap text fades/crop, then gameplay actor queue.

## Batch 04 — model timing, material opacity and normal seams

- Decoder recovery fe7e0fd, run 48137924571: Linux WASM and Pages jobs passed; Windows gameplay running at inspection. No recurrence of initialization trap in those tests. Geometry 8ccef79 run 48139115787, texture sampling e3dd64a run 48139927670 pending.
- Confirmed: AnimatedTexture divided by zero for empty/all-zero timelines, only advanced one frame after a stall, could leave state past end or negative, and parsed additive/sphere hints from directories. Normalize seeks to period, skip zero-duration frames on positive-length timelines, reset empty/state clocks and validate delays; parse basename. Test real fixture INI with three frames after DISPLAY/TEXTUREMAN setup.
- Confirmed: parser overwrote shared position's normal with last triangle's normal. Preserve per-corner normal by duplicating vertices only where required, including UV scale/bone data; reject invalid indices and 16-bit overflow. Two perpendicular triangles with shared vertices fixture.
- Confirmed: unlit OpenGL material alpha summed ambient/emission/diffuse unlike lit GL and D3D. Use diffuse alpha; actual framebuffer oracle. Model fallback untextured mesh uses actor diffuse color/alpha, restore actor blend state after additive subpass. Clear resets freed temp-geometry pointer; partial bone keyframes no longer dereference missing position/rotation keys, and unkeyed child follows animated parent. These last model changes are code-audited, not independently fixture-verified.
- Remaining 04: skeletal bind-pose/cache mutation (PlayAnimation subtracts rest transform from shared geometry), normal transforms, cel outline, glow/additive texture transform parity and per-material blend. Test skeleton before changing bind-pose behavior. 05 next: sprite rotated crop/fade; 06 font/glyph. Do not equate fixture success with full visual parity.

## Batch 05 — sprite crop, fade and timing

- fe7e0fd recovery run 48137924571 fully successful (WASM, Windows, Pages); decoder crash resolved in these targets. Later model commit db9b009, run 48140895133 pending. Geometry and sampler builds still in progress at inspection.
- Sprite cropping previously altered only UV.x for horizontal crop and UV.y for vertical, invalid for diagonal/rotated custom UV. Sprite fade path emitted center + four strips without corners, repeated depth clear/state setup and left glow unfaded. Replace with nonoverlapping 3x3 maximum grid: interpolate both UV components, preserve diffuse gradient across cells, multiply horizontal/vertical coverage at corners, apply same coverage to glow/shadow; one batch per pass. Clip crop and overlapping fade lengths; no division by zero for absent fades. Native actor pixel fixture checks rotated crop, glow center and faded corner. This deliberately improves inherited native behavior on all renderers; no arbitrary asset modifications.
- Sprite frame delays/index validation, zero-period and negative/large-time wrapping prevent infinite loops and invalid states. Initialize bitmap glyph vertices' normal/color and reset stale height for empty text. Full glyph clipping/fades not yet addressed.
- Remaining 05: runtime actor nesting/effects/tween and texture atlas isolation; 06 BitmapText vertical crop/fade and actual font atlas checks. 04 skeletal bind-pose/cache mutation and cel outline remain open; see preceding batch. Verify all pending builds before another large edit.

## Verification checkpoint — regression recovery

- 8ccef79 run 48139115787 completed successfully: native WAV/MP3/Ogg, Windows and Pages, including geometry pixel checks.
- e3dd64a run 48139927670 failed after title/style selection. Artifact 16205446954: all surface/sampling/sampler/geometry pixel checks passed. Exact native error: font '//Themes/default/Numbers/_blank 5x3.png' maps U+0020 to frame 12, but font only has 1 frames. Then BrowserGameFrame memory trap during error shutdown. Source-size rejection in CreateFrameRects broke intentional placeholder atlases. Restore logical grid independent of source pixel dimensions; retain positive/overflow filename validation. Explicit regression test uses the real bundled blank font.
- db9b009 and f1d8120 runs 48140895133 and 48141431168 failed Model regression seek=0; all other model checks passed. Latest artifact 16208780135 also logs rotated-crop=1 glow=1 fade-corner=1. No gameplay or publication at those SHAs. Negative seek expected elapsed .875 and UV 2.875. Replace signed float remainder with positive double remainder/reflection, log elapsed and UV, compare forward and multi-cycle seeks; retain strict check. Actual prior failed value was not logged, so root cause of negative seek not established yet. Full combined verification pending.
- No further broad rendering changes until combined recovery clears the tests. Remaining 04 skeletal bind-pose/cache mutation and cel outline, then 06 font/glyph and actor/gameplay queue. Live Pages success on later SHA scheduled playtests does not prove that SHA was deployed.

## Batch 04 continued — immutable bind pose

- Local exact artifact reproduction (16206681174, f1d8120): exported existing compiled functions in an isolated copy solely for diagnostics, with three real-layout frame records. `SetSecondsIntoAnimation(-0.125)` gave state 0, elapsed -0.125, UV -0.125; positive .875 gave state 2, elapsed .875, UV 2.875. Disassembly shows the signed correction in C++ absent after the fmodf call. This establishes the failing behavior, not the optimizer's underlying cause. Recovery c217b0e uses input sign plus positive double remainder; run 48143752102 compiling.
- Confirmed: ModelManager shares RageModelGeometry by filename; PlayAnimation mutated the cached per-vertex positions, omitted inverse bind for normals, reapplied transforms on animation switches, and allocated temp geometry after initial pose evaluation. Move rest/skin transforms into each model instance; leave cached geometry immutable. Both mixed-weight and optimized single-bone meshes use final times inverse bind. Bundled animated mine has zero rest translation/rotation, so its original rigid transform is unchanged; fixture deliberately exercises nonzero translated/rotated bind pose.
- Resolve parent hierarchy independent of file order, reject missing/cyclic parents and referenced bone indices, map animation bones by bind name, re-evaluate same-animation restarts, normalize reverse/large frame changes. Native fixtures load two actors sharing mesh, animate translation-only parent with unkeyed rotated child, check positions/normals, restart, reverse, switch to reordered bones and verify original data unchanged. This batch is unverified until exact CI passes.
- Next: verify c217b0e and this batch, then cel outline (not generic 1px lines), actual model noteskins and glyph/actor paths. Remaining broad audit not complete.

## Batch 02/04 continued — polygon-line outlines

- Recovery c217b0e artifact 16208597298: same isolated compiled-function probe passes eight seeks, including -.125 → .875 seconds and UV 2.875, -2.125, exact loops and a large positive seek. Native WAV gameplay passed at time of this batch; MP3/Ogg and remaining targets still running.
- Actual SDK _glPolygonMode is empty; WebGL supports only narrow aliased lines on tested implementation. Confirmed direct caller Model::DrawCelShaded via DancingCharacters when CelShadeModels is enabled; the cel noteskin name alone is not evidence that it uses this path.
- Emulate polygon line in browser compiled-model path using projected polygon boundaries, clip homogeneous vertices before perspective divide, cull source faces, expand into requested pixel-width triangles with square caps, transform back through inverse MVP so original material/UV/depth pipeline remains active. Bounded interleaved batches; restore culling and normal fill path. Desktop GL path unchanged. Native framebuffer oracle checks 4px thickness, empty interior, culling, fill restoration and no GL errors. Perspective/near-plane and actual cel-character capture still require verification; rasterization is not claimed pixel-identical to desktop.
- Next: verify skinning 3a66cce (48145481307) and outline exact builds; audit remaining material blend/scroll and font/actor paths. No user song changes.

## Batch 06 — font layout and range boundaries

- Recovery c217b0e run 48143752102 fully passed all jobs, including native WAV/MP3/Ogg, Windows, Pages publication and imported song verification. All sampling, model seek, logical placeholder atlas and sprite pixel checks passed.
- BitmapText multiline height previously multiplied negative signed interline padding by unsigned vector size; shorter line spacing could create huge height/invalid placement. Use floating point signed height arithmetic. A transparent top-left corner previously suppressed an otherwise visible glyph; check all four diffuse corners, apply matching shadow alpha, and preserve actor alpha during rainbow coloring.
- Named font range mappings with explicit finite count previously ran to end of charmap, then reported overflow even for valid subranges. Stop after requested count and check bounds before mapping. Initialize/clear ASCII cache; reject negative mapped frame indices and invalid row indices; correct invalid-range diagnostics.
- Fixture loads a real 2x1 bitmap font with finite numbers-map range and line spacing smaller than glyph height. Verify two-line height, exact glyph mapping, actual white/green atlas pixels and a glyph fading from zero alpha at top to opaque at bottom. Require checks in native and Pages tests.
- Preserve existing horizontal crop by glyph index; partial vertical clipping/fade and ColorBitmapText markup remain open, as do glyph UV sampling on neighboring cells, actor nesting/tween and remaining gameplay actor queue. This batch corrects inherited engine behavior on all platforms, not a browser-only workaround.

## Resume procedure

1. Read this ledger and check master + current Browser build Actions results. Find current batch commit in git history; check wasm, Windows, Pages job logs and artifacts. Do not claim pixel tests passed until exact commit did. If a new check fails, inspect output and fix real defect or incorrect test premise, never just remove assertions.
2. Finish 01/02 tests and outline path; continue with 03 in table order, open complete files and trace backwards through visible actor/asset usage. Record file paths, exact confirmed failures, commit and evidence, plus next item. Group fixes to avoid unnecessary full builds; no clones, branches or temporary workflows.
3. Before any remote modification check size of EVERY existing file that will change; if any >300000 bytes, stop and report, no workarounds. The audit ledger is normal project documentation, not a workaround for a size limit.
4. Actual browser screenshot capture: Chromium + Playwright + Xvfb + SwiftShader. If net::ERR_BLOCKED_BY_ADMINISTRATOR use about:blank set_content for isolated tests; distinguish from full engine test. Actions performs full engine tests on an accessible origin. Preserve uploaded Songs/.

## Performance / application integration checkpoint (2026-12-11)

User prioritizes continuous audio, graphics, low latency and native application
presentation over external website chrome. Previous skinning and outline
Linux/Windows jobs passed; Pages jobs 48145481307 and 48146354809 failed to find
github-pages artifact metadata immediately after successful upload. Font
commit 6d52456 failed compilation on unqualified Actor alignment enum names.
These are release blockers, not proof of new rendering failures. Fix those
names and wait for Pages artifact visibility before deployment. Current live
revision must be confirmed from deployment evidence, not from a live-test
workflow's checkout SHA.

Single full-window application surface, canvas-only boot with first-native-
frame handoff, same-URL first-visit isolation reload, parallel verified engine
chunks and state/index preparation, bounded startup/selected-song prefetch.
Record startup milestones, native synchronous misses/wait, frame gaps, audio
queue starvation and late scheduling. Preserve all prior graphics/48-note
checks. Existing audio queue remains main-thread serviced; native startup
remains monolithic and synchronous misses remain possible. No claim of
uninterrupted playback or native modular startup until stress-tested.
Next: staged startup + metadata scan, cache-aware worker I/O and independent
audio producer/output, with cold/warm network tests and measured performance.
Continue rendering queue from actor transforms and glyph clipping afterward.

Follow-up: preserve native F8 via a modified diagnostics shortcut, reject short prefetched chunks, test a first visit in a fresh browser context, and retain full-chart performance telemetry. Next major performance milestone: precompute the native song/banner cache at publication (retain original duration/radar/chart semantics and invalidate by directory hash), then decouple native audio production from frame servicing using a bounded shared PCM buffer. No claim of uninterrupted playback until measured under slow network and main-thread stalls.


## Publication-time native cache checkpoint

- Baseline 8d66031: Browser build 48772380667 passed Linux WAV/MP3/Ogg, Windows gameplay, Pages publication and imported-song verification. Next change moves song/banner cache construction into the publication pipeline, using the exact Pages WASM engine in Chromium/Xvfb/SwiftShader with the same stable manifest file hashes. Export only derived native cache paths, repack, and require a second fresh native title boot without song-cache regeneration before publication. Retain all original game files and cache format; no custom parser or media conversion.
- Cache state writes carry the mounted content version; stale generated cache entries are removed before the native snapshot while preferences, profiles and other files are preserved. Added pack-hash and stale-cache migration tests; extended Pages test requires cache presence and no song cache writes on fresh startup. Print uncached/cached title and I/O metrics for verification. Exact new CI results pending; no speedup or uninterrupted-audio claim yet. Next priority after verification: independently serviced bounded PCM production/output and slow-network/main-thread-stall regression tests.


## Independent browser PCM checkpoint

- Prior cache publication repack called pack() a second time with an existing packs directory; fix creation/idempotent identical-version handling. Previous exact WASM gameplay jobs passed; Pages verification for 4c0fbc6 still in progress at inspection. No cache-startup speedup claim.
- Move existing native Mix() to a dedicated RageThread, retain native decoder, hardware output timestamp, mapping and PCM conversion; publish a fixed 16,384-frame stereo ring through shared Wasm memory to an AudioWorklet. Keep 80 ms target (no added writeahead). Worklet handles wrap, partial availability and actual consumed/nonzero/missing counters, with a fallback only for initial setup failure. Browser SPSC cursors and mixer state now use atomics instead of volatile/unsynchronized flags; enlarge position queue for main-thread stalls. No asset quality changes.
- Local Chromium/Playwright/Xvfb/SwiftShader about:blank probe passed exact processor stereo conversion, wrap at 2^32, partial underrun, telemetry and shared Wasm memory growth. Local origin blocked by administrator; this was processor logic with a simulated render quantum, not proof of actual audio-device output or concurrent native mixing. CI now requires PCM to advance during a 350 ms main-thread stall (no source/output gaps) in WAV/MP3/Ogg, Windows and Pages tests, plus existing complete two-player scored chart and rendering oracles. Exact build pending. Next: resolve any verified regression, inspect measured cold/cache startup, slow-network/source-decode stress and progressive native I/O.


## Trace-driven startup asset streaming checkpoint

- Exact independent-audio revision 71ef73d was still compiling in run 48809753559 at inspection. No worklet playback or cache-publication success claim. Native initialization still performs synchronous I/O before title; this batch reduces avoidable blocking reads without moving renderer or changing original assets.
- Static pack v3 groups all core/theme/cache content before Songs and aligns the song payload to its own chunk boundary (at most one chunk of padding). File bytes and per-file hashes remain unchanged; native and service-worker readers require the exact expected chunk length, including the final partial chunk. Publication captures up to 12 actual native cold-title chunk accesses (including prefetch hits) after cache-hit verification and attaches that trace to the exact manifest. First visits warm the trace with two bounded fetches while engine/state load; later visits learn their own actual access order. Selected-song speculation stays single-flight, canceled outside selection. Track consumed prefetch hits, not just downloaded bytes.
- Added synthetic pack-boundary/trace validation tests and cold-title test under an emulated 80 ms, 3 MiB/s link, followed by unchanged normal gameplay/audio tests. CI pending; no startup speedup claimed until measured. Remaining: remove synchronous startup dependencies, share worker-side media cache and verify slow-network gameplay continuity.


## Native cache index round-trip repair

- Exact revisions 71ef73d and 7839865 passed Linux WASM WAV/MP3/Ogg and Windows gameplay, including actual AudioWorklet PCM progression during a 350 ms blocked main thread, no new source/output underruns during that probe and existing scored-chart regression tests. All six pack unit tests in 7839865 passed. Pages runs 48809753559 and 48811509786 failed at the mandatory fresh-context cache-hit gate; no newer public deployment confirmed. Latest uncached title wall time 2197 ms on the CI loopback host is not a WAN benchmark.
- Root cause identified from regenerated Cache/Songs/2243755975: CRC32 of "//Songs/Browser Verification/Clock Test/" is 2243755975. The native root listing produces the double-slash path, and IniFile::ReadFile ignores lines beginning "//"; SongCacheIndex previously serialized that path directly. Normalize the index key on browser builds, retain the original cache filename and native directory hash; no change to FastLoad or cache validity checks. Validate exported index entries without rewriting them. Extend second fresh boot to reject regeneration of banners as well as songs; retain diagnostic cache logs and a regression test for the exact comment case. Exact fix not yet built or deployed. Resolve any remaining publication failure before more architecture changes.


## Shared course/song index idempotence

- Exact c97f8be run 48850444814 passed WASM WAV/MP3/Ogg and Windows gameplay, and pack unit tests. The native cache gate now reports only Cache/index.cache regenerated (no song/banner cache files), compared with the earlier song-cache miss. The first boot exported 18 allowlisted files and the index had 15 readable keys. Publication remains blocked; loopback uncached title wall time 1917 ms is not a WAN benchmark.
- Course::LoadFromCRSFile recalculates radar values when no local course cache is present and calls SongCacheIndex::AddCacheIndex even when its file hash already matches. Course caches are deliberately not published because their radar values depend on the user's song library. Make browser index writes idempotent when version and exact hash are unchanged, preserve changed/missing key writes and retry failed writes. Log real index writes, distinguish local course cache count from published song/banner cache hits, and verify all non-derived original file hashes (including courses) remain stable during repack. The mandatory zero-write gate for published native caches is unchanged and the Pages gameplay check now covers banners too. No claim of fixed publication until the next exact CI run passes.


## Shared native asset exchange checkpoint

- Exact 2617f72 run 48854629923 passed all four jobs, including actual Pages deployment and repository-subpath browser verification. Public content uncached/cached title wall times were 1813/1582 ms (12.7% reduction in this loopback pair), synchronous main misses 22/17 and wait 216/185 ms. Native song/banner caches were reused without state writes; 14 course caches remained local by design. Seven pack tests passed. This is not a WAN benchmark.
- Introduce one 16 MiB shared, direct-mapped native chunk exchange, with one try-only atomic claim per slot and exact-length/sentinel validation before publication. Seed from completed pre-runtime warmup; subsequent selected-song warmup and native misses publish to it. Native worker/main local LRU misses can copy just the requested span directly from shared memory, preserving existing HTTP and local LRU fallback. No network request or blocking wait while a slot is held; no change to rendering or audio clocks/quality. Keep existing private LRU capacities for now (additional bounded memory, not a reduction in peak RAM). Fixed storage is valid across shared Wasm growth. Report cross-realm hits and actual worker network wait. CI diagnostics use a detached real Wasm pthread to validate original Ogg range bytes via the production shared-only path with private-cache/HTTP fallback forbidden, and reject truncated publication. Existing gameplay/render/cache gates retained. Exact new build and WAN resilience still unverified; measure actual shared hit rates before further tuning.


## Shared cache allocation repair

- Exact b4b5892 run 48861710494 failed at the Wasm link step: wasm-ld required 22,815,472 bytes of initial memory after adding the static 16 MiB cache. C++ compilation reached linking; Pages/Windows jobs were skipped. Last fully verified deployment remains 2617f72.
- Move the fixed-size cache backing bytes out of static storage into a single Pages-only allocation on the growable Wasm heap during HTTP filesystem mount. Keep the address stable for the entire engine/page lifetime, initialize JS views only if storage exists, and use the existing private cache fallback if allocation fails. Loopback and non-Pages startup incur no 16 MiB allocation. No increase to initial-memory linker settings, no change to chunk capacity or native shared-read test. The next exact build must pass linking and the existing real-pthread byte-integrity, rendering, audio, scoring and Pages publication gates before claiming a verified shared cache. No new performance claims.


## Measured startup trace completion checkpoint

- Exact a6cfb82 run 48957370384 passed all four CI jobs, including Wasm pthread shared-only byte validation and successful Pages publication. Public uncached/cached title wall times 2288/1983 ms; cached main misses 17, main wait 216 ms. Only three prefetched chunks completed during the cached pass, and normal startup showed zero shared hits (the explicit worker probe passed separately). The shared exchange is verified for correctness, not a measured startup speedup.
- Increase the bounded native trace from 12 to 24 actual unique reads to match the existing 24-entry Window LRU, without adding new cache capacity or sweeping Songs. Start the warmup immediately after the manifest, overlapping saved-state loading and engine transfer; use three concurrent startup fetches. After engine transfer allow at most 600 ms of asynchronous grace for the published plan, then fall back to demand reads. Selection speculation remains single-flight. Report plan readiness/grace time and native cache misses. Add a third fresh publication boot with the trace attached (second cached pass is the no-plan baseline), test 24-entry cap, and print constrained-link startup and gameplay telemetry to CI logs. This intentionally trades a bounded pre-native wait for potentially fewer main-thread stalls; net startup speed must be measured, not assumed. Exact new build pending. Slow-network sustained media playback and genuinely incremental native engine init remain outstanding.


## Progressive native catalog checkpoint

- Exact 037da3d run 48959235344 passed all four jobs. Public cold/cached/published title times 2342/1925/1649 ms; 17 to zero startup main misses on loopback with the 20 MiB published trace. Constrained 80 ms / 3 MiB/s startup: 12323 ms, engine download 9257 ms, 5 synchronous misses, 887 ms cumulative main wait, 433 ms maximum. Gameplay followed removal of throttling; no adverse-link continuity claim.
- Move native song discovery/parsing, group finalization, course loading, autogen and profile-edit/unlock/index/export work out of monolithic Pages home/title initialization. Advance tasks on frame boundaries, with exact published chunk prerequisites requested asynchronously. Keep native title and style choice available; defer catalog-dependent transitions without changing charts or selection semantics. Publish and validate a separate core trace and per-task dependency map; remove the fixed startup grace period. Coalesce asynchronous requests and bound each task trace to the existing LRU. Measure title and library readiness independently and capture the progressive native title. Preserve legacy startup for other modes. Initial exact build pending; individual task CPU cost, untraced native reads, large catalogs, adaptive source buffering and adverse sustained gameplay still require validation or further implementation.


## Confirmed-song media reservation

- Exact c3faddf run 48967459351 passed all four jobs and published. Constrained title 10932 ms vs 12323 ms previously, zero main startup network misses/wait, 14 MiB core prefetch, full library 17376 ms. Public planned loopback title 1497 ms/library 5281 ms. Gameplay sample reported 88/92 frame intervals over 33 ms and no audio underruns (includes deliberate stall; link unthrottled). This is not a frame-pacing success.
- Introduce a lazy 32 MiB shared, non-evictable selected-song reservation with single Window writer and sequence-validated concurrent pthread reads. Confirmed concrete songs asynchronously reserve actual music, chart cache and directory chunks before native choice completion. Bounded partial coverage for oversized assets preserves native streaming rather than truncating media. No full-library warmup or speculative pinning. Preserve native course/portal selection semantics. Browser-only adaptive source-decode lookahead up to two seconds leaves 80 ms output target and chart clock unchanged. Add real-engine full two-player scoring regression with 180 ms/768 KiB/s selection and intermittent server pack outage during play, zero new active network reads/underruns, pinned worker consumption, heap and input age telemetry. Exact build pending. Untraced screen dependencies, external song resources, large media tails, and course transitions may still cause blocking; frame pacing and direct input-to-judgment latency remain unresolved.


## Screen dependency preparation checkpoint

- Exact 0b74b66 run 48973014975 passed all four jobs and deployed. Under 180 ms/768 KiB/s selection and intermittent actual pack-server outage during the 48-note chart, both players judged 48/48, zero PCM/source underruns, zero active main/worker network misses or blocked pack requests. Maximum native event age 5.019 ms; heap 100401152 bytes. Confirmed song reservation 3 chunks reused, 61 ms. Selection-to-gameplay 9338 ms, five main synchronous reads totaling 4621 ms (max 1537 ms). Gameplay 700 intervals over 36121 ms, 696 over 33 ms and 467 over 50 ms including deliberate 350 ms stall. Cold title 11146 ms, catalog 17937 ms, zero title main misses. Do not equate event age with physical input-to-judgment latency.
- Record file-relative core ranges from the actual native verification route at publication. Remap to each pack's offsets, bounded to existing 24-chunk LRU. Gate measured style/song selection transitions and stage preparation asynchronously; reserve measured regular stage/gameplay chunks alongside confirmed media inside the existing 32 MiB reservation. No change to native parsing, textures, chart/audio clock or cache allocation. Keep native branch/constructor behavior and fallback for unmeasured paths. Add zero synchronous confirmation-to-gameplay misses gate, remapping regression, screen-specific miss telemetry and native update/input/draw CPU timing. Exact build pending. The 19.4 FPS SwiftShader sample remains unacceptable as a responsiveness target; profile data is not itself a frame-rate fix. Other screen routes, larger libraries, oversized/video and external assets, real-device timing and asynchronous fallback removal remain outstanding.


## Screen preparation verification repair

- Exact c69f132 run 48975677929 passed engine-plan/Wasm/Windows, published the Pages pack, then failed the imported-song verification on the 90-second gameplay wait. Retrieved artifact 16617628716 (native Chromium screenshots, result and console). Cold title 10990 ms, library 17619 ms; zero synchronous title misses. Native route traced 64 style, 151 music, 16 stage and 496 gameplay file ranges; gameplay plan 12 chunks. No browser page errors. Artifact console records MusicWheel::Select, Preparing selected song media, further MusicWheel::Select calls and SetNewScreen(ScreenPlayerOptions); screenshot confirms concrete Browser Clock Test selection. The timed repeated-Enter loop triggered the native intentional second-Start options shortcut after asynchronous confirmation completed. This is a test-driving regression, not evidence that dependency fetching failed; exact zero-miss transition gate remains untested.
- Expose native concrete wheel selection and pending/chosen/transitioning state in diagnostics and asset-trace modes. Both publication traversal and verification now issue exactly one Start for the fixture's concrete choice, wait on native acknowledgment, then wait for actual gameplay. Preserve the native second-Start options feature and existing strict audio/scoring/outage/zero-transition-miss gates. Capture actual native screenshot and IO/selection state on transition timeout. No arbitrary new delays or weakened assertions. Exact build pending.
