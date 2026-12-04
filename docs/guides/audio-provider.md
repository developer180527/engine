---
status: reference
---
# Audio Provider — implementing `EngineAudioProviderV1`

**Header:** `include/engine/engine_audio_provider.h`
**Conformance suite:** `tests/audio_conformance/` (Rust)

This is the contract a **replacement audio engine** implements: miniaudio (the
intended default), an FMOD or Wwise adapter, a Rust spatial engine, someone's
ray-traced audio experiment.

The engine calls it. The provider calls back **only** through pointers the engine
handed it explicitly — `EngineAudioHostServices` and `EngineAudioStreamSource` —
never into engine globals, never by linking an engine symbol. That distinction is
what lets a provider be built by a different team, in a different language,
against a different engine version.

> **Status:** the seam is live. `src/audio/miniaudio_provider.cpp` implements
> this interface and `src/plugins/audio_plugin.h` consumes it — the engine's
> only remaining reference to miniaudio is the one line in
> `audio_host_services.h` that names the entry point.
>
> The **same source** builds twice: linked into the engine, and as a standalone
> `.so` (`engine_audio_miniaudio_module`) that the Rust suite dlopens. So the
> conformance lane tests the code the game actually runs, and the module's
> refusal to link against `engine_runtime` mechanically proves the provider is
> engine-independent.
>
> Two Rust reference points remain: `reference.rs` (a correct provider that
> makes no sound, so the suite has something known-good to validate itself
> against) and `run_playback`, which drives real WAV audio through decode,
> F_STREAM and pull-streaming.
>
> Not yet done: emitters are not driven from the scene — `updateEmitters` and
> `setListener` are implemented on both sides but the engine still plays sounds
> at fixed positions with the listener at the origin.

---

## 2. Implementing a provider

### 2.1 Export the entry point

Your module is a shared library exporting one symbol:

```c
const EngineAudioProviderV1* engineAudioProviderV1(void);
```

It returns a **static** table. The engine never frees it, and never unloads the
module while pointers into it are live.

### 2.2 Fill the table

Fourteen function pointers. **All are mandatory** — a null entry turns a missing
feature into a crash at first call, when `ENGINE_AUDIO_E_UNSUPPORTED` would have
been a clean refusal.

| Group | Functions |
|---|---|
| Lifecycle | `create`, `destroy`, `suspend` |
| Resources | `createSound`, `destroySound`, `createStream`, `findSound` |
| Playback | `play`, `stop` |
| Per-frame scene | `updateEmitters`, `setListener` |
| Acoustic scene | `setGeometry` |
| Passthrough | `setParam` |
| Diagnostics | `getStats` |

Set `version = ENGINE_AUDIO_PROVIDER_V` and
`structSize = sizeof(EngineAudioProviderV1)`.

### 2.3 The minimum viable provider

You can conform while doing almost nothing:

- `createSound` → `ENGINE_AUDIO_E_BAD_DATA` if you decode nothing
- `createStream` → `ENGINE_AUDIO_E_UNSUPPORTED` if you cannot pull
- `findSound` → `ENGINE_AUDIO_E_UNSUPPORTED` if you have no name registry
- `setGeometry` → `ENGINE_AUDIO_E_UNSUPPORTED` if you do no propagation
- `setParam` → ignore every hash
- `getStats` → report the device's real sample rate and `callbackOverruns = 0`

What you may **not** skip is the host services: allocate through
`services->alloc` and sample `services->nowNs` for `hostTimeNs`. The conformance
suite passes a counting implementation and asserts both, so "took the struct and
called `malloc`" is a detectable failure rather than a silent one.

`tests/audio_conformance/src/reference.rs` is exactly this.

### 2.4 Sound identity: bytes, a reader, or a name

Three ways to get an `EngineSoundId`, because providers differ in kind:

| Call | For | Who holds the data |
|---|---|---|
| `createSound(bytes, …)` | a cooked asset in memory | engine, until `destroySound` if `F_STREAM` |
| `createStream(src, …)` | audio in an archive, over the network, decrypted lazily | engine serves reads on demand |
| `findSound(nameHash, …)` | an event inside a loaded bank | provider |

`findSound` is what makes this interface expressible for **Wwise and FMOD at
all**. Those are event systems: a title ships banks and posts `Play_Gunshot`,
and the designer's graph decides what actually plays — layers, randomisation,
RTPCs. There is no buffer of gunshot bytes to hand over, and addressing content
by *name* is the only thing sample-based and event-based providers have in
common. Load the bank with `createSound(…, ENGINE_AUDIO_F_BANK, …)`; the
returned id owns the container, and `findSound` resolves the events inside it.

Hash names with **`engineAudioHashName`**, defined inline in the header. Engine
and provider each compile their own copy, so both must be the same function —
FNV-1a 64, pinned by literal in both `tests/audio_abi_check.c` and the Rust
suite. A divergence here produces no error at all: every lookup simply misses
and the sound never plays.

---

## 3. The call sequence

**At startup**

```
create(desc, services)      → void* self          (E_NO_DEVICE is normal!)
createSound(bytes, count, flags) → EngineSoundId  (per asset, game thread)
createStream(src, flags)    → EngineSoundId       (pull-based resources)
findSound(nameHash)         → EngineSoundId       (events inside a bank)
```

Copy `services` **by value** at `create`: the engine promises the services
outlive the instance, not that the pointer does.

**Every frame**

```
setListener(&listener)                       // camera pose
updateEmitters(array, count, stride)         // ONE call, everything that moved
play(&desc) / stop(voice, fadeMs)            // as gameplay demands
```

**Occasionally**

```
setGeometry(&geom)          // level load, door opens, wall destroyed
setParam(obj, hash, value)  // provider-specific control
suspend(self, 1|0)          // focus loss / OS interruption
```

**At shutdown**

```
destroySound(id) …
destroy(self)
```

### Batching is not optional

`updateEmitters` takes an **array** — and a **stride**. Walk it with the stride
the engine gave you, never with `sizeof(EngineAudioEmitterUpdate)`: a newer
engine may send WIDER rows, and indexing with your own struct size would read
every row after the first at the wrong offset, silently, with values that look
plausible. Ignore trailing bytes you do not recognise, and refuse a stride
smaller than your own view of the struct (that means the engine is older than
you are and the fields you expect are absent). A busy scene has hundreds of moving
emitters, and sending them as hundreds of calls is the per-object anti-pattern
this interface exists to avoid. Static emitters — ambience, machinery — send no
row at all; only what moved is in the array.

---

## 4. Constraints

### 4.1 Threading

Every function is called from the **game thread** (the engine's main/sim
thread). **Nothing is called from the audio thread.**

- The engine guarantees it will not call two functions concurrently for the
  same instance.
- **You** must guarantee none of them block on the audio thread. A mutex shared
  with your mixer turns a `play()` call into a frame hitch — a priority
  inversion that shows up as inexplicable stutter far from its cause.

`createSound` may block and decode; it is explicitly not real-time.

Two callbacks run the *other* way — the engine's `read` in
`EngineAudioStreamSource`, and everything in `EngineAudioHostServices`. Both are
called **by you**, and neither may be called from the audio thread: `read` can
block on a file, `alloc` can block on a lock, `parallelFor` waits for workers.
All three are deadline violations there.

Call `read` from your own streaming worker. The engine's implementation is safe
against concurrent calls for different sounds.

### 4.2 Real-time safety inside your callback

No locks, no allocation, no syscalls, no file I/O, no unbounded work. Decoding
and streaming belong off the real-time thread — on `parallelFor` for bulk work,
or on your own worker when you need tighter latency than the pool promises.

**The pool has no priority classes.** Decode work queues behind gameplay work.
That is fine for buffers of hundreds of milliseconds and a real constraint for
tight streaming; a private thread for *that specific case* is legitimate, and a
provider that needs one should say so in its documentation.

`callbackOverruns` in `getStats` is the number that matters: a missed deadline
is an audible click, and it is the only audio failure a player notices
instantly. The conformance suite asserts it stays zero under a 2,000-command
burst.

### 4.3 Buffer lifetime — the subtle one

`createSound` takes bytes, and how long you may hold them depends on the
`flags` IT WAS GIVEN — not on how the sound is later played:

- **`flags == 0`** (fully decoded) — decode during the call; the engine may free
  the buffer the moment you return.
- **`ENGINE_AUDIO_F_STREAM`** — you may read from the buffer for as long as the
  sound exists, so **the engine keeps it alive until `destroySound`**. Music is
  tens of megabytes; decoding it up front would cost more resident memory than
  the file does, and a memory-mapped file keeps it virtual.

F_STREAM used to be a PLAY-time flag, which made this contract unsatisfiable by
either side: you had to choose retain-or-decode during `createSound`, before any
`play()` said which, and the engine had to decide whether to keep the buffer
alive on the strength of a call that had not happened yet. Streaming is a
property of the resource, so it is decided where the resource is created.

A provider that cannot stream from memory may decode instead — correct, just
heavier. It must **not** retain a pointer it was not promised.

- **`createStream`** — no engine buffer at all. You call `read(offset, dst, n)`
  when you need bytes, so an archive, a network source or lazy decryption all
  work. `read` and its `userData` stay valid until `destroySound`.

`setGeometry`'s arrays are the opposite: copy or build your acceleration
structure during the call; they do not outlive it.

### 4.4 Stats is an out-parameter, so its size check runs backwards

For every other struct here the *producer* sets `structSize` and the consumer
adapts. `getStats` inverts that: the **engine** sets `outStats->structSize`, and
you write only the fields that fit inside it.

Skipping this check is a stack smash the day a provider is newer than the engine
calling it — and it is the one direction frozen layout cannot protect you from,
because the writer is the newer party.

### 4.5 ABI rules

- Fixed-width types only. No `bool`, no `size_t`, no plain `enum`.
- Structs are append-only and carry `structSize`.
- No C++ types cross the boundary.
- **No exception or panic may escape any function.** In Rust: `panic = "abort"`
  or `catch_unwind` at every entry. Unwinding out of the audio thread is the
  worst possible place to discover otherwise.

### 4.6 Failure is normal

`create` returning `ENGINE_AUDIO_E_NO_DEVICE` is an expected outcome, not an
error to abort on — dedicated servers and CI have no output device, and the
engine simply runs silent.

---

## 7. Sample-accurate scheduling

`EngineAudioPlayDesc::startSampleTime` is `0` for "as soon as possible", or an
absolute value on your clock (`getStats().samplesPlayed`).

Honour it by starting the voice at that exact sample *within* a buffer rather
than at the buffer boundary. Without it, a sound triggered mid-frame quantises
to the next callback — audible on rapid fire and anything rhythmic.

### It needs two numbers, not one

`samplesPlayed` alone cannot be scheduled against. The game thread polls
`getStats` and learns a sample *count*, but not **when** that count was true —
between you publishing it and the engine reading it, an arbitrary and variable
amount of time passed. Placing a future sound on the engine's timeline requires
mapping its clock onto yours, and one number is not a mapping.

So report **`hostTimeNs`** alongside it: `services->nowNs()`, read at the same
instant as `samplesPlayed`, adjacently, published together. Then:

```
samplesAtHostTime(t) ≈ samplesPlayed + (t - hostTimeNs) * sampleRate / 1e9
```

Two readings apart in time also give the **drift** between the clocks, which is
real — an audio device's crystal is not the host's, and over a few minutes they
separate by milliseconds.

Report `0` if you do not track it; the engine falls back to buffer-boundary
quantisation. Do not substitute a private `clock_gettime`: two monotonic clocks
share no epoch, and the conformance suite checks that `nowNs` was the source.

---
