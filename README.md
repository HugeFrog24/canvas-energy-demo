# canvas-energy-demo

A deliberately tiny [Canvas](https://github.com/skyprotocol/Canvas-Open-Source)
mod for **Sky: Children of the Light** that does one thing: **read and change
your energy.** It exists as a learning template. One commented `main.cpp`, no
framework, no backend/frontend split.

<img src="screenshot-demo.jpg" width="240" alt="The Energy Demo panel running in Canvas">


## What it shows

The smallest complete path a Canvas mod takes:

1. **Entry points:** `InitLate()` (resolve game functions) and `Start()`
   (hand Canvas a per frame UI callback). Both `extern "C"`.
2. **Getting the `Game` pointer:** hook the engine's per frame `GameFrame`
   function. Its first argument is `Game*`, the root of every pointer chain.
3. **Reading game memory:** walk `Game` to `AvatarBarn` to `Avatar` to the
   energy struct, calling one engine function (`findLocalAvatar`) on the way.
4. **Decoding the value:** the current energy float is XOR'd with the low 32
   bits of its own address. XOR to recover it on read, XOR again to write.
5. **A small ImGui panel:** live value, a slider, refill and drain buttons, an
   "always full" toggle.
6. **Honest failure messages:** the panel says *why* it's idle. Either a stale
   pattern after a Sky update (`g_scanError`), or our frame hook never firing
   because another mod took it (`g_frameCount == 0`). See "Run alongside other
   mods?" below.

Read `main.cpp` top to bottom. It's ordered to be read that way.

## Build

Needs the Android NDK. This was set up against r29 (`29.0.14206865`), the same
one the full mod uses. From the repo root:

```sh
NDK="$HOME/AppData/Local/Android/Sdk/ndk/29.0.14206865"   # adjust to yours
cmake -B build -S . \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=26
cmake --build build
```

Output: `build/libenergydemo.so`, with `config.json` embedded as a `.config` ELF
section. Drop it into Canvas's mod folder. (Canvas also reads an optional
`.icon` section for the thumbnail in the mod list. This template omits it.)

## Layout

```
main.cpp                  the whole mod (the only file you write)
config.json               metadata Canvas reads from the .so
CMakeLists.txt
src/                       everything vendored from Canvas:
  libciphered.so             prebuilt Canvas SDK (ImGui, hooks), the link target
  includes/                  Canvas + ImGui headers (symbols resolve at load)
  Utils/artpatch/            patch helpers Cipher.h depends on
```

> The vendored `Cipher.h` hardcodes `#include "../../Utils/artpatch/..."`, so
> `src/includes/` and `src/Utils/` must keep their relative positions. Don't
> flatten those. Only `main.cpp` lives at the root.

## Run alongside other mods?

**Disable other Canvas mods first.** This template hooks the game's per frame
`GameFrame` function to capture the `Game` pointer. Canvas chains hooks when two
mods hook the same address, but that chain doesn't reliably reach a mod that
loads late. So if a bigger mod (one that also hooks `GameFrame`, say) is already
loaded, our hook never fires and the panel shows *"Our per frame hook never
fired."* Making two mods share one per frame hook is advanced and specific to
shadowhook. A learning template deliberately doesn't attempt it.

## Caveats

* **Offsets and patterns are specific to the game version** (Sky 0.33.5, build
  390271). If Sky updates and energy stops working, the constants at the top of
  `main.cpp` are what you find again. The panel will then say "Setup failed."
* Single ABI: **arm64-v8a** only, same as Canvas itself.
* Learning code. Minimal error handling, no settings persistence.
