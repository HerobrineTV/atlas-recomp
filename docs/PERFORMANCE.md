# Performance: where a frame's time goes (Cascade Kingdom, 2026-12)

The game's logic runs at 60 steps a second; more pictures than that come from frame interpolation (graphics.ini
`frame_interpolation`) or the experimental engine interpolation. What matters for a smooth game is the time one frame
costs: below 16.7 ms it holds 60, below 10 ms there is room for 100 pictures a second and for weaker PCs.

## The benchmark

`tests\perf_cascade.py <run name> --save <save folder>` (see [DEBUGGING.md](DEBUGGING.md), Speed): a copy of a save warped
to Cascade Kingdom's start point, `tests\perf_cascade.seq` (stand looking at the waterfall, turn the camera right, run,
turn the camera left), played at `SMO_SPEED=2` so that the game is not held at 60 and the frame rate shows what the PC
can do (up to 120). Every 300 frames: frames per second and 1% low, the GPU's own time, the render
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
- keeping vertex and index copies in the stream ring across batches: in the heaviest view 9.4 MB of the 12.4 MB a frame
  copied into the ring is vertex data, 97% of it the same bytes as in the batch before. Reusing a copy still whole in the
  ring when the range's hash was unchanged took 9.3 MB a frame off the copies, but hashing the ranges costs about what
  copying them did: 113.7 / 113.3 fps against 113.3 / 113.2 fps without (alternating runs). The game's heap is a section
  view, which write watch cannot follow, so the "unchanged" answer cannot be had without reading the bytes;
- not waiting for the GPU at the one conditional render a frame (from the first frame of play SMO draws something only
  if an occlusion count reported earlier in the same frame passed samples; the compare made the render thread submit the
  half-recorded frame and wait, 3320 times a run, 2.7 s in all). Comparing the counts of the frame before instead took
  those waits away (16 ms left), but the render thread's wait for the GPU stayed at about 1 ms a frame: it moved to the
  next point that waits for a submission. Averages 101.1 / 101.5 fps against 102.2 / 99.9 fps with the wait;
- looking only at the command lists marked over in `list_collect` instead of every live list each frame: render thread
  5.54 / 5.34 ms a frame against 5.57 / 5.49 ms.

The descriptor set per draw (the universal pipeline layout has 66 buffer bindings, more than a push can take) is now made
64 at a time from the command buffer's pools and written with an update template made once per stage list, instead of
one allocation and up to 66 write structures per draw. Measured in the draw preparation: the buffer descriptors went from
about 1.6 to 0.6 ms a frame in the heaviest view. In the benchmark, two runs each, alternating: average 115.1 / 114.9 fps
against 113.9 / 112.9 fps with `SMO_VK_DTMPL=0` (the old way); the heaviest window 95.9 / 95.9 against 91.5 / 94.3 fps.
Descriptor buffers (`VK_EXT_descriptor_buffer`) would also remove the template write; left for later. The present does not
wait for occlusion results in this benchmark (the log's "0 at a present"), so `SMO_VK_OCC_PRESENT=0` changes nothing here.

The look-ahead (before a batch is replayed its command lists are read once to send what it will need to the shader
workers) cost the render thread about 0.4 ms a frame: with `SMO_VK_LOOKAHEAD=0` the averages were 114.8 / 116.0 / 116.0
fps against 112.5 / 113.9 / 114.5, the heaviest window 95.4 / 101.9 / 102.0 against 94.0 / 92.3 / 95.2 fps. In a
settled scene it finds nothing, so after 300 frames in which it found nothing, no draw held the render thread and no
worker made a stage or pipeline, it now reads one frame in eight, and every frame again as soon as one of these happens
(`SMO_VK_LOOKAHEAD_IDLE=0`: every frame). Three pairs, alternating: render thread 5.52 / 5.08 / 5.17 ms a frame against
5.87 / 5.54 / 6.58 ms, the heaviest window 94.0 / 95.3 / 93.4 against 90.9 / 91.4 / 77.8 fps, no holds at a draw in
either. The benchmark walks through the kingdom and meets new shaders until about frame 3300, so it settles late;
ordinary play settles more often.

On the game's main thread two lookup tables of the NVN layer were the largest host costs: debug labels (1,024 chains,
looked up for every object the game finalizes: 2.2% of the thread) and the memory pool and buffer side table (4,096
chains: `nvnBufferGetAddress` 1.2%). Both now have 65,536 chains hashed by the high bits: the label lookup no longer
shows in the profile and the buffer address takes 0.4%. Where the render thread waits for the GPU, as on the test PC,
this shows as more waiting on the main thread; on a slower processor it is frame time.

## Every kingdom

`tests\perf_cascade.py <run> --save <save folder> --stage <home stage> --scenario <n> --seq tests\perf_kingdom.seq --speed 3`:
standing at the start point, the camera turned right and left, after the ending, one player, 1280x720 window (the game
draws 1920x1080), held at 180. Ryzen 7 5800X, RTX 3090, 2026-12-19, other programs open. Cascade twice: 134 and 131.

| kingdom | average fps | heaviest window (fps) | lowest 1% low |
|---|---|---|---|
| Cap | 135 | 92 | 55 |
| Cascade | 134 | 87 | 64 |
| Sand | 125 | 68 | 51 |
| Lake | 131 | 83 | 50 |
| Wooded | 115 | 95 | 53 |
| Cloud | 174 | 167 | 95 |
| Lost | 82 | 54 | 23 |
| Metro | 97 | 55 | 34 |
| Snow | 146 | 122 | 55 |
| Seaside | 117 | 80 | 58 |
| Luncheon | 138 | 84 | 50 |
| Ruined | 127 | 96 | 69 |
| Bowser's | 138 | 67 | 36 |
| Moon | 72 | 58 | 21 |
| Mushroom | 133 | 92 | 51 |
| Dark Side | 171 | 162 | 68 |
| Darker Side | 148 | 96 | 62 |

At the game's normal speed the three heaviest: Lost 56.5 fps on average (1% low 21), Metro 59.7, Moon 58.9 (1% low 21).
In Lost the render thread's batch replay takes 17 ms at the start point, 11 of them preparing draws; the GPU needs 2 ms.
The table was measured before the changes of the next section.

### The stutters in Lost and Moon

The game lowers its own resolution (down to 800x450) when its GPU time stamps at the beginning and the end of a frame are
far apart. The port gave it the time at which the render thread reached them, so a busy processor looked like a busy
graphics card, and each change of the resolution makes all render targets again: a frame of 30 to 60 ms. Now the end
stamp is the beginning plus what the GPU really took (the second most of the last four frames, so that a single slow
frame is no reason; `SMO_VK_GAMETIME=cpu`: as before). Two more changes of the same session: the render thread no longer
waits for the GPU at every time stamp (`SMO_VK_TS_SYNC=1`: as before), and a draw does not set again what the command
buffer already holds (topology, vertex layout, texture set, push constants; `SMO_VK_ELIDE=0`: as before).

At the game's normal speed, the same route and PC as above:

| kingdom | average fps, before | now | heaviest window, now | 1% low, now | resolution, now |
|---|---|---|---|---|---|
| Lost | 56.5 | 59.8 | 59.2 | 39.5 to 53.5 | always the full one |
| Moon | 58.9 | 60.0 | 60.0 | at least 48.7 | always the full one |
| Metro | 59.7 | 60.0 | 60.0 | 45.8 to 53.7 | always the full one |

In Lost one frame of the run was still slow, in Moon and Metro none.

## Start-up: from the window to the title menu

After the window opens (about 6.5 s) the game shows its controller hint screen while its loading thread hands about
26,000 programs to the shader workers, which read each code's stage records from `cache/vk/stage` and `cache/vk/spv`. On
a PC where a file open costs about a millisecond (a virus scanner looking at each one), the variant lists (`.var`) were
the largest part of the workers' time: about 65,000 opens (four per code), 67 s of worker time. Now each list is read
once and kept in memory (`SMO_VK_VARCACHE=0`: the file every time): 15,500 opens, 11 s. The loading thread is also held
only when more than four jobs per worker wait (`SMO_VK_SETSH_DEPTH=<n>`, default 4; it was one per worker), so workers
that wait for a stage another worker is making do not leave the others without work.

Measured from the start of the process to the main menu (`MenuSelectParts`), the same exe, alternating runs: 30.1 / 30.1 s
before, 27.0 / 26.9 s with the list cache, 27.3 / 27.4 s with both changes against 29.3 / 28.8 s with the list cache
and the old depth. What is left of the hint screen is mostly workers waiting for a stage another worker is making, and
the game's own loading.

A worker preparing a program no longer waits for a stage library or a variant another worker is making (that worker
finishes it; the loading screen waits for every job, a draw that needs it waits at the draw; `SMO_VK_PREPWAIT=1`: as
before). The workers' time waiting for stage libraries went from about 40 s to 20 s; to the main menu 26.3 / 26.3 s
against 27.1 / 27.5 s, to play 32.8 / 32.8 s against 33.6 / 34.1 s. Putting a program whose stages another worker is
making to the end of the queue once as well brought nothing steady (26.4 / 27.5 s against 30.1 / 27.5 s) and was left out.

### The first start (no shader cache)

With an empty `cache/vk` the main menu came after about 90-100 s instead of 26 s: the game hands over 26,717 programs, the
workers translate 14,944 stages (about 45 ms of CPU each, half of it in shaderc) and make 14,851 stage libraries (54 s of
worker time), and the loading screen waits until all of it is done. Many programs share a fragment stage and each spawned
it ahead as a job of its own; those copies waited about 140 s of worker time for the worker already translating it. They
now leave it to that worker. To the menu 84.5 / 86.0 s against 88.7 / 93.0 s (`SMO_VK_PREPWAIT=1`), to play 94.1 / 95.0 s
against 97.8 / 102.5 s.

Measured and left as they are:

- putting a program whose stages another worker is translating to the end of the queue (up to four times): 100.5 / 98.3 s
  against 102.3 / 94.9 s;
- not holding the loading screen for the workers (`SMO_VK_BARRIER=0`): menu at 71 s, 46 holds at draws in play
  (271 ms in all, longest 18 ms); with the workers below normal priority and the game's handover never held as well,
  still 71 s. What is left is the game's own loading thread: most of its time is in
  `agl::ShaderProgramArchive::createWithOption` (82% of its samples on a first start, 46% on a normal one), game code that
  runs as lifted.
