# Engine 2: a renderer that takes the game's own drawing commands

Goal: 60 fps on the Galaxy A51 at the native 1280x720 with the original picture. Started on 2026-12-30.

## Why a new one

CPU time per frame, Boletaria, 720p, 23.6 fps (42 ms a frame), milliseconds of one core:

| Work | ms | What it is |
|---|---|---|
| SPU jobs | 46 | animation, skinning, particles, culling: translated SPU programs |
| Drawing thread | 27 | reads the PS3 GPU's command buffer, rebuilds the state, calls Vulkan |
| SPU dispatcher (program 0001) | 21 | turns the game's drawing commands into that command buffer |
| HighGraphics | 19 | the game's thread that issues the drawing commands (translated PPU) |
| Sound (program 0010) | 17 | per second, not per frame |
| Mali driver thread | 14 | |
| Other game threads | 26 | |

About 170 ms. At 60 fps a frame has 16.7 ms on four fast and four slow cores: roughly 90 ms if every core were busy all the time,
about 60 ms in practice. So the work has to shrink to about a third. Faster versions of the same steps do not give that; steps have
to go.

## The cut

Today: `game -> 16-byte commands -> SPU dispatcher -> PS3 GPU commands -> parser -> register file -> draw engine -> Vulkan`

Engine 2: `game -> 16-byte commands -> front -> frame list -> back -> Vulkan`

The dispatcher takes only 36 different commands (jump table at local store 0x475C, the number is the low byte of the first word). Numbers 31 to 34
draw; the others set state, copy memory, or answer the game. That is a small, complete interface, and it carries what the PS3
command buffer has already lost: which object, which material, which constants changed.

- **Front** (one thread): reads the commands where the game writes them, keeps the state in a plain C structure, writes a compact
  record per draw. No SPU context, no local store, no DMA, no PS3 GPU commands.
- **Frame list**: passes and draws of one frame. Built once, so equal draws can be joined, passes ordered and barriers placed with
  the whole frame known.
- **Back** (several threads): records Vulkan command buffers from the list, one per pass.
- **Skinning and particles** move to the GPU where the game does not read the result back (after the front works: the commands name
  their inputs).

What stays translated code: the game's own logic, physics and scripts. There is no source for them.

## Steps

1. `ds2_trace`: records commands with every byte the dispatcher read and wrote, on the phone. **Test data for everything below, on
   the PC, without the phone.**
2. The 32 small commands in C, checked against the trace byte for byte.
3. The draw commands in C, same check.
4. The front on its own thread; the SPU dispatcher is not started any more. Output still PS3 commands, handed over in memory.
5. The frame list in place of PS3 commands; the parser and the register file go.
6. Recording on several threads, joining of equal draws.
7. GPU time at 720p (see below).

Each step can be switched off, and is kept only when the picture is the same and the frame rate measured higher.

## Where it stands (2026-12-30)

On by default (`DES_ENGINE2=0`, or "New engine: Off" in the launcher: the old path). Seen on a Galaxy A51 in the menu and in
Boletaria at 720p: the picture is right; 24.3 and 23.8 fps against 23.5 with the old path, one run each, which is within the noise.

- The queue: `des_dispq_fast` (lifted program 0001) reads the game's commands straight from guest memory. State commands and the two
  ordinary draws go to `engine2/`, and so do draws that carry their vertices; the old program keeps jumps, clears, the end of the
  frame and targets (7D70).
- `ds2_live.c`: a finished draw waits in a 16 MB ring, one word in the GPU command stream marks its place, the drawing thread takes it.
- Constants of fragment programs are handed on as values. They used to be written into the program's code, which made the drawing
  thread decode the whole program again at every new value.

`engine2/check.sh <trace>` needs no phone. On 6481 recorded draws the state, constants and draws after the ring are those of the
plain front, and that one equals the old program's in what the recording can show.

**What limits Boletaria (30 Dec, engine 2, one run each).** 720p 23.8 fps, 360p 27.1: a quarter of the pixels gives 14 %, so pixel
work is not the main limit there and `VK_GPU_TIMES` figures must not be read as if it were. All eight cores are close to full. Of the
processor time the SPU jobs take 26 %, the sound synthesis 13 %, the drawing thread 10 %, HighGraphics 8 %; the jobs' threads wait for
a free core even longer than they run.

Skinning is already done by the game's own vertex programs.

**SPU programs replaced by functions of our own (`ds2_tasks.c`, `DES_NATIVE_TASKS=0` = none):**

| Program | What it is | Now |
|---|---|---|
| 0003 | movement of particles, then starts 0004 or 0005 | `ds2_movement.c`; the old program only fetches the job and starts the next one |
| 0004, 0005 | particles to vertices | `ds2_particles.c`, on the job's thread and two helpers |
| 0009 | Havok Animation: sampling, blending, local to model | `ds2_animation.c`; the old program only fetches jobs |
| 0006, 0007, 0008 | Havok physics: step, collisions, ray casts | old; about 5 % of the job time |
| 0010 | sound: the synthesizer | the voices: `ds2_sound.c`; orders, master effects and output old |
| 0011 | sound: mixing with effects (convolution, ATRAC) | old |

Particles, animation and voices were compared with the old programs on the PC, on made-up data (`ds2_*_check.c`); the movement was not.

## The next architecture (decided 2026-12-30; of point 1 the functions above exist)

Not faster pieces of the old chain: whole links of it go.

1. **Jobs without a PS3.** Now: an imitation of SPURS, 14 job threads, 256 KB of local store each, copies in and out, over 300
   wakeups a frame. New: one job system, a few workers pinned to cores, jobs that are plain functions working on the game's memory
   in place. A lifted program can run on a worker until its native function exists.
2. **A scene that is kept.** Now: about 600 draws described anew each frame and carried through the dispatcher, the command stream,
   its walker and a register file. New: the drawing thread reads the game's queue itself and keeps each draw as an object (pipeline,
   geometry, textures); a frame gives only what changed. Dispatcher thread, stream and register file go.
3. **Sound as a mixer of its own** on one slow core, instead of the synthesizer's SPU program.
4. **Drawing apart from game logic.** The kept scene allows a picture between two logic steps, with positions in between. Only if
   the GPU can draw 720p often enough, which is not known.
