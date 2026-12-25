# Which NVIDIA GPU takes which path, and what says so

Clipper asks the GPU and the driver what they can do; it never goes by a model's name. Every line below was also played through on a
stand-in driver (a `nvcuda.dll`, `nvcuvid.dll` and `nvEncodeAPI64.dll` that run the same kernels on the CPU, put a page nothing may
touch behind every buffer, and answer as the given GPU and driver would): the same 25 frames came out, byte for byte, wherever a blur finished.
None of it has run on these cards themselves.

| GPU (compute capability) | Kernels | Encoder | Notes |
|---|---|---|---|
| GTX 750 and older (5.0 and below) | none | - | "Blurring needs a GTX 900 series card or newer." |
| GTX 900 (5.2) | PTX, compiled by the driver | HEVC | |
| GTX 10 (6.1) | ready-made `sm_61` | HEVC | |
| Volta (7.0) | PTX | HEVC | |
| RTX 20, GTX 16 (7.5) | ready-made `sm_75` | HEVC, B-frames where the encoder reports them | |
| RTX 30 (8.6), A100 (8.0: PTX) | ready-made `sm_86` | HEVC with B-frames | |
| RTX 40 (8.9) | ready-made `sm_89` | HEVC, AV1 if asked for | |
| RTX 50 (12.0) | ready-made `sm_120` | HEVC, AV1 if asked for | |
| anything newer (12.1, 13.x) | PTX | as reported | |
| driver before 522.25 | - | - | "The NVIDIA driver is too old for blurring: update it to 522 or newer." |
| driver that won't take the ready-made code (CUDA 10.1 to 11.8) | PTX | as reported | the first blur waits for the driver to compile |

| When something isn't there | What happens |
|---|---|
| the shared searches' kernels, or no room for their list | one thread a block, as in the CPU copy of the engine |
| the word-wise streak copies' kernel | the byte-wise one |
| events that can be timed | the kernels as compiled, no time per kernel in the comment |
| the GPU's picture differs from the CPU's on the check scene (below 38 dB) | without the shared searches, the pair plans, the HUD's own handling or the word-wise streak copies, whichever makes it match; the comment says so |
| NVIDIA's decoder doesn't take the clip (HEVC on a GTX 970, 980, 980 Ti: those chips only encode it) | Windows' decoder. Not counted as a driver failure |
| the picture is bigger than the encoder takes (asked: `NV_ENC_CAPS_WIDTH_MAX`, `NV_ENC_CAPS_HEIGHT_MAX`) | a message with both sizes |
| the encoder says no (too many sessions open, for example) | tried again twice, nothing switched off |
| no graphics memory left | once more with Windows' decoder (NVIDIA's keeps its pictures there too), then a message that says to free some |
| a kernel or the driver fails in the middle of a blur | the half-made file is deleted and the clip starts again: one kernel at a time without the new searches, then the plainest kernels only, compiled by the driver. Three tries, then a message. Also when a copy or a wait is the first to report it; only error 2 counts as "no memory" |
| the driver hangs | nothing decoded or drawn for 5 minutes (15 before the first picture: it may be compiling): the process is ended and the clip starts again as above |
| laptops whose display hangs on the Intel or AMD chip | nothing special: blurring works through CUDA on the NVIDIA GPU, whichever GPU shows the desktop |

## Where it says so
- A cubin runs on its own major version from its minor version up, not on others; PTX runs on every later one:
  <https://docs.nvidia.com/cuda/archive/13.0.3/ampere-compatibility-guide/index.html>
- PTX ISA 6.4 came with CUDA 10.1 (driver r418) and has `sm_52`; 32-bit `atom.global` (the shared searches' `min.u32`, the lists'
  `add.u32`) needs `sm_11`: <https://docs.nvidia.com/cuda/archive/10.1/parallel-thread-execution/index.html>
- CUDA 10.1 needs driver 418.96 on Windows, CUDA 12.x 525 or newer: <https://docs.nvidia.com/cuda/archive/12.8.2/cuda-toolkit-release-notes/index.html>,
  <https://docs.nvidia.com/cuda/archive/13.0.3/cuda-toolkit-release-notes/index.html>
- NVENC API 12.0 (`src/nvEncodeAPI.h`) needs driver 522.25 on Windows: <https://docs.nvidia.com/video-technologies/video-codec-sdk/12.0/read-me/index.html>
- HEVC encoding from second-generation Maxwell on, HEVC B-frames from Turing on (not TU117), AV1 on Ada and later:
  <https://docs.nvidia.com/video-technologies/video-codec-sdk/12.2/nvenc-application-note/index.html>
- `cuDeviceGetName`, `cuDriverGetVersion`, `cuDeviceTotalMem_v2`, `cuMemAlloc_v2` and their error codes: `src/ffnvcodec/dynlink_cuda.h`.
  A failed `cuMemAlloc` returns `CUDA_ERROR_OUT_OF_MEMORY` (2) and allocates nothing; a module without code for the GPU
  returns 209, an image the driver doesn't take 200, 218 or 222.
