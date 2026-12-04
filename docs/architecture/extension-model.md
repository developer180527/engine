---
status: decided
---
# The Extension Model — Plugins, Kits, Add-ons, Providers

**How code that is not the engine attaches to the engine, and what each way
costs.**

There are four ways, along two independent axes. Three of them *extend* the
engine; the fourth *replaces* part of it.

> **What exists today**
>
> | | State |
> |---|---|
> | **Plugin** | built, in use — `src/plugins/`, `IEnginePlugin` |
> | **Kit** | built, in use — `include/engine/engine_api_table.h`, hot-reloaded `.so` |
> | **Provider** | **live** — `engine_audio_provider.h`, implemented by `src/audio/miniaudio_provider.cpp`, consumed by `audio_plugin.h`. Built both statically and as a standalone `.so` the conformance suite loads |
> | **Add-on** | **partly built.** `include/engine/addon_protocol.h` is the v1 **batch** protocol — invoke, framed result file, manifest, exit-code contract. Two speakers: `engine_module_probe` (driven by `tests/module_abi/`) and `engine_build`. The **live-link** direction (a tool streaming into a running editor) is still designed only |
> | **API registry** | **not built.** Designed here |
>
> The tier table and the swap recipe below are decisions. The unbuilt rows are
> intent, marked as such wherever they appear.
>
> Note what is NOT an Add-on: `engine_cook_worker`. It is a separate process for
> **blast containment** — Assimp may `SIGSEGV` — not for untrusted extension, and
> it ships in lockstep with the library that fork/exec's it, so protocol
> versioning and manifest discovery answer questions that cannot arise. Same
> mechanism, opposite purpose. [`tool-ecosystem.md`](tool-ecosystem.md) §8 keeps
> the reasoning.
>
> The Add-on row is deliberately split rather than flipped to "built". v1 covers
> one direction — the host launches a tool, the tool does one job, the tool exits
> — and that scoping is the design, not an omission: a persistent connection with
> incremental state shares nothing with a request/response frame, and
> [`tool-ecosystem.md`](tool-ecosystem.md) §10 records why pretending otherwise
> would produce a protocol serving neither.

---

## 2. Axis one — isolation

|  | **Plugin** | **Kit** | **Add-on** *(batch v1 built)* |
|---|---|---|---|
| Linkage | static, in the binary | dynamic `.so` | separate **process** |
| Boundary | C++ (`IEnginePlugin`) | C ABI table | IPC |
| Access | everything, internals included | only what the table exposes | only what the protocol exposes |
| Version tolerance | none — same build | **v1 Kit on a v5 engine** | protocol-versioned |
| Hot reload | no, rebuild the engine | **yes** | restart the process |
| A crash takes down | the engine | **the engine** | only itself |
| Latency | zero | ~ns per call | µs–ms, serialised |
| Per-frame work | yes | yes | **no** |
| Written by | the engine team | game teams, third parties | anyone, including untrusted |
| For | engine capability | reusable gameplay systems | tools |

Two things to pull out of that table.

**Kits do not protect the engine from crashes.** They are in-process. A null
deref in a Kit is a segfault in the game. What the C ABI buys is *version*
safety — a v1 Kit surviving to v5 — which is a completely different property
from *fault* safety. "Dynamically loaded behind a C ABI" sounds safe, and only
one kind of safe is true.

**That gap is the entire argument for Add-ons.** An asset importer parsing a
malformed FBX from the internet must not be able to kill the editor.
Out-of-process is the only real answer — and it is affordable precisely because
tools do not participate in the frame. An importer costing 40 ms of IPC round
trip is fine; a physics engine costing that is not.

> **The process boundary is affordable exactly where the frame boundary is not.**

### Choosing a tier

```
Does it run per-frame?
├─ no  ──────────────────► ADD-ON   (crash-proof, untrusted input, tools)
└─ yes
   ├─ does it need engine internals? ──► PLUGIN (ships with the engine)
   └─ no ──────────────────────────────► KIT    (hot-reload, version-stable)
```

---

## 3. Axis two — direction

Consider the audio provider. It is a dynamic `.so` behind a C ABI — Kit-shaped
by isolation. It is not a Kit, and calling it one confuses the model:

- **A Kit consumes.** The engine publishes a table; the Kit calls into it. *The
  Kit depends on the engine.*
- **A Provider implements.** The provider publishes a table; the **engine** calls
  into it. *The engine depends on the provider* — and the provider, ideally, does
  not know the engine exists.

Same isolation tier, opposite direction, and the ABI rules apply for **opposite
reasons**:

| | frozen layout protects |
|---|---|
| Kit table | old *consumers* against new engines |
| Provider table | old *engines* against new implementations |

> **Plugins, Kits and Add-ons extend the engine. Providers replace parts of it.**

The axes genuinely cross. An out-of-process provider is coherent — a heavyweight
offline path tracer for audio or lighting bakes, IPC-connected, allowed to crash.
It simply cannot be anything on the frame path.

---

## 6. The rules, in one place

Everything crossing a dynamic boundary — Kit table, provider table, registered
table, Add-on protocol:

- **Fixed-width types only.** No `bool`, no `size_t`, no plain `enum`, no
  bitfields, no `long`.
- **No C++ types cross.** No `std::`, no references, no virtuals, no templates.
- **`structSize` on every struct**, set by the producer, checked by the consumer.
- **Append-only.** Never reorder, never resize, never repurpose a field.
- **Version with `>=`**, never `==`. Host must satisfy module, not equal it.
- **No exception or panic may escape any function.** In Rust: `panic = "abort"`
  or `catch_unwind` at every entry point.
- **Absence is normal.** Missing capability returns a clean refusal
  (`E_UNSUPPORTED`, `NULL`) and the caller degrades. It is not an error to abort
  on.
- **Freeze offsets in a test**, not only sizes in a static assert. Sizes catch a
  growth; only offsets catch a reorder, and a reorder breaks everything while
  every static assert still passes.

### How a text protocol satisfies these

The Add-on protocol carries no structs, so half the list above has nothing to
bind to. It is listed here anyway because the *reasons* transfer, and the
substitutions are what make that visible rather than assumed:

| Struct rule | Its text equivalent in `addon_protocol.h` |
|---|---|
| fixed-width types | line-oriented ASCII records; no binary layout to disagree about |
| `structSize` | the `END` trailer's **line count and digest** — a body is valid only if it is entirely present |
| append-only | reserved keys (`VERDICT`, `ERROR`) never change meaning; a tool adds new record keys and old readers ignore them |
| version with `>=` | **`==`, deliberately.** A reader that does not know the version must refuse, because the failure mode of guessing is reading a partial body as a complete one — silent, not loud |
| no exception may escape | exit status says whether the tool *ran*, never what it decided; a crash is a distinct, visible outcome |
| absence is normal | a refusal is a *successful* probe of a bad input, reported as a record, at exit 0 |
| freeze offsets in a test | two independent implementations of the frame — C++ writer, Rust reader — that must agree on bytes |

The one genuine inversion is `>=` becoming `==`, and it is worth stating why the
rule flips rather than quietly not applying. A Kit table tolerates an unknown
newer host because the *host* is the one reading, and it reads only fields it
knows are there. A frame is read whole: a reader that tolerated an unknown
version would have to guess where the body ends, and guessing wrong produces a
truncated result that parses — which is precisely the failure the trailer exists
to make impossible.
