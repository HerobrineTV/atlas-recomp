# Engine interpolation (planned): more than 60 rendered pictures without changing the game's speed

The game's logic counts in frames: every timer, jump and animation advances by 1/60 s per frame. Running the loop
faster would make the game faster, so "native" high frame rates are not an option. The plan is a third choice next
to frame generation:

**Smoothness above 60:** Off · Frame generation (exists: `runtime/nvn_vk_interp.c`) · Engine interpolation

Engine interpolation keeps the logic at exactly 60 steps per second (wall clock). Between two steps it renders extra
pictures in which the camera, the objects and the skeletons sit at positions blended between the last two steps. Every
picture is really rendered by the game (geometry, lighting); nothing is guessed from images. Reaction to input stays
at 60 steps per second, except for the camera, which could take mouse movement per picture.

## What the game's loop does (1.0.0, read from the code)

`al::GameFrameworkNx::procFrame_` (0x8a6ab4), once per frame:

1. `sead::TaskMgr::afterCalc`.
2. Prepares the command buffer of the current buffer index (`this+0x250`, alternating 0/1) through two NVN calls via
   function pointers (`0x1e5a650`, `0x1e5a658`). Then, unless the frame is skipped, an `agl::DrawContext` and two more
   calls (`0x1e5a690`, `0x1e5a698`) whose result is stored at `this+0x1d0`.
3. Starts the **draw of the previous logic step**. With `this+0x208` set it runs on its own thread (virtual call
   `+0x18` of the object at `this+0x1b0`, done-event at `this+0x270`). Otherwise it is the virtual `+0x100`
   (`procDraw_`) directly.
4. `al::GpuPerf::update`, then **the next logic step** (virtual `+0xf8`, `procCalc_`), which runs in parallel with
   the draw.
5. Waits for the draw (`sead::Event::wait` on `this+0x270`), then the virtual calls `+0xf0` (present), `+0x78` and
   `+0x118` (swap buffer).
6. Flips the buffer index (`this+0x250 = 1 - index`), takes the system tick, and makes the virtual call `+0x120`
   (waits for the GPU / vsync).

Related functions: `sead::GameFrameworkNx::procCalc_` 0x731fdc, `procDraw_` 0x731d08, `present_` 0x732074,
`swapBuffer_` 0x732204, `waitForGpuDone_` 0x7322b4; `al::Scene::movement` 0x9ce604 (logic), `al::Scene::drawMain`
0x503fc0 (draw).

## Where the positions reach the GPU

They are **not** read while drawing. The logic step writes them into GPU buffers per buffer index:

- `al::ModelKeeper::calc` 0x94c428 → `al::ModelCtrl::calc` 0x9413f8, `updateWorldMatrix` 0x93fa9c,
  `setSkeletonUpdateInfo` 0x9401d8; then `ModelCtrl::updateGpuBuffer(int)` 0x93fbc0 and
  `updateModelDrawBuffer(int)` 0x93fe7c write the matrices and the bones.
- `ModelCtrl::calcView` 0x94152c: the camera-dependent part (LOD, view matrices for the model).
- `agl::lyr::Renderer::calc` 0xba16f8, `calcCommand` 0xba1c08, `calcGPU` 0xba1fac: the layers' view and projection
  data and pre-built commands. `Renderer::draw` 0xba200c plays them back.
- The camera itself: `sead::LookAtCamera::doUpdateMatrix` 0x75c238. Position and look-at are read the same way as
  `runtime/smo_nerve.c` (`camera_of`) does.

## Plan

1. **Loop:** replace `procFrame_` (host code, the same steps). Between two logic steps (60/s by the clock), extra
   pictures = steps 2, 3 (draw), 5 and 6 without step 4. Before drawing, the GPU-writing parts run again. The
   alternating buffer index must not hand the GPU's buffers to the next logic step: probably a third index of its own
   for the extra pictures.
2. **Camera first:** store position and look-at of the last two steps. Per extra picture: blend them, recompute the
   matrix, run `agl::lyr::Renderer::calcGPU` and `ModelCtrl::calcView` for the visible models, draw, then restore
   everything. Camera pans at the monitor's rate; objects still at 60.
3. **Objects and bones:** keep the world matrix and the bone matrices of the last two steps per `ModelCtrl`. Per extra
   picture, blend them (positions linearly, rotations as quaternions) and write them with `updateGpuBuffer` into the
   extra index.
4. **Exceptions:** teleports and cuts (a large jump between two steps: no blending), cutscene cuts, effects
   (`nn::vfx`, which advances by itself), UI layouts (drawn as they are).
5. **Setting:** `graphics.ini smoothing = off | framegen | engine`, in the launcher and the F1 menu. Frame generation
   stays the fallback.

Checks: the scripted runs (`tests/run_cap_kingdom.py`) must reach the same checkpoints at the same frame counts as
without interpolation (the speed is unchanged), and their pictures must show no double images.

## Status (experiment, `runtime/engine_interp.c`, off unless `SMO_ENGINE_HZ` is set)

What exists:

- `SMO_ENGINE_HZ=144` runs the display clock at 144 Hz.
- `sead::TaskMgr::afterCalc` and `sead::GameFrameworkNx::procCalc_` are gated together, so a logic step happens only
  every 1/60 s by the wall clock. Task changes (a new scene) always get their step before they are drawn.
- `al::GameFrameworkNx::procDraw_` is wrapped: before a picture without a step it calls
  `agl::utl::DynamicTextureAllocator::calc`, and it can blend the camera. Camera blending:
  `sead::LookAtCamera::doUpdateMatrix` is hooked and the last two states of every camera are kept
  (`SMO_ENGINE_CAMERA=0` turns this off).

Result with the scripted Cap Kingdom run:

- The title screen and the menus run at 133-140 pictures a second with the logic at 60.
- The first 3D scene with a shadow map (the prologue) crashes on the second draw of a step: `al::ViewRenderer::drawView`
  → `drawHdr` → `al::DepthShadowMapDirector::drawToMask` → `agl::utl::DynamicTextureAllocator::alloc` →
  `TextureDataEx::reset` with no texture.
- The allocator's two pools (`initialize(256, 0x6400000, 0x2000000)`) cannot simply be enlarged: x2 and more abort
  the game at start (`SMO_ENGINE_TEXMUL`).

Findings of the second round (switches: `SMO_ENGINE_SKIP=after,draw,frame` leaves out single hooks,
`SMO_ENGINE_TRACE=1` logs `DynamicTextureAllocator::alloc_` / `dump_` / `calc` / `free_`):

- **A single picture without a logic step is enough.** With `SMO_ENGINE_HZ=61` (about one such picture a second)
  the run crashes at the same place, also with only `procCalc_` gated (`SMO_ENGINE_SKIP=after,draw`). The number of
  draws per step is not the cause.
- The extra pictures themselves **borrow no textures** (0 `alloc_` calls in them). The allocator runs out in a
  **normal** draw of a logic step: `dump_(0..3)` = no memory, then the crash.
- `DynamicTextureAllocator::calc` and `free_` are **never called**, in normal steps either. The temporary textures
  come back through the allocator's own bookkeeping (cache entries compared with an age, `cmp w8, #2` in `alloc_`
  0x791a8c), which must count something that a frame without a logic step disturbs.
- Setting the buffer index `procFrame_` flips (`this+0x250`) back to the last step's one before a frame without a
  step (`procFrame_` hooked) does not change this.

Next:

1. Read `alloc_` (0x791a8c..0x791e4c) to find the age counter of the cache entries and where it is advanced
   (likely an `agl::driver` frame counter, or the `DisplayList` the draw records into). Then either advance it in
   the extra frames the way the game expects, or leave it alone in them.
2. Find out why the extra pictures borrow nothing: whether their draw really draws the 3D view, or whether parts of
   `al::ViewRenderer` skip themselves without a new step. Then the extra pictures would only show the 2D layers.
3. Only then the camera blending in a 3D scene (the code is there), and objects and bones.

## Status (round 3): runs through the scripted Cap Kingdom run

The leak was the shadow map: `al::DepthShadowDrawer::allocAndDrawToDepthShadow` borrows `shadow_map_depth` in every draw,
and the logic step gives it back in its draw preparation (`al::LiveActorKit::preDrawGraphics` →
`al::GraphicsSystemInfo::preDrawGraphics` → `ShadowDirector::preDrawGraphics` → `DepthShadowDrawer::cleanupDepthShadow`).
The same preparation takes the camera into the draw data (`ViewInfo::setFromSceneCameraInfo`, uniform blocks). So
before every picture without a step, and before every picture with a blended camera, the kits that prepared in the
last step prepare again. How it was found: the allocator's state read from memory every frame (hooks miss calls the
compiler inlined), then the size and format of the entries left in use, then the name string's references in the code.

Result:

- Camera blending off: 0 crashes over 119,554 frames, 12 of 13 checkpoints (one steering step gave up at the frog),
  135 pictures a second. Speed: frame 119,400 = logic step 53,471 → 60.7 steps a second.
- Camera blending on: 0 crashes, **13 of 13 checkpoints**, 136 pictures a second (lowest 72). 8 cameras tracked, the
  camera blended in every picture, one scene kit prepared again per picture.
- Without the switch nothing changes (0 crashes, 0 engine lines in the log).

The setting is in the launcher: Graphics → "Engine interpolation (experimental)" (Off / 120 / 144 / 165 / 240), sent to
the game as `SMO_ENGINE_HZ`. While it is on, frame generation is switched off for the run.

Open:

- Not yet checked by eye that the blended camera reaches every part of the picture (shadows, effects, UI follow).
- Objects and bones still move at 60 steps a second (plan steps 3 and 4).
- Diagnosis switches: `SMO_ENGINE_CAMERA=0`, `SMO_ENGINE_SKIP=after,draw,frame,kit`, `SMO_ENGINE_TRACE=1` (allocator
  state and camera counters every 300 frames).


## Status (round 4): objects and bones

`al::ModelCtrl::updateModelDrawBuffer(this, bufferIndex)` is the draw-time upload of a model. It runs only while its
counter `+0x15c` is above 0 (the logic step sets it) and builds the GPU matrices through
`nn::g3d::ModelObj::CalculateSkeleton/Shape/Material` from the bone world matrices of the `SkeletonObj`:
- `ModelObj +0x38` → `SkeletonObj`;
- `SkeletonObj +0x20` → the world matrices, 64 bytes a bone;
- `ResSkeleton +0x4c` → the bone count.

These already hold the model's place in the world. The hook keeps the last two steps' matrices per model. Every
picture writes the blend (the same blend factor as the camera), forces the upload and puts the step's own matrices
back. A jump of more than 600 units in any value (teleport, respawn), a new model or a changed bone count is shown
without blending. `SMO_ENGINE_OBJECTS=0` turns it off.

Result at 165 Hz (the scripted Cap Kingdom run): 0 crashes over 139,273 frames, 157 pictures a second on average,
12 of 13 checkpoints (the scripted steering gave up once at the frog, as it also did without blending). In a short run
about 320,000 model uploads, nearly all blended. Screenshots show the models undistorted.

Open:

- The feel in play (the uneven 2/3 rhythm at 165 Hz should be gone, since every picture is blended by the clock).
- Effects (`nn::vfx`), layouts (UI) and things drawn without a `ModelCtrl` still move at 60.

## Status (round 5): even timing

Played at 144 Hz it still stuttered. The blend factor came from the clock read at the start of the draw, and the step's
time from the frame the step happened in. Both jitter: a step happens in the first frame after it is due (up to one
refresh late, 0.4 of a step at 144 Hz), and a draw after a logic step starts later than one without. So at every step
the shown game time jumped back or forward by several milliseconds.

Now both come from exact grids: a frame's time is its refresh on the display clock (`display_refresh_time()` in
`display.c`), a step's time is when it was due. From picture to picture the shown game time now advances by exactly
1/rate (6.94 ms at 144 Hz; two refreshes, 13.89 ms, when the PC missed one).

`SMO_ENGINE_PACE=1` reports every 1000 presented pictures how far the game time's advance differs from the present
time's advance (`=2` also prints 400 raw pairs). What is left at 144 Hz: presents alternate about 5.5 / 8.5 ms apart
(the frames with a logic step take longer), and the scripted run averages 127 pictures a second, so the PC sometimes
misses a refresh. On a monitor whose rate is not the chosen one and without G-Sync/FreeSync, the monitor adds its own
uneven rhythm; the rate should match the monitor.

## Status (round 6): objects jumped back and forth

Still felt like stutter: "the pictures jump back and forth". `SMO_ENGINE_TRACEPOS=<frame>` (positions, cameras, logic
steps and draws for 300 frames) showed why: the game calls `ModelCtrl::updateModelDrawBuffer` **inside the logic
step** (`procCalc_`), not in the draw, 30-40 models a step in Cap Kingdom and none in the pictures between steps. So the
blend written there used the factor of the picture before and then stood for every picture of the step, while the
camera moved on smoothly: Mario lagged behind the camera and caught up at every step.

Now the hook in the step only notes each model's matrices, its buffer index and the model. Before every draw
(`mdl_upload_blended`) every model of the last step is uploaded again with the blended matrices, into the same buffer
index, and its own matrices and counter are put back. The trace now shows the moving model's position advancing evenly
from picture to picture (about 14 units a picture at 144 Hz while running), in step with the camera.

## Status (round 7): old pictures, dark scenes, and models read too late

Played: still "pictures jumping back", and after a while (the title screen) everything dark, as if in shadow.
Consecutive saved pictures (`SMO_SHOT_EVERY=1`, with `SMO_ENGINE_VCLOCK=<frame>`: from that frame every frame is
exactly 1/rate later in game time, so pictures saved slowly still show what a PC holding the rate shows) gave three
causes:

1. **Old pictures shown again.** In 60 pictures, 19 were exact copies of a picture three refreshes earlier. The cause
   was round 2's attempt to set the framework's buffer index (`this+0x250`) back to the step's index in pictures
   without a step: the game then presented and drew with mismatched buffers. That attempt never helped the crash it
   was for (round 3 found the real cause), and it is gone now: the index alternates as in the game. This was also
   the dark, shadowed look.
2. **Blended uploads failing.** With the index alternating, the blended upload called `updateModelDrawBuffer` with an
   index derived from the framework's one; it is not that. The model drawers' own GPU buffer index lives in a shared
   `{count = 3, index}` (drawer +0x28), advanced once per logic step (three buffers in turn). The step's own argument
   is the right one and is kept.
3. **Models read after they were overwritten.** The render thread replays the submitted commands behind the game
   (`nvn_gl.c`, asynchronous submit), and the model buffers are read then. The game writes a buffer once per step and
   reuses it three steps later. A picture without a step writes the same buffer as the picture before, whose commands
   may not have run yet; those then showed the newer blend (models ahead, then back). Before writing in such a picture
   the game now waits for the render thread (`nvn_render_barrier()`; `SMO_ENGINE_BARRIER=0` to compare). After this,
   a walking Mario's position on screen changes steadily from picture to picture instead of alternating big and
   small steps. `SMO_ENGINE_PACE=1` also reports how often and how long it waited. It waits only until the submits
   queued so far have been replayed (counted as they are queued and run), not for the present queued behind them,
   which can wait for the swapchain: at 120 pictures per second in Cascade Kingdom about 0.6 s of waiting per 1000
   pictures instead of 1.5 s.

## 1.4.1

1.4.1's main has its symbols stripped, so the hooks could not find their functions and the interpolation switched
itself off. `tools/port/match_symbols.py` (setup step `names`, for an update only) gives 1.4.1's functions 1.0.0's
names:

1. the same code with every position-dependent field masked (branch targets, adrp pages and their offsets, literal
   loads), unique on both sides: about 6,300;
2. the same slot of the same class's vtable, found through RTTI (classes and slot order do not change between the
   versions): about 18,400;
3. through the calls of the pairs found so far: a pair that calls as many functions in both versions calls the same
   ones, in order: about 15,700 more.

Conflicts (one function given two partners) are left out. About 33,000 named functions in all, written to
`build/1.4.1/functions/symbol_map.tsv`; the runtime reads it where main has no symbol (`main_symbol()`). Every
function the interpolation hooks is found; the matches agree with the most similar function by instruction shape where
that was unambiguous. Only `DynamicTextureAllocator::initialize` / `calc` / `sInstance` (diagnosis only) are not.

## Effects

Particle effects (sparks, dust, smoke) were still advanced only in the logic steps, so they moved at 60 pictures per
second. `al::EffectSystem` advances every emitter set once per step through
`nn::vfx::System::Calculate(EmitterSet *, float frameRate, BufferSwapMode)` with a frame rate of 1.0, and that rate
may be fractional. The hook keeps, per emitter set, how far in game time it has been advanced:

- in a step, it advances the set only up to the game time the picture shows (`steps - 1 + a`), not a whole step;
- in a picture without a step, before the models are drawn, every set the last step advanced is moved on by the
  remainder up to that picture's time (`fx_advance`).

Over a step the parts add up to exactly the step's 1.0, so effects keep their speed; a set the game did not advance in
a step (paused, hidden) is not advanced in between either. `SMO_ENGINE_EFFECTS=0` turns it off to compare.
