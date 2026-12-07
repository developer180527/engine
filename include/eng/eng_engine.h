/* UNSTABLE (0.x): see eng_base.h.
 *
 * eng_engine.h: create the engine and advance it. Your program owns the loop:
 * engStep does one frame and returns. Gathering OS events is yours
 * (engPumpEvents), and it never waits for a window to come back from being
 * minimised. Whether it sleeps to pace frames is EngPacing. */
#ifndef ENG_ENGINE_H
#define ENG_ENGINE_H
#include "eng_base.h"

ENG_EXTERN_C_BEGIN

typedef struct EngModuleDesc EngModuleDesc; /* eng_module.h */

/* Picks a provider for a kind, overriding the project file.
 * Nested in EngEngineDesc as an array, so it can never grow. */
typedef struct EngProviderChoice {
    const char* kind;  /* "renderer", "physics", "audio", ... */
    const char* name;  /* "forward-bgfx", "jolt", "none", ... Unknown: refused by name. */
    uint64_t reserved[2]; /* must be zero */
} EngProviderChoice;

typedef uint32_t EngPacing;
enum {
    ENG_PACING_ENGINE = 0, /* engStep sleeps to hold the display's refresh
                              rate; while the window cannot be seen it
                              waits for events or the next simulation step */
    ENG_PACING_HOST = 1    /* engStep never sleeps: a display link, rAF or a
                              host toolkit decides when a frame happens */
};

typedef uint32_t EngLogLevel;
enum {
    ENG_LOG_TRACE = 0, ENG_LOG_DEBUG, ENG_LOG_INFO,
    ENG_LOG_SUCCESS, ENG_LOG_WARN, ENG_LOG_ERROR
};
typedef void (*EngLogFn)(void* user, EngLogLevel level,
                         const char* category, const char* message);
/* A line in the engine's log, under category ("AI", "FPSKit"): filtered,
 * shown and written like the engine's own. Callable from anywhere, any
 * thread, with no engine or world. A NULL or empty category is "?"; a NULL
 * message logs nothing. ENG_LOG_TRACE is dropped unless the engine was built
 * with trace logging. */
ENG_API void engLog(EngLogLevel level, const char* category, const char* message);

typedef struct EngEngineDesc {
    uint32_t struct_size;
    uint32_t api_version;       /* set to ENG_API_VERSION; 0 is refused */
    const char* app_name;       /* NULL: "engine" */
    const char* project_path;   /* NULL: code-first, no project file needed.
                                   Set: the project's cooked main scene is
                                   loaded and simulated, as engine_player does;
                                   a missing project.json or cooked scene is
                                   refused by name. */
    const EngProviderChoice* providers;
    uint32_t provider_count;
    EngPacing pacing;
    /* Kits linked into this program (eng_module.h), called back in this
     * order. iOS, consoles and the web can only use this path. Each entry
     * must outlive the engine; a NULL entry, a duplicate name or a module
     * that needs services is refused by name. */
    const EngModuleDesc* const* modules;
    uint32_t module_count;
    uint32_t reserved0;         /* must be zero */
    EngLogFn log_fn;            /* NULL: the default sink. Not implemented in
                                   this version: set, it is refused by name. */
    void* log_user;
} EngEngineDesc;

/* Refuses, by name, an unknown provider or a missing required module.
 *
 * The engine and its worlds are used on this thread only: from any other,
 * every call that takes one is ENG_ERROR_WRONG_THREAD and does nothing, reads
 * included. Callable from any thread: engCreateEngine, engLog, engGetProc,
 * engGetApiVersion and engGetLastErrorMessage. Memory a query gave this
 * thread may be read and written by its jobs until the batch ends. An engine
 * or world that has ended is ENG_ERROR_STALE_HANDLE. */
ENG_API EngResult engCreateEngine(const EngEngineDesc* desc, EngEngine** out);
/* NULL does nothing. ENG_ERROR_REFUSED (the engine stays, engGetLastErrorMessage says why) from a module's
 * callback, from inside engRun (quit, then destroy after it returns), from
 * inside a system, or with a query iteration open. */
ENG_API EngResult engDestroyEngine(EngEngine* engine);

/* ── The engine, from a kit ──
 * The engine a world is in, for code that was given only the world (a system).
 * A program's kits get the program's engine; the editor's get a stand-in for
 * it, which owns no window and whose engRequestQuit stops Play.
 *   A kit may ask about monitors and windows, change the window
 *   (engGetPrimaryWindow), cap the frame rate and request quit.
 *   The frame is the program's: from inside a frame, and always in the editor,
 *   engPumpEvents, engWaitEvents, engStep, engRun, engCreateWindow,
 *   engDestroyEngine, engCreateWorld and engDestroyWorld are
 *   ENG_ERROR_REFUSED. engNextEvent is the program's too: what a kit takes,
 *   the program never sees. The editor also refuses engSetFrameCap. */
ENG_API EngResult engGetWorldEngine(EngWorld* world, EngEngine** out);

/* False once engRequestQuit was called or the last automatic window closed. */
ENG_API EngBool engIsRunning(const EngEngine* engine);
ENG_API EngResult engRequestQuit(EngEngine* engine);

/* The folder the game writes to: saves, settings, logs, caches. Created when
 * missing. Never inside the game's package, which may be read-only or sealed
 * by a signature: a shipped game gets the platform's per-user folder (macOS
 * ~/Library/Application Support/<appId>, Windows %LOCALAPPDATA%\<company>\
 * <name>, Linux $XDG_DATA_HOME/<appId>), from project.json "build"; a game in
 * development gets <project>/.cache/user. UTF-8, '/'-separated on every OS,
 * with no trailing separator. *out_length is its length in bytes without the
 * terminator, whatever the capacity: up to capacity - 1 bytes are copied and
 * terminated. buffer may be NULL (capacity 0) to ask for the length.
 * ENG_ERROR_NOT_FOUND when the engine has no project; ENG_ERROR_UNSUPPORTED
 * when the OS gives no per-user folder or it cannot be made (the message says
 * which). */
ENG_API EngResult engGetUserDataDir(EngEngine* engine, char* buffer_or_null, uint32_t capacity,
                                    uint32_t* out_length);

/* OS events: gather them explicitly. Neither call exists on a platform whose
 * OS delivers events itself; there they return ENG_ERROR_UNSUPPORTED.
 * engWaitEvents waits up to timeout_seconds for an event, then gathers: 0 does
 * not wait; negative or infinite waits until an event arrives; NaN is
 * ENG_ERROR_INVALID_ARGUMENT. */
ENG_API EngResult engPumpEvents(EngEngine* engine);
ENG_API EngResult engWaitEvents(EngEngine* engine, double timeout_seconds);

typedef struct EngStepInfo {
    uint32_t struct_size;       /* set by the caller; written only up to this */
    uint32_t simulation_steps;  /* fixed steps run during this frame */
    uint64_t frame;
    double delta_seconds;
    float interpolation_alpha;
    uint32_t windows_presented; /* 0 when everything is minimised or hidden */
    double frame_rate;          /* engStep: the rate paced to, in frames a second,
                                   caps and rounding included; 0: no
                                   limit (vsync off, no cap), or headless */
    double next_frame_seconds;  /* engStep with ENG_PACING_HOST: the next frame is
                                   due this long from now. 0: due now, or the
                                   engine paces, or headless */
} EngStepInfo;

/* Caps the frame rate, from now on, instead of the project's graphics.maxFps
 * and unfocusedMaxFps. 0: no cap (unfocused_fps 0: the same as fps). With
 * vsync a cap is rounded down to the display's refresh divided by a whole
 * number, except that a cap within 0.2 % below such a rate is that rate (59.94
 * on 60 Hz is 60): EngStepInfo.frame_rate says which. Callable at any time, before the
 * first step too. NaN, infinite and negative are ENG_ERROR_INVALID_ARGUMENT. */
ENG_API EngResult engSetFrameCap(EngEngine* engine, double fps, double unfocused_fps);

/* One frame: fixed-step simulation, frame systems, then rendering. Events are
 * delivered by engPumpEvents and engWaitEvents only. With ENG_PACING_HOST it
 * never waits; with ENG_PACING_ENGINE it sleeps at the end of the frame, no
 * faster than about the display's refresh rate. Headless, ENG_PACING_ENGINE
 * paces to the simulation instead: a frame ends when the next step (1/60 s)
 * is due, so a loop of engStep runs the simulation in real time; to run it
 * faster than real time, use engStepWithDelta. While the
 * window cannot be seen, that sleep is a wait for OS events (they are held for
 * your next pump, none is lost) or for the next simulation step. While the
 * window cannot be shown (minimised)
 * the simulation still steps and only rendering is skipped (DR-0030). A frame
 * that would show the last picture again (the simulation did not step and
 * nothing the picture shows changed: no marked write to a drawn component, no
 * UI frame built, no asset or window change) is not drawn or presented
 * (windows_presented 0); ENG_PACING_ENGINE then waits for OS events instead
 * of a refresh, and ENG_PACING_HOST's next_frame_seconds says when a frame is
 * next due. A still screen is still drawn once a second. Without
 * a window the first step starts the engine headless. out may be NULL. */
ENG_API EngResult engStep(EngEngine* engine, EngStepInfo* out);
/* Both are ENG_ERROR_REFUSED from inside a system or with a query iteration
 * open (engQueryEnd it first). */
/* The same, with your own clock: tests, tools, offline capture. */
ENG_API EngResult engStepWithDelta(EngEngine* engine, double delta_seconds,
                                   EngStepInfo* out);

/* Convenience: pump, frame_fn, step, until quit. It blocks, so it returns
 * ENG_ERROR_UNSUPPORTED where a loop may not block (web, iOS): call engStep
 * from requestAnimationFrame or a display link there. Not re-entrant: a nested
 * engRun is ENG_ERROR_REFUSED. */
typedef void (*EngFrameFn)(void* user, EngEngine* engine);
ENG_API EngResult engRun(EngEngine* engine, EngFrameFn frame_fn, void* user);

/* ── Jobs: the engine's one worker pool (src/core/jobs) ──
 * Process-wide, as the pool is: no engine or world, callable from any thread,
 * inside a job or a system too. With no pool (a headless tool, before the
 * engine starts, during its shutdown) the calling thread does the work. The
 * kit ABI's EngineApiJobsV1 is the same three calls.
 *
 * Threads that run jobs, the calling thread among them: at least 1. */
ENG_API uint32_t engGetWorkerCount(void);
/* fn over [0, count), in ranges of at most `grain` items (0: the engine
 * chooses), on the pool and on the calling thread, which helps; returns when
 * every range is done. count 0 does nothing. fn must not throw: a throw out of
 * a job ends the process. NULL fn is ENG_ERROR_INVALID_ARGUMENT. */
typedef void (*EngParallelFn)(void* user, uint32_t begin, uint32_t end);
ENG_API EngResult engParallelFor(uint32_t count, uint32_t grain, EngParallelFn fn, void* user);
/* fn on the main thread at its next pump, the start of a frame: for what only
 * that thread may do (a window, the GPU). On the main thread with no pool it
 * runs at once; from any other thread it always waits for the pump. NULL fn is
 * ENG_ERROR_INVALID_ARGUMENT. */
typedef void (*EngMainFn)(void* user);
ENG_API EngResult engRunOnMain(EngMainFn fn, void* user);

/* Not implemented yet, so not declared here: engAlloc, engFree,
 * engFrameAlloc, engSetCrashAnnotation (docs/plans/engine-api-draft). */

ENG_EXTERN_C_END
#endif /* ENG_ENGINE_H */
