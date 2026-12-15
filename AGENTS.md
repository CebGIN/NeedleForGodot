# NeedleForGodot — Agent Guide
!Important, this file should not be commited.
## Build

```bash
git submodule update --init --recursive   # required first time
scons -j$(nproc)
```

Output: `bin/linux/libneedle_for_godot.linux.template_debug.x86_64.so`
SCons also copies it to `demo/addons/needle_for_godot/bin/linux/`.

## External Dependencies (not built from source)

- `libneedle.so` — download from HuggingFace, place in `demo/addons/needle_for_godot/bin/linux/`
- `needle2.cact` (~14 MB) — model weights, place in `demo/addons/needle_for_godot/models/`

```bash
pip install cactus-needle
needle fetch --generation 2 --out ./demo/addons/needle_for_godot/bin/linux/
```

## Key Architecture

- `src/needle_agent.cpp` — single source file, all logic
- `libneedle/include/needle.h` — C API header for the external Needle engine
- Inheritance: `RefCounted` (not Node) — no scene tree integration needed
- **Per-instance library isolation**: each `NeedleAgent` copies `libneedle.so` to a temp path and `dlopen`s the copy, giving fully isolated state
- All function pointers are per-instance (not static globals)
- `complete()` runs synchronously — returns result dictionary directly
- For async use, wrap `complete()` in a `Thread` at the GDScript level

## Multi-Instance Support

Multiple `NeedleAgent` instances can coexist with independent:
- Model state
- Conversation history
- Tool definitions
- System prompts

Each instance costs ~16-18 MB of additional RSS. No `add_child()` needed — the object stays alive via GDScript reference.

## Gotchas

- **Empty tools = no-op**: `set_tools("")` is skipped intentionally — don't pass empty strings
- **kv_window/threads are immutable after load**: set them before `load_model()`
- **`complete()` is synchronous**: blocks the calling thread during inference (~0.1-0.3s typical). Use `Thread` for non-blocking UI.
- **Temp disk space**: each instance copies `libneedle.so` (~14 MB) to `/tmp/`, cleaned up on destruction
