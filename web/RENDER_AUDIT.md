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

## Resume procedure

1. Read this ledger and check master + current Browser build Actions results. Find current batch commit in git history; check wasm, Windows, Pages job logs and artifacts. Do not claim pixel tests passed until exact commit did. If a new check fails, inspect output and fix real defect or incorrect test premise, never just remove assertions.
2. Finish 01/02 tests and outline path; continue with 03 in table order, open complete files and trace backwards through visible actor/asset usage. Record file paths, exact confirmed failures, commit and evidence, plus next item. Group fixes to avoid unnecessary full builds; no clones, branches or temporary workflows.
3. Before any remote modification check size of EVERY existing file that will change; if any >300000 bytes, stop and report, no workarounds. The audit ledger is normal project documentation, not a workaround for a size limit.
4. Actual browser screenshot capture: Chromium + Playwright + Xvfb + SwiftShader. If net::ERR_BLOCKED_BY_ADMINISTRATOR use about:blank set_content for isolated tests; distinguish from full engine test. Actions performs full engine tests on an accessible origin. Preserve uploaded Songs/.
