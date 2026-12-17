# Performance: where a frame's time goes (Cascade Kingdom, 2026-12)

The game's logic runs at 60 steps a second; more pictures than that come from frame interpolation (graphics.ini
`frame_interpolation`) or the experimental engine interpolation. What matters for a smooth game is the time one frame
costs: below 16.7 ms it holds 60, below 10 ms there is room for 100 pictures a second and for weaker PCs.

## The benchmark

`tests\perf_cascade.py <run name> --save <save folder>` (see [DEBUGGING.md](DEBUGGING.md), Speed): a copy of a save warped
to Cascade Kingdom's start point, `tests\perf_cascade.seq` (stand looking at the waterfall, turn the camera right, run,
turn the camera left), played at `SMO_SPEED=2` so that the game is not held at 60 and the frame rate shows what the PC
can do (up to 120). Every 300 frames: frames per second and 1% low, the GPU's own time (`SMO_VK_GPUTIME=1`), the render
thread's batch replay and draw preparation, its CPU time, and how long the game's main thread waited for the render thread.

The heaviest view is the first one: the start point looking at the waterfall, about 1,100 draws and 1,400 descriptor sets
a frame.

## Where the time went (Ryzen 7 5800X, RTX 3090, the game's 1920x1080)

Before (start point, per frame): GPU 2.3-2.5 ms; render thread (the Vulkan back end replaying the game's commands)
11-12 ms of CPU, 7.5 ms of it preparing draws; the game's main thread about 7 ms of its own work, and **9-13 ms waiting
for the render thread**. The two threads took turns instead of working side by side:

- `al::RenderVariables::allocDepthBuffer` makes the frame's temporary render targets again in every frame
  (`agl::utl::DynamicTextureAllocator::alloc` -> `TextureData::setCompSelDefault`: nvnTextureFinalize + Initialize, then a
  texture pool registration). nvnTextureFinalize and the pool registrations of `runtime/nvn_gl.c` began with
  `gl_barrier()`: wait until the render thread has run everything queued before, i.e. replayed the whole previous frame.
  43% of the main thread's time (profile: `SMO_HOSTPROF`, names by `tools\dev\profnames.py`).

The barrier protected the host records: queued command lists name a texture by its host pointer, the replay skips dead
textures, and pool entries are read when the commands are replayed. So the host-side part of a finalize and of a pool
registration now runs as a job in the render thread's queue, in order after the commands queued before it, which is the
order the barrier gave; what the game can see (its NVNtexture's handle word, the debug label, the slot number read from a
copy) is still done or read at the call. `SMO_TEXFIN_SYNC=1` brings the barrier back (for comparisons).

After: the main thread waits only in the game's own two fence waits a frame (SyncWait), about 4 ms at the start point
(the render thread is now the slower one) and under 1 ms elsewhere.

## Results (the same exe, `SMO_TEXFIN_SYNC=1` = before; two runs each)

| | average fps | heaviest view (fps) | 1% low at the start point | main thread waited at the start point |
|---|---|---|---|---|
| before | 86.3 / 91.9 | 58.4 / 61.0 | 32-51 | 11.7-12.8 ms a frame |
| after | 104.6 / 105.7 | 71.7 / 72.5 | 48-60 | 3.9-4.6 ms a frame |

Second step, the sampler lookup (`SMO_VK_SMPHASH=0` = before, the same exe, two runs each): each texture a draw samples
looked its Vulkan sampler up by comparing the 48 bytes of its parameters with each of the 68 made so far; a hash of those
bytes finds it now. The draw preparation at the start point went from 7.8-8.5 to 7.1-7.3 ms a frame.

| | average fps | heaviest view (fps) |
|---|---|---|
| list search | 102.0 / 98.0 | 66.2 / 63.0 |
| hash | 104.2 / 103.1 | 72.3 / 71.4 |

(These runs were made a day after the first table, with another game open on the PC, so their absolute numbers are a
few fps lower; compare within a table.)

At the game's normal speed this PC held 60 in this view before as well (it has the headroom). On a slower processor both
threads' times grow; while they took turns, a frame cost about the sum of the two, now about the larger of them.

## What the time is now, and what did not help

At the start point the render thread is the limit: about 11.5 ms of CPU a frame (draw preparation 7.4 ms: a descriptor
set allocated and written per draw, 12.7 MB a frame copied into the stream ring, texture and sampler lookups; the rest of
the replay about 4 ms; it waits about 1 ms a frame for the GPU, see below). The GPU needs 2.3 ms; `resolution_scale` (F1 menu and launcher: 100 / 75 / 50 / 25 %) is the switch
for a weak GPU.

Tried and left out, because they measured no gain (within the runs' spread of about 2 fps):

- binding a buffer descriptor set again when a draw's buffer list was already written in the command buffer: only about
  10% of the draws repeat one;
- merging adjacent host writes in the stream ring's write log (150 occlusion results a frame) and clearing the descriptor
  write array per entry instead of the whole array at each draw;
- not waiting for the GPU at the one conditional render a frame (from the first frame of play SMO draws something only
  if an occlusion count reported earlier in the same frame passed samples; the compare made the render thread submit the
  half-recorded frame and wait, 3320 times a run, 2.7 s in all). Comparing the counts of the frame before instead took
  those waits away (16 ms left), but the render thread's wait for the GPU stayed at about 1 ms a frame: it moved to the
  next point that waits for a submission. Averages 101.1 / 101.5 fps against 102.2 / 99.9 fps with the wait.

Left for later: the descriptor set per draw (the universal pipeline layout has 66 buffer bindings, more than a push can
take; descriptor buffers, `VK_EXT_descriptor_buffer`, would remove the allocation and the writes). The present does not
wait for occlusion results in this benchmark (the log's "0 at a present"), so `SMO_VK_OCC_PRESENT=0` changes nothing here.
