# Hardware validation

Everything in the engine has been verified on software rasterisers only (Mesa lavapipe for Vulkan, WARP for D3D12). `ignis_hwcheck` runs the
checks that matter on a real GPU in one command and writes a report you can paste back. On a software adapter it says so in the first line: such
a run only proves the tool works.

## Quick start

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target ignis_hwcheck
./build/ignis_hwcheck --report hwcheck_report.txt                 # all available backends, ~2 minutes
./build/ignis_hwcheck --api vulkan --quick --report-only          # fast pass; image differences never fail
```

On Windows use `build\Release\ignis_hwcheck.exe` (Direct3D 12 needs a driver with shader model 6.0, which every current one has). A Windows build has D3D12, and Vulkan too when `dxc` is found (the Vulkan SDK, or `-DIGNIS_DXC_DIR=folder`; CI and
the engine download use the pinned DXC release); `ignis_run` and the editor start on D3D12 there unless given `--api vulkan`. The Windows Vulkan path has been compiled and its CPU tests run in CI,
but it has never drawn a frame: please run `--api vulkan` too on Windows hardware. The report lands in the file
given by `--report`; paste its contents (and the output of `vulkaninfo --summary` / your GPU and driver version) back.

| Option | Meaning |
| --- | --- |
| `--api vulkan\|d3d12\|all` | backend(s) to test (default all that are built) |
| `--quick` | 20 frames per timing, one resolution (CI) |
| `--no-window` | skip the resize / minimise stress (needs a display) |
| `--report-only` | image comparison differences are reported as WARN, never FAIL |
| `--update-golden` | rewrite `tests/golden/*.png` from this run (reference rasteriser only, see below) |

Exit code: 0 = every check PASS / WARN / SKIP, 1 = a FAIL, 77 = no usable device.

## What is checked

| Check | What it proves | Pass criteria |
| --- | --- | --- |
| `render demo`, `render demo-fx`, `render gltf` | The scene renderer (PBR, shadows with PCSS, SSAO, bloom, glTF textures) draws the same picture as the reference rasteriser | Frames are downscaled 4x and compared with `tests/golden/*.png`: PASS mean difference <= 2/255 and <= 1% of pixels off by more than 32; WARN up to 6 and 5%; FAIL beyond. Validation layer messages fail |
| `morph gpu vs cpu` | The compute-shader morph blend equals the CPU blend on this device | mean difference < 1, < 0.5% of pixels differ by more than 32 |
| `async compute` | Compute work on the async queue gives the same image as the same work on the graphics queue, and what the queue topology is (dedicated family / second queue / shared) | mean difference < 0.5. The timings (compute queue vs graphics queue) are reported: a speed-up needs a dedicated or second queue |
| `perf` | ms per frame and submit-time percentiles at 960x540 and 1920x1080 | INFO only: record these as the baseline for the card |
| `window resize/minimise stress` | A window resized every 7 frames (including 1-8 pixel and 2000+ pixel sizes) and iconified repeatedly never throws, never trips validation and ends at the requested size | needs a display; the number of minimises the window system honoured is reported |
| `device removed` (D3D12) | After `ID3D12Device5::RemoveDevice()` frames fail with an error in bounded time and teardown does not crash | the engine does **not** recover from a lost device: it stops with the error |

### Reading the report

* `WARN` on an image check with a real GPU usually means a rounding or filtering difference: look at the numbers, they are the baseline.
  A `FAIL` means a visible difference: send the report (and, if you can, `ignis_run --headless` screenshots of the scene).
* The async check prints the compute mode of the device. `shared single queue` (some integrated GPUs, lavapipe) cannot overlap work; the
  `separate-queue` and `dedicated` paths are exactly the ones that never ran on hardware before.

## Audio output

`ignis_audiocheck` opens the default playback device and plays a 440 Hz tone on the left, then the right, then the centre (listen that the sides are the right way round; `--silent`
plays at zero volume), and checks that the device calls back, pulls audio at real-time pace and that no callback took longer than two buffers. Exit 77 = no device. CI runs it with
`SDL_AUDIODRIVER=dummy`, which proves the pacing logic but not any hardware. Also worth doing by hand on a real machine:
`ignis_run --scene samples/assets/audio_scene.json --fly` (a windowed run opens the device: balls bouncing on a floor, a looping source and a reverb zone), then
`--binaural` with headphones.

## Reference images

`tests/golden/*.png` (240x135) come from Mesa lavapipe at 960x540 and are regenerated with
`ignis_hwcheck --api vulkan --update-golden --no-window` on a lavapipe machine. Never regenerate them on a real GPU: they are the reference the GPU is
compared with. CI runs the Vulkan comparison on lavapipe (differences there are bugs) and the D3D12 one on WARP in report-only mode.

## Manual procedures (cannot be automated portably)

**Vulkan device lost.** There is no portable way to inject it, and the engine does not recover from it: a `VK_ERROR_DEVICE_LOST` makes the frame throw a
`std::runtime_error` naming the failing call, and the sample / editor stops. To confirm this on your machine while `ignis_run --fly` runs:

* Windows: trigger a driver reset (Win+Ctrl+Shift+B) or, with a test build of the driver, a TDR (`dxcap` / the Graphics Tools "TDR test"). Expected: the window closes with an error message on stderr, no hang, no crash dump from the engine itself.
* Linux: `echo 1 > /sys/kernel/debug/dri/0/amdgpu_gpu_recover` (AMD, root) or the vendor's reset tool. Expected: same.

Report what happened (message, time to exit). Recovery (recreating the device and all resources) is not implemented.

**Multi-monitor / HiDPI / refresh-rate changes** are also untested: drag the editor between monitors with different scale factors and report whether the
viewport stays crisp and the swapchain follows.

## Checklist for a full pass on a new machine

1. `vulkaninfo --summary` / Settings > Display > Advanced: note GPU, driver version, OS.
2. `ignis_hwcheck` (windowed, validation layers installed if possible): paste the report.
3. `ignis_editor`: import `samples/assets/valley.gltf`, press F5 on the physics demo scene, preview an animation clip, resize the window, switch between Vulkan and D3D12 (`--api`): note anything that flickers, tears or stalls.
4. `bench_physics`: paste the output (CPU only, but records the machine).
5. Run `ignis_hwcheck` once more with the laptop on battery / power saver if relevant: the perf numbers change a lot.
