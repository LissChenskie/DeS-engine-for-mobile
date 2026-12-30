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

**The GPU at 720p.** `VK_GPU_TIMES=1` counts the time inside command buffers and, apart from it, the time between them. In the heavy
place (30 Dec, 25 fps) that was 34.6 ms a frame and 5.5 between; in Boletaria (23.8 fps) 41.4 and 20.1, which is more than the
42 ms a frame lasted, so the second pair cannot be taken literally. The largest pass is the world, 8 to 14 ms. 60 fps leaves 16.7.

Skinning is already done by the game's own vertex programs. The costly SPU jobs 0004 and 0005 look like particle effects.
