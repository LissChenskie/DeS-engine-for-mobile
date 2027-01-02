# Android (arm64) — experimental

The game built as an arm64-v8a Android shared library (`libmain.so`) and run by SDL2's `SDLActivity`,
drawn by the same Vulkan backend as the native Linux build ([LINUX_NATIVE.md](LINUX_NATIVE.md)). Built
on a Linux PC or a Mac with the NDK; the APK is made from your own disc and stays on your machines, debug-signed.
(You can also build the game on the Android device itself, with no computer: see below.)
**Never publish the APK**: it contains the game's lifted code.

**Status (2026-12-09):** runs in game on a Pixel 10 Pro XL at a steady 30 fps, with no hitches walking through the
tutorial (once its pipeline cache is warm: see Performance), and on an AYN Thor Max (Adreno 740) at 30 fps with its
built-in controls.

## Galaxy A51 (Exynos 9611): what was measured (2026-12-29)

One heavy place (an underground passage with fog, about 280 draws and 440,000 indices a frame), 360p, no frame limit below 60:
27.7 fps at first, 30.2 with the changes to the shadow map, depth and caches, and 38 to 41 in five runs with a vblank thread of
its own, the profile-guided build and the trimmed runtime (not measured apart). The phone lowers the clock of its big cores
from 2.31 to 1.98-2.21 GHz as it warms up, which is most of the difference between runs. 720p has not been measured since.

- **The shadow map was copied four times through memory every frame.** The shadow pass seemed to take 16 ms of 30 ms GPU time;
  most of it was the copy depth -> buffer -> image that let the shaders read it. They now read the depth surface
  itself (`VK_DEPTH_ALIAS=0`: the copy). The pass is down to 4.5 ms, a frame to 19 ms, and the GPU waits for the CPU.
- **Depth:** a full-screen effect that uses no depth no longer has the depth surface attached, and stencil nobody has
  used is neither loaded nor stored (`VK_SCRATCH_DEPTH=0`: as before). The shadow pass has no colour attachment
  (`VK_DEPTH_ONLY=0`).
- **Vertex shaders** multiply plainly wherever no infinity can reach (`RSX_VP_LEGACY_MUL=1`: the old way), pixel shaders
  calculate in 16 bits where the PS3's did (`RSX_FP_HALF=0`: always 32). Cheaper, but no gain in fps was seen from either.
- **Core placement** for phones with 4 + 4 cores (`DES_PIN=off`: none): game logic, render thread, drawing and SPU dispatcher each have a fast core of their own, sound mixers and streaming the slow ones. Heavy level at 360p: 36.7 -> 45.9 fps against one shared mask of fast cores (one run each).
- **The vblank has its own thread.** The thread that draws also made the vblank ticks, so none came while it was drawing and
  the game's frame thread, which waits for them, woke late (`PS3_VBLANK_THREAD=0`: as before).
- **Profile-guided build:** `port/pgo/android.profdata`, recorded on the phone, is used by the build when it is there. It is
  made from your own build and is not in the repository.
- **Every second drawn frame was not shown at 720p.** The game asks for a flip at the place it has written up to; if the
  walker of the command stream had not got there 34 ms later, the flip fired anyway and the walker ran past the place. A
  720p frame takes the GPU longer than that, so half the pictures were drawn for nothing. The 34 ms now count from the
  walker's last step. 13.8 -> 25.4 fps at 720p in the heavy place, one run each.
- **Frame overlap** (`DES_FRAME_OVERLAP=1`, off by default): the render thread does not wait for the SPU command dispatcher at the
  end of a frame; the dispatcher's thread writes the flip and publishes the stream itself. One run each at 360p: 40.6 fps
  with it, 38.6 without, which is inside the spread between runs.
- **The command dispatcher** takes all waiting register and texture commands but the last in one native loop
  (`DES_DISPQ_FAST=0`: one by one, lifted).
- **The drawing thread:** only the vertex constants a program reads are copied (`VK_VS_PARTIAL=0`: all 8 KB), the indices are
  hashed whole every 16th look and sampled in between, as the vertices were (`PS3RECOMP_ENG_IDX_MEMO=0`), an unchanged
  texture is looked at every second frame (`PS3RECOMP_ENG_TEX_REST=0`), constants and programs are taken from the stream
  in runs. The run of these at 360p did not stand out from the ones before.
- **Commands for the SPU dispatcher** are four words and a sync. Each word took the reservation lock, a full barrier and a
  notification; `tools/lift_opt.py` now makes one store of the four at the 270 places that write them.
- **Full-screen passes** that paint every pixel start without loading the old picture into the GPU's tiles
  (`PS3RECOMP_ENG_FULLQUAD=0`: always load). Taken only when `rsx_fullquad.h` proves it from the draw's own vertices and
  vertex program; checked against brute force on 301,442 rectangles it accepted, none wrong.
- **Voices whose filter is off** are silenced a quadword at a time instead of multiplied by zero a sample at a time.
- **Clock keeper** (`DES_KEEP_CLOCK=1`, off): an idle-priority thread that keeps the fast cores at their top clock. It cost more than it gave: 39.9 fps with it, 42.4 without.
- **Indirect calls** of the lifted PPU code jump through a table of recent targets (`PS3_ICALL_LITE_OFF=1`: the full lookup each time).
- **The window's own queue** (`VK_SHOW_QUEUE=0`: off): the copy of a finished frame to the screen and the present go to a second Vulkan queue from a thread of their own. On the drawing queue the next frame waited for the display.
- **Freeze fixed:** the title's ChrInsManThread reported "done" before it wrote its own state, and a thread switch in between stopped the game logic for ever. The state is now written first (`func_002A7880`).
- **Stall watch** (`PS3_STALL_MS=5000`, 0 = off): if the game logic stands still, the log gets the stack of every thread (`[stall]`).
- **Priorities:** `DES_PIN` takes `name=mask:nice`. Blocking on an empty SPURS queue naps 30 us instead of spinning.
- **Cutting a frame** into several submissions (`VK_SUBMIT_CUT=64`): 40.0 fps against 41.3 in one piece, so it is off.
- **Submitting and presenting** on a thread of their own (`VK_SUBMIT_THREAD=1`) was tried and is off: seconds at 14-25 fps.
- **SPU loops made native:** the comparison and copy of the shader constants in the command dispatcher, and the buffer
  fills of the sound synthesizer. Each was compared with the lifted loop on the phone, 3,000 random states, no difference.
- **The copy to the screen** is a submission of its own (`VK_SPLIT_PRESENT=0`: with the drawing) and the swapchain has one more
  image (`VK_SWAP_IMAGES=1`: as before), so that drawing does not wait for the display. No gain in fps was seen yet.
- **Memory:** the per-frame rings took 352 MB and the geometry buffer 256 MB, at once and whether used or not, and Android
  was swapping all the time. Now 176 and 128 MB; `rsx_geom_alloc.h` gives blocks of the exact size and joins freed ones.
- **Code layout:** the functions the profile calls hot are kept together, 0.7 MB instead of spread over 90 MB.
- **The caches** (`hdd1`, compiled shaders) are in the app's internal folder, not beside the game.

Tools: `VK_GPU_TIMES=1` prints what each pass takes on the GPU, `VK_PASS_STATS=1` counts them, `VK_PASS_TRACE=<frame>` lists
one frame's passes, `VK_SYNC_STATS=1` shows the waits; `[hitch-box]` lines name the threads that were busy during a stall.
`VK_DEPTH24=1` draws with 24-bit depth (an experiment).

### The second half of the static compiler (2026-12-30)

- **PPU registers as C locals** (`tools/lift_regs.py`, the last pass of `lift_opt.py`): the whole program at once. Pieces of a
  function that the lifter cut off are put back into it, the prologue's saves of r14-r31 / f14-f31 / v20-v31 are dropped, and the
  registers live in C variables; only what a callee reads or a caller needs back goes through the context.
- **SPU programs as regions** (`tools/spu_regs.py`, `DS_SPU_REGS`): all blocks a function reaches by branches in one C function,
  the 128 registers as NEON values. The old blocks stay as the way out (`<name>__b`). The pass knows for the whole image which registers
  each function reads and writes and which can still be read after a return, so calls between SPU functions are plain C calls
  that pass only those, and a `switch` is a `goto`. The blocks of a switch belong to their function's region: 2.8 MB of code
  for image 0004 became 0.6 MB. `SPU_CHECK=1` in the build's environment keeps `DES_FNCHECK`'s hooks in the SPU code.
- **No interpreter.** `spu_interp.c` and the small one for generated stubs are gone: only code compiled ahead of time runs. An SPU
  address without such code is reported in the log (`BRANCH-TO-0 unresolved`).
  Thirty small functions that only a pointer in a program's data leads to (constructors, destructors, table entries) had been run
  by it unnoticed; `tools/spu_add_entries.py` finds such pointers and lifts what they lead to.
- **`DES_FNCHECK=<seconds>`** in a build made with `LIFT_CHECK=<file of names>`: a picked call is run by two forked children, one
  with the old code and one with the new, on the same memory; all guest memory and the results are compared
  (`runtime/diag/fn_check.c`).
- **Waits**: events, semaphores and condition variables are one futex word each (`runtime/platform/ps3_futex.h`), without a
  process-wide lock.
- **SPU task start:** the local store is cleared once, and a worker that runs the same program again reloads only what the SPURS
  kernel sets up and the initialised data (`SPU_TASK_RELOAD=1`: everything). The pool gives a job to the worker that ran it last.
- **Change detection** (`libs/video/rsx_fasthash.h`) uses the CPU's AES instructions, three times as fast from 512 bytes up.
- **The audio mixer** sleeps until the next block is due; it used to spin.
- **Short sleeps** of guest threads are exact to 1 us (`PR_SET_TIMERSLACK`), and an SPU job that polls memory sleeps 30 us between
  looks instead of yielding.
- **The drawing command stream**: runs of state-setting methods go straight to the renderer without the checks for every command
  (`GCM_FIFO_LANE=0`: off). The vertex program of a draw is looked for first where it was a frame ago, and draws that follow each
  other with the same constants share one copy of them (`VK_VS_REUSE=0`: off).
- **Vulkan state**: a draw that goes on in the pass of the one before gives the driver only the state that differs
  (`VK_STATE_SKIP=0`: all of it).
- Measured on the Galaxy A51 in Boletaria, 720p, about 667 draws a frame, standing still: 22.3 -> 23.6 fps with everything in this
  section since the regions, except the Vulkan state (one run each).
- **Page watching** (`runtime/memory/pagewatch.c`, `PS3_PAGEWATCH=0`: off): geometry, indices and textures that have not changed for
  a while are write-protected, and the first write to one faults once. Until then they count as unchanged without being read;
  before, samples of every one were hashed each frame. Pages written all the time are left alone.
- **SPU words**: a load or store of one word is one ARM instruction instead of a 16-byte load and a shuffle.
- **SPU jobs** may use the slow cores too, after the fast ones: +4.0 % in a comparison inside one run (3 of 3).
- **Debug switches** in system calls are read from the environment once (`ps3emu/env_once.h`).
- **Shadow comparison in hardware** (`VK_SHADOW_HW=1`) is off: it made the scene white.
- **System calls by name** are found through a hash index; the linear search of 1,253 entries took a quarter of the physics
  thread.

## Galaxy A51: notes from before the first run

The target of this fork: 4x Cortex-A73 at 2.3 GHz + 4x Cortex-A53, Mali-G72 MP3, Vulkan 1.1. The measurements below put the game at 2.9-3.2 cores of a Snapdragon 8 Gen 2 for 30 fps, so the
CPU is expected to be the limit.

- **DXT textures:** Mali samples no BC format, and the renderer left such textures out. They are now rewritten block by
  block as ASTC 4x4 when they are uploaded (`libs/video/rsx_bc_astc.h`). Checked on a PC against an independent ASTC decoder
  with 65,536 random blocks a case: opaque DXT1 is at most 1.7 of 255 off, its transparent texels are exact; DXT3 and DXT5
  with varying alpha keep 4 alpha levels a block (mean error 10-17 of 255 on random blocks, 1.6 on a narrow range).
- **Clip planes** are ignored on a GPU without `shaderClipDistance`.
- **Code scheduling:** `-mtune=cortex-a73` (`DES_CPU_TUNE`). The instruction set is still plain ARMv8.0.
- **Resolution:** 540p is preselected on phones of this class (first screen, Resolution).

## AYN Thor Max (2026-12-09)

Snapdragon 8 Gen 2, Adreno 740, Android 13 (API 33), 16 GB, 4 KB pages, a fan. Qualcomm Vulkan driver 676.53
(12/27/23), Vulkan 1.3.128. The APK built on Windows (below), the game data and a PC save pushed by adb.

- The driver reports everything the backend asks for: `textureCompressionBC` (BC1-7 all sampleable), depthBounds,
  independentBlend, occlusionQueryPrecise, shaderClipDistance, 16x anisotropy; depth D32S8.
- First launch: PRESS START at 30.0 fps. The built-in controls are SDL's "Odin Controller", a game controller on the
  game's pad port 0 (the touch controls hide).
- In game it first ran at 7.5 fps, GPU-bound: the shaders cleared their register arrays with a loop, and without
  SPIRV-Tools (Android's glslang) Qualcomm's compiler kept those arrays in scratch memory. On Android the decompilers
  now write the clears out (NOTES fix 219): **30.0 fps locked in the Nexus**, game time 1.000 s per real second, the
  GPU 16-19% busy at its 401 MHz step, the process ~250% CPU, thermal status 0, VmHWM ~900 MB.
- `DES_FPS=60` in des.ini: 59.5 fps standing, 29-53 when the scene fills up (CPU-bound there, ~440% CPU). Not the
  default. No thread is pinned to a core.
- Audio on arm64 (NOTES fix 221): synth2's native resampler and mixer, x86-only before, now run on NEON / FPCR
  round-toward-zero (checked bit for bit against the lifted code in the game): the process uses ~9% less CPU.
- Breaking destructibles hitches (NOTES fix 222): Havok's physics (SPU images 6-8 and its PPU thread) costs 2-3x in
  those frames; no hot spot to fix. The window asks for the panel's 120 Hz mode so a late frame is shown 1/120 s
  after its deadline rather than 1/60 s (`DES_DISPLAY_HZ=0` in des.ini turns that off).
- The Thor's pad is Nintendo-laid-out; the built-in "Odin Controller" gets A<->B and X<->Y swapped, so the buttons
  are where a PlayStation pad has them (PS3_PAD_NINTENDO=0 / 1 forces it off / on for every pad).
- Hitches in Boletaria (NOTES fix 220): Qualcomm's driver keeps no disk cache of compiled pipelines either, so
  the Pixel's pipeline cache and direct present (Performance, below) are what the Thor needed too; they are in this
  tree (an earlier copy of the same two fixes made on the Thor was dropped when the branches met). Left: frames of
  40-50 ms now and then in busy 1-1 views, where the game's own step runs over 33 ms on these cores.

## First device run: Pixel 10 Pro XL

Tensor G5, Android 17 (API 37), 16 GB, 4 KB pages. PowerVR D-Series DXT-48-1536 MC1, Vulkan 1.4.317,
driver "PowerVR D-Series Vulkan Driver" 25.3@6908880 (conformance 1.4.5.0).

- Boots to the title screen ("PRESS START BUTTON", textures and fonts right) at a steady 30.0 fps, game
  time 1.000 s per real second; sound at its rate, no underruns. No driver crash, no signal trouble.
- `[vm] guest memory at 0x7a20000000` (the 3.5 GB MAP_NORESERVE reservation works under bionic).
- Peak memory at the title screen: VmHWM 604-609 MB. (Native Linux x86-64, same settings, RTX 3070: about
  1,970 MB at the title and 2,280 MB at most in game -- a save loaded, warps to Boletaria, Latria and the
  Valley -- figures that include what the NVIDIA driver maps into the process.)
- `textureCompressionBC` is false, BC1/2/3 are sampleable per format: DXT textures on. No depthBounds.
- In game (a save pushed from the PC, loaded through the menus; the Tutorial, Boletaria's tunnel, standing):
  29.2-30.0 fps over 2 minutes, 240-290 draws a frame, game time 0.97-1.00 s per real second; VmHWM 712 MB
  (733 MB in an earlier run). Every hitch of 100 ms or more was a one-draw loading-screen frame. Thermal
  status 0, battery 27 C, no fan.
- Background and back (home key, 20 s, back): the same process carries on, the surface and swapchain made
  again, sound back at its normal queue (~31 ms), 30 fps.
- The game folder pushed by adb: 7.9 GB in 2 min 47 s (USB, ~49 MB/s).
- Found and fixed on the device: files adb pushes are the shell user's (folders drwxrws---), which the app
  cannot open (push_game.sh now opens them up); SDL asked for any orientation (the window is resizable;
  now landscape only, SDL_HINT_ORIENTATIONS); the picture came out turned 90 degrees with preTransform =
  currentTransform (now IDENTITY on Android, the compositor rotates; VK_SUBOPTIMAL_KHR at present is
  expected then and no longer rebuilds the swapchain every frame); the app's own folders were its uid's
  alone, so adb could neither push a save in nor read the logs (android_main.cpp now opens them up).
- Added after the first run: a letterbox (on by default on Android, `PS3RECOMP_VK_LETTERBOX=0` stretches;
  `=1` turns it on elsewhere), and background / foreground handling: an SDL event watch releases the
  swapchain and VkSurface on SDL_APP_WILLENTERBACKGROUND and makes them again on DIDENTERFOREGROUND, and
  cellAudio drops what it mixes meanwhile and clears SDL's queue on the way back.

## Performance: the tutorial walk (2026-12-05, Pixel 10 Pro XL)

The test: load the tutorial save (RooRoo), then hold the left stick forward for 60 s (injected touches on the
on-screen stick: `adb shell input motionevent DOWN/MOVE/UP`); the narration scene and its light pillar come in
the second half. `HITCH_MS=100` and the 5 s `[fps]` lines, read from the game log.

| 60 s walk | Average fps | Worst 5 s | Hitches of 100 ms+ | Time lost to them |
|---|---|---|---|---|
| Before | 24.8 | 21.4 | 21 (worst 1,096 ms) | 7.4 s |
| + the pipeline cache on disk | 27.0 | 23.6 | 2 (worst 119 ms) | 0.2 s |
| + the direct present | **29.9** | **28.8** | **0** | **0** |

1. **Pipelines compiled again every launch.** PowerVR's driver keeps no disk cache of compiled pipelines
   (Mesa's and NVIDIA's do, on Linux): each one took 58 ms (worst 129 ms) every launch, as hitches while
   walking, and vk-warm rebuilt its 245 recorded pipelines at every start (8.4 s of CPU) for nothing. Now the
   backend keeps its own VkPipelineCache in `cache/spirv/vkpipelines.<vendor>-<device>-<driver>.bin`, saved
   every 10 s while it grows, when the app leaves the screen and at exit (`RSX_VK_PIPELINE_CACHE`; on by
   default on Android). A cached pipeline builds in 0.2 ms; vk-warm's probe then finds them warm and stops.
   The first launch after an install or a driver update still compiles (vk-warm fills the cache then).
2. **Every frame waited for the GPU.** The game presents through `rsx_vulkan_backend_present()`, which was
   the split present (begin + finish): the frame copied out to a read-back buffer and the GPU waited for
   (14 ms a frame on average, worst 31 ms), then blitted to the window. Frames came in 20 ms / 62 ms pairs
   (2 frames every 5 vblanks: ~24 fps where it should be 30). On Android the one-call present now takes the
   engine's direct present (straight into the swapchain image, no wait): frames even at ~33 ms.
   `VK_PRESENT_DIRECT=0` brings the old present back. Linux has the same wait (2 ms a frame on an RTX 3070,
   title screen; `VK_SYNC_STATS=1` prints it as `[vk-present]`), not changed there: untried on the Deck.

### Frame rates above 30 (`DES_FPS` in `files/des.ini`)

`DES_FPS=60`, `unlimited`, or a whole number 31-240 (as PLAY.bat: vblanks at twice the rate, the
game's clock scaled). For 60 and a custom rate the window tells Android its frame rate (`ANativeWindow_setFrameRate`,
fixed source), so the panel runs at a multiple of it: Android otherwise holds a game at 60 Hz
(`ro.surface_flinger.game_default_frame_rate_override=60` on the Pixel), where 40 fps would alternate one and two
refreshes a frame; with the hint the Pixel's panel runs at 120 Hz, three refreshes a frame.

| Tutorial walk, Pixel 10 Pro XL | Tunnel | The light-pillar scene (~300 draws a frame) |
|---|---|---|
| `DES_FPS=30` (default) | 30.0 | 29.5-30.1 |
| `DES_FPS=40` | 39.9-40.0 | 39.4-40.0 (36-38 on the way in) |
| `DES_FPS=60` | 59.5-60.1 | 49-59 at first; 42-47 standing in it for 4 minutes |

At 60 the heavy scene is GPU-bound: the GPU clock sat at its 1,094 MHz top for half the samples, and the render
thread waited for frame slots (4.3 ms a frame) and for the deferred exposure read-back (2.4 ms, ~60 a second).
4 minutes at 60: battery 28.9 -> 31.2 C, thermal status 0, no clock caps. No hitches of 100 ms+ at any rate.

Also measured: the game's own code uses about 2.5 cores in this walk (simpleperf, user-space samples:
`adb shell simpleperf record --app io.github.timboat.desrecomp -e cpu-clock:u`); no thread is near a full
core, the busiest being the SPU sound synthesis (0.64), mostly on the mid cores. Thermal status 0 throughout.

## The shell APK: an app without the game (experimental)

`android/build_apk.sh shell` makes `app-shell.apk`: the Java side and SDL2, no `libmain.so`, nothing from a disc.
It loads a `libmain.so` built elsewhere (`android/build_so.sh` on a computer, or clang in Termux on the device),
looked for in this order:

1. `/sdcard/Android/data/<the app's id>/files/lib/` (adb can write there, other apps cannot);
2. `/sdcard/DemonsSoulsRecomp/lib/`, once the app has "All files access" (Settings > Special app access).
   Whoever can write that folder can run code in this app. Tested on the Thor (2026-12-17).

A `libc++_shared.so` beside it is loaded first (a Termux-built library needs Termux's; the NDK build does not).
Both are copied into the app's private storage and made read-only; a source with another size or time is copied
again. The game files go where they always do. The shell APK is its own app, `io.github.timboat.desrecomp.shell`:
it installs beside an APK you built yourself (a different signature, so it could not replace it) and keeps its own
saves. `DES_APP_SUFFIX=.name` picks another id; android/setup.sh, build_apk.sh, push_game.sh and push_bossrush.sh all
read it, so a whole setup can run under that id (tested 2026-12-17 on the Thor) without touching the usual app.

### Build on the handheld, no PC (experimental)

You need a 64-bit ARM device with Android 11 or newer and Vulkan, about 14 GB of free storage, and your own disc
image (`.iso` or Redump `.zip`, with its `.dkey` beside it if it is encrypted) on the device.

1. Install `DemonsSouls-android-shell.apk` from the release and open it. The app shows five steps, one at a
   time, and ticks each by itself. You type nothing.
2. **Allow access to your files.** The button opens the right Android page: switch on "Allow access to manage
   all files" and go back.
3. **Your disc image.** The app looks in Download, ROMs, Documents and the first levels of shared storage for a
   Demon's Souls `.iso` or `.zip` (or a dumped disc folder) and shows what it found, with the `.dkey` file
   beside it. If it finds nothing, or the wrong one, use the button to choose the file in Android's file
   picker. Nothing is copied.
4. **Get Termux.** If [Termux](https://termux.dev) is missing, the button opens its F-Droid page: tap
   "Download APK", open the file to install it, and come back.
5. **Build the game.** The button copies one command and opens Termux. In Termux press and hold on the screen,
   tap Paste, press Enter. Allow Termux file access and the battery question if it asks. The build takes about
   20 minutes; keep it on the charger. The app shows the step and the time left. It downloads the Termux
   packages, the key file that decrypts the game, and the 1.04 update, and asks nothing else. If it stops,
   press the button and paste again: it goes on where it was.

When `libmain.so` appears in `/sdcard/DemonsSoulsRecomp/lib` the app shows the usual first screen with PLAY, and
the script brings the app to the front by itself.

The command is `DES_GUIDED=1 bash <(curl -fsSL https://github.com/timboat/demons-souls-recomp/releases/latest/download/termux_build.sh)`.
Without the app, run the script yourself: `bash termux_build.sh` finds the disc image on its own, or give it the
path: `bash termux_build.sh /sdcard/Download/yourdisc.iso`.

Why the clipboard and not a button that runs it: Termux accepts a command from another app only after
`allow-external-apps=true` is written to `~/.termux/termux.properties` and the app is granted Termux's
`RUN_COMMAND` permission, which means typing in Termux first. Paste is the fewest steps without that.

The game files and `libmain.so` are in `/sdcard/DemonsSoulsRecomp`; saves stay in the app's own folder. Any other
app that may write shared storage could change that library and so run code inside this app: give that right only
to apps you trust. Both are made from your disc: never share them.

On an AYN Thor (Snapdragon 8 Gen 2, 16 GB; 2026-12-16) one run from an encrypted USA disc image took 21
minutes (game files and recompiling about 7, SDL2 and glslang 2, the library 12), the extracted files matched a
Windows PC's byte for byte, and the library ran at 30 fps in Boletaria. On 2026-12-17 the real network paths were
run on the same device in a Termux with the build packages removed first, through a PC proxy (the device's Wi-Fi
would not connect): the script from `raw.githubusercontent.com`, the Termux packages, the key file, the ps3recomp
clone, and the SDL2 and glslang sources all downloaded, and the script ended with exit 0 and a `libmain.so` in
15 minutes. Two things to know: until a release holds this script, `releases/latest` still answers with the
December 5 release, and the script then stops with "has no on-device build" (set `DES_SRC_ARCHIVE` to a source
`.tar.gz` of the branch); and the question before the key download needs a terminal (`DS_ASSUME_YES=1` answers it
when the script runs in the background). The app reading the library and the game from `/sdcard/DemonsSoulsRecomp` with "All files access" on was run
too (2026-12-17: it copied the library, loaded the game files and reached the title screen at about 31 fps).
**Not tested yet:** the release workflow with a real signing key, a `.zip`, European, Asian or Japanese disc, and
devices with less memory.

**For the maintainer:** `release.yml` attaches the script to each release, and the shell APK once the repository
has a signing key (secrets `ANDROID_KEYSTORE_BASE64`, `ANDROID_KEYSTORE_PASSWORD`, `ANDROID_KEY_ALIAS`,
`ANDROID_KEY_PASSWORD`). Keep that key: an update signed with another one cannot be installed over the app
without removing it, saves included. The app's id is `io.github.timboat.desrecomp.shell`.

## The first screen

The app opens on a screen of its own (`LauncherActivity`), not the game: the choices of the desktop launchers
that make sense on a phone or a handheld, then PLAY. A D-pad or stick moves, A chooses, Start plays from any
row; touch works on every choice.

| Row | Choices | Sets |
|---|---|---|
| Game | Normal, Boss rush | `DES_BOSS_RUSH=1` (below) |
| Frame rate | 30, 40, 60 | `DES_FPS` |
| Anti-aliasing | Off, FXAA, SMAA | `PS3_AA` |
| Sharpen | Off, Light, Strong | `PS3_SHARPEN` 0.3 / 0.6 |
| Texture filtering | Game's, 4x, 16x | `PS3_ANISO` |
| Resolution | 1080p, 900p, 840p, 720p, 660p, 540p, 480p, 360p | `DES_RES_SCALE` |
| Screen | 16:9, Whole screen | `DES_SCREEN=window`: the picture fills the phone's screen, cutout included, and shows more to the sides; menus stay in the middle 16:9 |
| FSR 1.0 upscaling | Off, Ultra, Quality, Balanced, Fast, Fastest, Own | `DES_FSR=1` and the size the game is drawn in: 840p, 720p, 660p, 540p, 360p; choosing one sets the row Resolution, Own keeps what is there. Costs video-chip time |
| FSR sharpness | Off, Low, Medium, High | `DES_FSR_SHARP=0`, `1`, unset (2), `3`; only with FSR on |
| FSR work | Saving, Full | `DES_FSR_OUT`: unset, 1.5 times the lines drawn and at least 720, the display does the rest; `panel`, the whole screen |
| Screen rate | 120 Hz, System | `DES_DISPLAY_HZ=0` for System |
| Motion blur, Depth of field, Glow, Heat haze | On, Off | `DES_MOTION_BLUR=0`, `DES_DOF=0`, `DES_GLOW=0`, `DES_HAZE=0` |
| Far details | All, Fewer, Few, Fewest | `DES_DETAIL` 1 / 2 / 3: meshes of a few pixels are left out |
| Shadows | All, Near, Off | `DES_SHADOWS` near / off |
| Shadow size, Shadow blur, Shadow depth | | `DES_SHADOW_RES`, `DES_SHADOW_SOFT`, `VK_SHADOW16` |
| Textures | Full, Half, Quarter | `DES_TEX` 1 / 2 |
| FPS counter | On, Off | `DES_SHOW_FPS=0`: none |
| Drivers (page) | Phone's, those in the app, downloaded ones, your own | `DES_VK_DRIVER`: an open driver for this app alone, no root (`android/drivers/README.md`). The page names the video chip, looks on GitHub for drivers that fit it, downloads them (SHA-256 checked) and takes a .zip or .so of your own |
| New engine | On, Off | `DES_ENGINE2=0`: the old drawing path (docs/ENGINE2.md) |
| Game files | Phone, SD card | moves them (tap twice); saves stay on the phone. Not tested on a device |

The video drivers other than the phone's are test builds for Mali GPUs: the picture may be wrong and the phone may hang. When one
gives no picture, the next start says so and goes back to the phone's driver.

The choices are kept in `files/launcher.ini` (KEY=VALUE lines; a default writes no line). `android_main.cpp`
applies it first and `files/des.ini` after it, so a des.ini still decides everything it names; the screen says
which rows a des.ini on the device overrides. The game cannot be started twice in one process (SDL's native
side stays loaded), so while it runs the app's icon goes straight back to it: to change a choice, close the game
from the recent-apps list and open it again. `adb shell am start -n io.github.timboat.desrecomp/.DeSActivity`
starts the game without the screen, with the choices last saved.

The full picture is the default; the rows that cut something, and the presets Light, Fast and Least that set several of them, are
choices.

In the game's menus a finger on an entry chooses it, a finger drawn up or down scrolls. The buttons are hidden meanwhile, except
where the character can walk with the menu open.

Not on it: the colour
grades and film effects of the desktop launchers (they work when set in des.ini: `PS3_VIBRANCE`, `PS3_LUT_PRESET`,
...), co-op.

### Boss rush

```sh
android/push_bossrush.sh       # after push_game.sh; ~30 files, 9 MB
```

makes `game_bossrush/` on the computer (`tools/make_boss_rush.py`, as PLAY.bat and play.sh do), picks out the
files that differ from `game/` and puts them in `files/game_bossrush`, with the run timer's font in
`files/bossrush`. With Game = Boss rush the game reads those files over `files/game`
(`PS3_GAME_OVERLAY` / `PS3_GAME_OVERLAY_FROM`, `runtime/syscalls/sys_fs.c`: a path under the game folder is
served from the overlay folder when the same file exists there, so the phone needs no second 8 GB copy) and
keeps its saves in `files/bossrush/gamedata`; the normal saves are not read or written. Without the files on
the device the choice is greyed out, and `DES_BOSS_RUSH=1` in an ini starts the normal game with a log line.
The log's first `[vfs] overlay:` lines show it in use. Run the script again after a change of the game files
or of the tool.

## Performance on the Thor: 40 and 60 fps (2026-12-10/11)

Walking Boletaria 1-1 from a save (450-650 draws a frame), 60 s windows, the Mac-built APK:

| | fps | CPU cores used | frames >= 40 ms in 60 s |
|---|---|---|---|
| `DES_FPS=30` | 29.9 | 2.9-3.2 | 10-38 |
| `DES_FPS=40` | **40.0** (one 5 s window at 36.2) | 3.4 | - |
| `DES_FPS=48` | 44-48 | 3.9 | - |
| `DES_FPS=60`, before the two changes below | 41.6 / 42.2 mean | 3.5-4.2 | - |
| `DES_FPS=60`, NEON | 45.6 / 44.4 | | |
| `DES_FPS=60`, NEON + profile | 49.4 / 48.9 | | |

So 40 holds where 60 does not, and the first screen offers it. At 60 the game is CPU-bound, and not on one thread:
the frame is a chain of game threads taking turns (the RSX thread waits for FIFO work 54% of the time, the main
thread for the character manager 51%; a wake-up costs 40-85 us; the cores sit near their top clock). What was
tried and did nothing here: the descriptor-set reuse (`VK_EB_SET_REUSE`, default on; it is for drivers where
`vkAllocateDescriptorSets` is slow), ADPF performance hints (`DES_PERF_HINT=0` turns them off), pinning
(`DES_PIN`, off unless set), SPU dispatcher and usleep spins, 21 more lifted units at -O2. What helped:

- **NEON for the lifted AltiVec float ops** (`runtime/ppu/ppu_vmx.h`, every arm64 build): `vmaddfp`,
  `vnmsubfp`, `vaddfp`, `vsubfp` ran as four scalar fmaf calls; the fast path now is one `vfmaq_f32` with the
  same NaN / denormal checks as the x86 FMA path (`PPU_VMX_FAST=0` turns it off). 20 M random vectors per op
  against the scalar code, with and without non-Java mode: no differences. `vmx_vmaddfp` alone was 5-7% of the
  three busiest game threads.
- **A profile for the compiler** (`port/pgo/android.profdata`, not in git: it is made from the game's code).
  `DES_PGO_GEN=1 android/build_so.sh` builds an instrumented library that writes `files/pgo/des.profraw` every
  20 s (19-30 fps while it records); play, pull the file, merge it with the NDK's `llvm-profdata merge -o
  port/pgo/android.profdata`, and a plain `android/build_so.sh` uses it (`DES_PGO=0`: none; `DES_PGO=<file>`:
  another). Without the file the build is as before.

Battery 28 C at most and thermal status 0 in all of these, plugged in. Not measured: the draw on battery, the
Pixel on these builds.

## Performance on the Thor: 60 fps, round two (2026-12-15, NOTES fix 240)

Standing in Boletaria 1-1 at `DES_FPS=60`: ~42 fps on main before, ~52 after. What changed:

- **`tools/lift_opt.py` on Android** (on by default in `android/build_so.sh`; `DES_LIFT_OPT=0` off): the lifted
  PPU code rewritten before it is compiled, about a third less arm64 code in the hot units. Four more passes are
  Android's default (`vscr`, `vbyte`, `nan`, `tail`; `DES_LIFT_OPT_PASSES=` picks). A profile made before this
  does not match the new code: make a new one (above).
- **Runtime:** the indirect-call dispatcher and the SPU channel path take one thread-local lookup instead of
  several (a dlopen'd library pays a resolver call for each), the render thread caches descriptor sets and copies
  only changed shader constants, and the lifted units are built without stack cookies.

What the frame waits on now (scheduler trace, `atrace sched`): the SPU command dispatcher and the game's own main /
character / Havok threads in turn; the render thread is mostly off that chain. Pinning threads to cores and
spinning short sleeps did not help.

## Build

### The short way: one step

From a folder that has been through the normal setup (SETUP.bat), with the phone or handheld connected by USB and USB debugging on:

| | |
|---|---|
| Windows | double-click `ANDROID.bat` (uses Git for Windows' bash; without it, its portable build is downloaded into `deps\portablegit`) |
| macOS | double-click `android/setup.command`, or `android/setup.sh` in a terminal |
| Linux | `android/setup.sh` |

On Windows the launcher has an Android page that does the same with one button, "Install on my phone": it
shows the phone when the cable is connected, asks once before the first download (about 1.5 GB of Android
tools, Google's SDK licence) and shows the progress. It runs `setup/run.py android`, which runs
`android/setup.sh` with `DS_GUI=1` (no questions; step, progress and error events as `@@DS` lines from
`android/gui.sh`). `ANDROID.bat` stays as the console way.

`android/setup.sh` does everything below in order and skips what is done: it looks for a JDK 17, the Android
SDK packages, CMake and Ninja, lists what is missing and, after a yes, downloads it into `deps/android` in the
game folder (a pinned Temurin JDK 17 checked against its sha256, Google's command-line tools checked against
Google's sha1, the SDK packages: ~1.5 GB; Gradle's downloads go to `deps/android/gradle`; CMake and Ninja come
from the setup's `.venv`; nothing is installed system-wide; Google's SDK licences are a second question). An SDK
you set up yourself (`ANDROID_HOME`, or one an earlier setup made in Android Studio's place with the tested NDK)
is used as it is and never cleaned up. At the end `setup/cleanup.py --android` deletes what only the setup needed
(sdkmanager, the SDL2 / glslang sources, Gradle's zip, the APK's build files) and keeps the NDK, the JDK, Gradle and
`port/build_android`, so the rebuild after an update needs no download (`DS_KEEP_SETUP_TOOLS=1` keeps it all). Then SDL2 + glslang, the game's code (compile jobs
chosen by the computer's memory, about one per 2.5 GB), the APK, and with a device connected the install, the
game files (about 3 GB) and boss rush's files. Without a device it stops after the APK and says how to switch on USB
debugging; run it again with the device plugged in. `--yes`, `--no-device`, `--no-bossrush`; `--help` lists them.

The APK it builds holds code made from your own disc. It is for your own devices; there is no download of it
and it must not be shared.

Checked on the MacBook (2026-12-11) with the tools already there: a second run goes through every step in
under two minutes and stops at "No device found" with the Thor unplugged. With an empty SDK folder, no Java
and no cmake / ninja / sdkmanager on the PATH (the installed NDK reused): it downloaded the JDK (17.0.21),
the command-line tools, platform-tools, build-tools 34 and 35, android-35 and cmake 3.22.1 (1.1 GB on disk
without the NDK), built SDL2 and glslang with them and compiled 192 of the game's 328 steps before it was
stopped; build_apk.sh then made the APK with that JDK and SDK alone. **Not run yet: the NDK's own download,
and ANDROID.bat on Windows.**

### Step by step

Needs: a checkout that went through SETUP.bat, the Android SDK in `deps/android/sdk` (`ANDROID_HOME` names
another place; android/env.sh) with cmdline-tools, `ndk;28.2.13676358`,
`platform-tools`, `build-tools;35.0.0` and `platforms;android-35`, a JDK 17, and:

```sh
android/build_deps.sh          # SDL2 2.30.12 + glslang 15.4.0 for arm64 -> deps/android/prefix-arm64
android/build_so.sh            # the game -> port/build_android/libmain.so
android/build_apk.sh install   # the APK (debug-signed), adb install on the connected phone
android/push_game.sh           # what the phone needs of game/ (2.7 GB: no films, no unpacked twins of .dcx files)
```

`android/env.sh` holds what differs between systems (the SDK's place, the NDK's host tools, the JDK on
macOS) and is read by all four scripts; its header lists the settings.

## Controls

- **A controller** (Bluetooth or USB): SDL's game controller, on the game's pad port 0. Tested: an Xbox
  Series X pad over Bluetooth on the Pixel (no rumble: Android gives SDL none for it there).
- **Touch** (`TouchControls.java`, `RunStick.java`), drawn over the game while no controller is connected. The left stick
  appears under the thumb and stays there; pulled well past its ring it holds circle and the character runs (the knob turns gold).
  A tap on circle while running rolls. The right half turns the camera, also from a finger that holds an attack button.
  **EDIT** (top centre) opens the layout editor: drag buttons, drag the stick zone's edges, `-` / `+` for the size of the
  chosen control, opacity, camera speed, run on / off, reset, cancel, done. State goes to cellPad's port 0
  (`ps3_pad_touch_set`), so touch, a controller and a keyboard work together. This layout has not been tried on a device.
- **Keys** (a keyboard, or adb): `input.toml`'s layout; `adb shell input keyevent --longpress KEYCODE_ENTER`
  is START (a plain keyevent is down and up within one event pump: the game never sees it).

## Icon

`build_apk.sh` makes the launcher icon from your disc's `PS3_GAME/PIC1.PNG` and `ICON0.PNG` (`android/make_icon.py`,
needs Python with Pillow; `DES_GAME` names another game folder) into `android/app/build/game-res`, an adaptive icon
the launcher masks to its own shape. Without them the APK keeps SDL's icon. Like the APK, it is never committed.

## Run

Saves: `files/gamedata/dev_hdd0/home/00000001/savedata/BLUS30443DEMONSS005`. To bring one from the PC:
`adb push <gamedata>/dev_hdd0/home/00000001/savedata/BLUS30443DEMONSS005 <files>/gamedata/dev_hdd0/home/00000001/savedata/`
with the game stopped (`adb shell am force-stop io.github.timboat.desrecomp`).
On Android 13 (the Thor) adb cannot write into the app's own folders ("remote fchown failed"): run the game once
(it makes and opens up the folders), stop it, push the save to `/sdcard/.desrecomp_stage/` and copy it in with the
phone's shell (`adb shell cp -r /sdcard/.desrecomp_stage/BLUS30443DEMONSS005 <files>/gamedata/dev_hdd0/home/00000001/savedata/`).
Move the game's own fresh save folder aside first if it made one. `push_game.sh` stages the game the same way:
adb push cannot make folders under Android/data there ("remote secure_mkdirs failed").

`android/android_main.cpp` does what `PLAY.bat` does: the environment (the drives under the
app's external files folder, the HDD1 cache wiped, the Vulkan renderer's settings), the logs in
`files/logs/last_run_out.txt` / `last_run_err.txt` (unbuffered), then the boot harness on
`files/game/PS3_GAME/USRDIR/EBOOT.elf`. Defaults: 30 fps, no movies (`PS3_NO_SAIL=1`: no FFmpeg on Android
yet), straight to the title screen (`DES_SKIP_INTRO=1`), full screen. `files/des.ini` (KEY=VALUE lines,
pushed by `push_game.sh` from `android/des.ini`) overrides any of them and the first screen's `files/launcher.ini`;
`KEY=` with nothing unsets one.
Every 10 s the game log and logcat (tag `DeS`) get the process's peak and current memory (`[mem] VmHWM`).

```sh
adb logcat -s DeS
adb shell cat /sdcard/Android/data/io.github.timboat.desrecomp/files/logs/last_run_err.txt
```

## What differs from the Linux build

- `project/CMakeLists.txt`: on `ANDROID`, a shared library named `main` (what SDLActivity loads) with
  `android/android_main.cpp`; the boot harness's `main` is compiled as `ds_boot_main`; hidden visibility;
  SDL2, libandroid and liblog; `-z max-page-size=16384`. The 64-byte code alignment applies as on Linux.
- `patches/ps3recomp-local.patch` (all `__ANDROID__`-guarded):
  - `boot_main.cpp`: the main guest thread gets its own 256 MB stack (as on macOS, without the run loop):
    SDL_main runs on a Java thread with a small stack.
  - `win32_compat.c`: thread affinity through `sched_setaffinity(pthread_gettid_np())` (bionic has
    `pthread_setaffinity_np` only from API 36).
  - `cellFiber.c`: no fibers (bionic has no ucontext routines); CreateFiber fails. Demon's Souls does not
    use libfiber.
  - `rsx_vulkan_backend.c`: BC1-3 (DXT) textures when the device can sample those three formats, even if
    it reports `textureCompressionBC` false (PowerVR); a Vulkan 1.1 instance on Android, and the device's
    vendor / device id and driver name / version string in the log (the driver line on Android only); the
    pipeline cache on disk and the direct one-call present (Performance, above).
  - The toolkit's CMake stops when glslang is missing on Android (the game would draw black).
- `timespec_get` needs API 29, the minimum here (`ANDROID_PLATFORM=29`).

## Known open points

- The aarch64 Linux signal / context code in `win32_compat.c` has never run; on Android its handlers sit
  behind ART's libsigchain, and the thread-park signal (`SIGRTMIN + 4`) may clash with one ART uses.
- SDL's window and event pump run on the vblank ticker thread, not SDL_main's.
- In the background the game waits (SDL blocks the thread that pumps its events) but its other threads
  keep their state; Android may still end the process if it needs the memory.
- The boss rush timer (image overlay) and its text lines are placed inside the letterboxed picture, not over the bars (since the window-shape work, NOTES fix 249).
- The compositor rotates every frame (preTransform IDENTITY); pre-rotating in the backend would save that.
- After SDL_main returns, the app's process stays (SDLActivity); `adb shell am force-stop` before a new run.
  For the same reason the first screen cannot restart the game with new choices: the app has to be closed.
