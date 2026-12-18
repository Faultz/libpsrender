# libpsrender

An in-game overlay renderer for PS4 (Gnm) and PS5 (Agc). Load it into a game as a PRX, and it
draws ImGui (or your own GPU work) on top of the game's frame. It comes with **libpsutil**, a
utility library for hooking, memory, pads, files, networking, threads and logging.

- **One API on both consoles.** `psrender::renderer` picks the Gnm or Agc backend at compile time.
- **No tearing or flicker.** On PS4 the overlay goes into the game's own flip submit, so the GPU
  draws it after the game's frame and before that frame flips, with vsync on or off.
- **Finds the game's render target by itself.** It reads the game's PM4 command stream instead of
  relying on firmware-specific struct offsets.
- **Late injection is fine.** The module can load after the game has set up video out.

## Repository layout

| Path | What it is |
| --- | --- |
| `libpsrender/` | The renderer: Gnm/Agc backends, hooks, PM4 scanning, ImGui backends and shaders |
| `libpsutil/` | Utility library (hooking, memory and allocators, pad, files, HTTP, sockets, audio, threads, logger). Git submodule of [Faultz/libpsutil](https://github.com/Faultz/libpsutil) |
| `sample/` | A minimal PRX that shows an ImGui window over a game |
| `dependencies/` | fmtlib, minhook (Orbis port) and StubMaker (stub libraries for system PRXs that have no SDK stubs) |
| `docs/libpsutil/` | Per-module docs for libpsutil |
| `tools/` | `make_fself` (turns the built `.prx` into an `.sprx`) and `spoof_sprx_header.py` (sets the ELF ABI version byte) |

## Building

You need Visual Studio with the PS4 SDK (ORBIS platform) and/or the PS5 SDK (Prospero platform).

libpsutil is a submodule, so clone with `git clone --recursive https://github.com/Faultz/libpsrender.git`,
or run `git submodule update --init` in an existing clone.

1. Open `libpsrender.sln`.
2. Pick `Debug` or `Release`, then `ORBIS` (PS4) or `Prospero` (PS5).
3. Build the solution.

Outputs go to `<Platform>_<Configuration>/`, for example `Prospero_Release/`:
`libpsrender.a`, `libpsutil.a`, `fmtlib.a`, `libMinhook.a` and `sample.prx`. A post-build step
turns `sample.prx` into `sample.sprx` with `tools/make_fself`.

## Using it in your own PRX

Add these include paths to your project (see `sample/sample.vcxproj`):

```
dependencies/StubMaker/include
dependencies/minhook/libMinhook
dependencies/fmtlib/fmtlib
libpsutil/include
libpsrender/include
```

Then include `<libpsrender.h>`. It links `libpsrender.a`, `libpsutil.a` and their dependencies
through `#pragma comment(lib, ...)`, so you don't need to list them yourself.

### Minimal overlay

```cpp
#include <libpsrender.h>

extern "C" int __cdecl module_start(size_t, const void*)
{
    psutil::thread t([](void*) {
        if (MH_Initialize() != MH_OK)
            return;

        psrender::config cfg;
        cfg.features = psrender::imgui;
        cfg.on_frame = [](int flip_index) {
            auto& r = psrender::renderer::get();
            if (!r.begin_frame(flip_index))
                return;

            r.update_frame();

            if (ImGui::Begin("Hello"))
                ImGui::Text("%.1f FPS", ImGui::GetIO().Framerate);
            ImGui::End();

            r.end_frame();
        };

        psrender::renderer::get().init(cfg);
    }, "init");

    t.join();
    return SCE_OK;
}

extern "C" int __cdecl module_stop(size_t, const void*)
{
    psutil::thread t([](void*) {
        psutil::pad::finalize();            // stop pad callbacks before the ImGui backend goes away
        psrender::renderer::get().shutdown();
        MH_Uninitialize();
    }, "release");

    t.join();
    return SCE_OK;
}
```

`on_frame` runs once per game flip, on the game's flip thread. Keep it fast. For controller input
to ImGui, see how `sample/prx.cpp` copies pad data into the ImGui backend with `psutil::pad`.

### Features

Set these bits in `config::features`:

| Feature | Platforms | Effect |
| --- | --- | --- |
| `psrender::imgui` | PS4, PS5 | Set up ImGui and its renderer backend |
| `psrender::debug_overlay` | PS4, PS5 | Built-in debug overlay |
| `psrender::unlock_fps` | PS4, PS5 | Set the video-out flip rate to unlimited |
| `psrender::pm4_discovery` | PS4, PS5 | Find the render target from the game's command stream. On by default, so passing it changes nothing |
| `psrender::vsync` | PS4 | Force every flip to vsync |
| `psrender::legacy_videoout` | PS4 | Turn off PM4 discovery and use the older `SceVideoOutBuffers` struct offsets |

### Renderer API

| Call | Purpose |
| --- | --- |
| `init(cfg)` / `shutdown()` | Install or remove the hooks, and create or free the renderer's GPU resources |
| `begin_frame(i)` / `update_frame()` / `end_frame()` | Record one overlay frame. Call them from inside `on_frame` |
| `is_running()` | Whether the renderer is initialised |
| `display_size(w, h)` | Size of the game's render target |
| `create_texture(path, use_cache)` | Load a texture from a file path or URL |
| `garlic_allocator()` / `onion_allocator()` | The renderer's GPU memory pools, for your own rendering (see below) |
| `set_scanout_buffers(...)` | PS5 only. Give the renderer the game's scan-out buffers directly, for late injection when it can't find them by itself |
| `psrender::on_game_draw` | PS4 only. A callback for every draw the game records. Use it instead of hooking `sceGnmDraw*` yourself, because libpsrender already hooks those functions |

`config::on_load_fonts` lets you add fonts to the ImGui atlas while it is being built.

### GPU memory for custom rendering

If you draw your own geometry (your own shaders, vertex and index buffers, textures, render
targets), allocate it from the renderer's pools:

```cpp
auto& r = psrender::renderer::get();

// GPU-local memory: textures, render targets, shaders, and data the CPU writes once.
void* tex = r.garlic_allocator()->allocate(size, 256, "my texture");

// CPU-write / GPU-read memory: vertex, index and constant buffers you fill every frame.
void* vb = r.onion_allocator()->allocate(sizeof(vertex) * count, 16, "my vertices");

// Free it all before shutdown(), which releases the pools.
r.garlic_allocator()->free(tex);
r.onion_allocator()->free(vb);
```

On PS4, garlic is Garlic memory and onion is Onion memory. On PS5 they are `MTYPE_C` and
`MTYPE_C_SHARED`. Both functions return `nullptr` before `init()` succeeds and after `shutdown()`.
On Gnm there is also an overload that takes an `sce::Gnm::SizeAlign`, and on Agc one that takes
an `sce::Agc::SizeAlign`.

## How the overlay gets on screen

**PS4 (Gnm).** libpsrender hooks `sceGnmSubmitAndFlipCommandBuffers` and its `ForWorkload`
variant. Each frame it records the overlay into its own command buffer, then moves the game's
`prepareFlip` packet to the end of that buffer and submits everything in the game's own call. The
driver only accepts the flip packet as the last 64 dwords of the last command buffer in a submit,
so libpsrender checks for it there and nowhere else. If a submit can't be spliced, the game's
frame is flipped unchanged and the overlay goes in a separate submit.

**PS5 (Agc).** Agc submits carry no flip. libpsrender hooks `sceVideoOutSubmitFlip` and
`sceAgcDcbSetFlip`, submits the overlay, and holds the flip until the GPU has finished drawing it.

On both consoles the render target comes from the game's command stream, from the last colour
target bound before the flip. As a fallback it uses the buffers the game registered with video out.

## libpsutil

libpsutil can be used on its own. See [`docs/libpsutil/`](docs/libpsutil/) for:
[audio](docs/libpsutil/audio.md), [filesystem](docs/libpsutil/filesystem.md),
[hooking](docs/libpsutil/hooking.md), [http](docs/libpsutil/http.md),
[logger](docs/libpsutil/logger.md), [math](docs/libpsutil/math.md),
[memory](docs/libpsutil/memory.md), [memory allocators](docs/libpsutil/memory_allocators.md),
[pad](docs/libpsutil/pad.md), [patcher](docs/libpsutil/patcher.md),
[resolve](docs/libpsutil/resolve.md), [sockets](docs/libpsutil/sockets.md),
[string](docs/libpsutil/string.md) and [thread](docs/libpsutil/thread.md).

## Third-party code

- [Dear ImGui](https://github.com/ocornut/imgui)
- [fmt](https://github.com/fmtlib/fmt)
- [MinHook](https://github.com/TsudaKageyu/minhook) (Orbis port)
- [stb_image](https://github.com/nothings/stb)
- StubMaker (`dependencies/StubMaker`, see its own README and LICENSE)
