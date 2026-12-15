/* UNSTABLE (0.x): see eng_base.h. The seam for swapping renderers in
 * development, promised to no one outside; it changes with its version
 * (DR-0039, DR-0046).
 * It is a versioned C contract, not a frozen ABI (DR-0006 stands).
 *
 * eng_renderer.h: what a renderer implements, and what the engine gives it.
 *
 * THE ENGINE OWNS THE WORLD AND THE FRAME; A RENDERER OWNS EVERYTHING ON THE
 * GPU. This header names no graphics API, no GPU handle, no mesh layout and no
 * render pass. A renderer never writes the world.
 *
 *   selection    a renderer is a provider, chosen by name in project.json per
 *                target ("renderer": {"default": "forward-bgfx", "web": "web",
 *                "server": "none"}), declared in its manifest and resolved
 *                before the game runs (DR-0037). One renderer runs at a time.
 *   input        the world, read through this API (eng_world.h) during
 *                extract only, with change streams for what it keeps; and a
 *                frame packet with what every renderer shares: the views, the
 *                display transform, time, the debug lines.
 *   assets       the engine owns cooked CPU assets and their lifetime; the
 *                renderer acquires the bytes cooked for its profile, and owns
 *                what it uploads.
 *   output       surfaces the engine gives: the window, offscreen targets,
 *                and (with ENG_RENDERER_CAP_EDITOR) editor viewports. A
 *                renderer never creates a window.
 *   optional     picking, statistics, pixel capture and shader reload, each
 *                found by query_interface.
 *   UI           libgui's frames, as draw lists in the packet (contract 3):
 *                a game's HUD, and the editor's (contract 7).
 *
 * ── The frame ──
 *   extract   on the frame thread, after the frame's simulation steps and
 *             before the next. The ONLY time the renderer may call into the
 *             world. Return quickly: the engine's profiler reports its time.
 *   present   on the frame thread, after extract. Draws and presents what
 *             extract captured, or hands it to the renderer's own threads.
 *             The world may already be changing again; do not read it.
 * Exactly one present follows each extract. Two extracts in a row, or a
 * present with no extract before it, is ENG_ERROR_REFUSED.
 *
 * ── A frame that fails ──
 *   extract fails   there is no frame: no present follows. The next extract is
 *                   a new frame, and its packet names again the assets that
 *                   this one said were reloaded.
 *   present fails   INVALID_ARGUMENT, REFUSED and WRONG_THREAD did nothing: the
 *                   extracted frame still waits. Any other failure dropped it,
 *                   and the next call is extract.
 * Destroying or resizing a surface between extract and present is allowed: the
 * frame presents, without that surface's views (destroyed) or in either size.
 *
 * ── How long a pointer lasts ──
 *   create's desc, cache_dir, config_json    that call: copy what you keep
 *   its world, and its contents              until destroy returns, or set_world
 *                                            names another
 *   its host, and its contents               until destroy returns
 *   extract's packet and its arrays          that call: present must not read them
 *   create_surface's desc                    that call
 *   its native window and display            until destroy_surface returns
 *   an asset's bytes, profile and name       until every acquire of that asset
 *                                            has been released, whatever happens
 *                                            to the asset meanwhile
 *   what the renderer gives: the table, optional parts    forever (static)
 *
 * ── Assets that change or go ──
 * A reloaded or deleted asset is named once in a packet's reloaded_assets.
 * Acquire it again: ENG_OK with a new revision, or ENG_ERROR_NOT_FOUND when it
 * is gone. Bytes already held stay as they were until released. A missing
 * asset never fails a frame: draw without it, or with a stand-in.
 *
 * ── Rules for every function in a table here ──
 *   - Called on the frame thread: the thread that called create. Any other
 *     thread gets ENG_ERROR_WRONG_THREAD and changes nothing, last_error's
 *     reason included (two threads may not write it); query_interface gives
 *     it NULL, last_error gives it "", and destroy and destroy_surface do
 *     nothing. The host's functions are called on the frame thread too. The
 *     renderer may run its own
 *     threads, or use the engine's jobs, but must not block the frame thread
 *     past extract.
 *   - A struct with struct_size smaller than this version's, a reserved field
 *     that is not zero, or an unknown flag bit is ENG_ERROR_INVALID_ARGUMENT.
 *   - A surface that was destroyed is ENG_ERROR_STALE_HANDLE, and a new one
 *     never has its value while the renderer lives. Zero is never a surface.
 *   - Any other failure leaves a reason, by name, that last_error returns.
 *   - ENG_ERROR_DEVICE_LOST from any call means the renderer cannot go on:
 *     every later call but destroy returns it too. The engine then destroys
 *     it and decides, and says which: fall back to the null renderer, or stop.
 *   - Nothing unwinds out of a call: no exception, no panic.
 *
 * tests/renderer_conformance/ checks every rule above; each renderer passes
 * it (docs/contracts/renderer-provider.md). */
#ifndef ENG_RENDERER_H
#define ENG_RENDERER_H
#include "eng_base.h"
#include "eng_components.h" /* EngProjection */

ENG_EXTERN_C_BEGIN

/* The version this header describes. A renderer refuses a create desc whose
 * contract_version differs (ENG_ERROR_ABI_MISMATCH), naming both. */
#define ENG_RENDERER_CONTRACT_VERSION 9u   /* 2: asset ids carry their kind; the host finds by path.
                                             3: the packet carries UI draw lists.
                                             4: the host gives poses.
                                             5: a material samples a surface; a UI's clear colour.
                                             6: HDR windows; a view's output headroom.
                                             7: set_world; a UI samples a surface.
                                             8: the packet names the UIs that ended.
                                             9: the table says how many UIs a packet may carry */

/* ── What a renderer can do, reported in its table ──
 * They must agree with its manifest (the conformance suite checks): a
 * renderer built for server targets runs HEADLESS, and a manifest that lets
 * the editor run on it needs EDITOR. A project asking for what the chosen
 * renderer cannot do is refused at startup, by name. */
typedef uint32_t EngRendererCaps;
enum {
    ENG_RENDERER_CAP_WINDOW     = 1u << 0, /* draws into window surfaces */
    ENG_RENDERER_CAP_HEADLESS   = 1u << 1, /* runs with no display: offscreen surfaces, servers, tests */
    ENG_RENDERER_CAP_EDITOR     = 1u << 2, /* the editor runs on it: editor-viewport surfaces */
    ENG_RENDERER_CAP_HDR_OUTPUT = 1u << 3, /* makes HDR windows (ENG_SURFACE_F_HDR, below) */
    ENG_RENDERER_CAP_DEBUG_DRAW = 1u << 4, /* draws the packet's debug lines */
    ENG_RENDERER_CAP_UI         = 1u << 5, /* draws the packet's UI draw lists */
    ENG_RENDERER_CAP_SURFACE_TEXTURE = 1u << 6 /* a material may sample an offscreen surface (below) */
};

/* ── Surfaces: where views are drawn, made by the engine's request ── */
typedef uint32_t EngSurface;
typedef uint32_t EngSurfaceKind;
enum {
    ENG_SURFACE_WINDOW = 0,          /* needs ENG_RENDERER_CAP_WINDOW */
    ENG_SURFACE_OFFSCREEN = 1,       /* needs WINDOW or HEADLESS: tests, thumbnails, servers */
    ENG_SURFACE_EDITOR_VIEWPORT = 2  /* needs ENG_RENDERER_CAP_EDITOR: the editor's scene and game
                                      * views, drawn and sampled as an offscreen surface is */
};
/* A kind the renderer's caps do not include is ENG_ERROR_UNSUPPORTED.
 *
 * With CAP_SURFACE_TEXTURE a material's texture may be named
 * "engine://surface/<id>" (the id in decimal): the last picture presented
 * into that OFFSCREEN surface, sampled as sRGB colour, as a cooked colour
 * texture is. A world panel is this: its UI drawn into a surface, the surface
 * on a mesh. The picture a frame presents there is sampled from the next frame
 * on; before any, it is black. A window, a surface not alive, or a renderer
 * without the cap: the material's fallback. Resized or destroyed, a material
 * naming it is resolved again. */
typedef uint32_t EngSurfaceFlags;
enum {
    ENG_SURFACE_F_HDR = 1u << 0      /* an extended-range window (below) */
};
/* ENG_SURFACE_F_HDR, on a WINDOW only (else ENG_ERROR_INVALID_ARGUMENT): its
 * picture is extended linear sRGB, 1.0 SDR white and above it brighter, as
 * far as each view's output_headroom. Made or refused, never quietly SDR: a
 * renderer without CAP_HDR_OUTPUT, or a device or display that cannot show
 * it, is ENG_ERROR_UNSUPPORTED naming why, and the engine asks again without
 * the flag. A resize keeps it. */
typedef struct EngSurfaceDesc {
    uint32_t struct_size;
    EngSurfaceKind kind;
    uint32_t width;          /* pixels; neither may be 0 */
    uint32_t height;
    EngSurfaceFlags flags;
    uint32_t reserved;       /* must be zero */
    /* WINDOW only, else NULL: the platform's window (NSView or CAMetalLayer,
     * HWND, an X11 Window, a wl_surface, or the canvas's CSS selector on the
     * web) and, on X11 and Wayland, the display connection. */
    void* native_window;
    void* native_display;
} EngSurfaceDesc;

/* ── The frame packet: what the engine shares with every renderer ── */
typedef uint32_t EngToneMapper;
enum { ENG_TONE_MAPPER_NONE = 0, ENG_TONE_MAPPER_PBR_NEUTRAL = 1 };
typedef uint32_t EngViewFlags;
enum {
    ENG_VIEW_F_CLEAR = 1u << 0       /* clear to clear_color first */
};
/* One view to draw. Passed as an array, so it can never grow: its reserved
 * words are where a later version adds. The renderer builds its own
 * projection from the lens, in its own depth convention. */
typedef struct EngRenderView {
    EngEntity camera;        /* the entity it renders from, for its other components; 0: none */
    EngSurface surface;
    EngViewFlags flags;
    uint32_t viewport[4];    /* x, y, width, height in the surface's pixels; all 0: the whole surface */
    float view[16];          /* world to view, column-major; right-handed, looking down -Z */
    EngProjection projection;
    float fov_y_degrees;     /* perspective */
    float ortho_height;      /* orthographic: world units, top to bottom */
    float near_plane;
    float far_plane;
    float clear_color[4];    /* linear RGBA */
    float exposure;          /* linear gain, already resolved from the camera */
    EngToneMapper tone_mapper;
    EngAsset grade_lut;      /* applied after tone mapping, to display-encoded colour; 0: none */
    float output_headroom;   /* an HDR window's: the brightest its display shows now, in SDR whites
                              * (>= 1; 0 is 1); it moves with the screen's brightness, so each frame.
                              * Ignored on any other surface. Never negative or NaN */
    uint32_t reserved[3];    /* must be zero */
} EngRenderView;

/* One line for one frame. Passed as an array, so it can never grow. */
typedef struct EngDebugLine {
    EngVec3 from;
    EngVec3 to;
    EngVec3 color;           /* linear RGB, 0 to 1 */
    uint32_t reserved;       /* must be zero */
} EngDebugLine;

/* ── UI: libgui's frames, drawn over a surface (contract 3) ──
 * libgui's triangle form (libgui.h, "The triangle form"), handed on as it
 * is: a renderer ports libgui's mesh-path shader at one libgui render
 * contract and draws a list whose libgui_contract differs not at all, saying
 * so once. What it must agree with is libgui's (premultiplied blending,
 * sRGB-encoded colour into a UNORM target, top-left origin, bilinear clamped
 * sampling, no depth test, culling or scissor). */
typedef struct EngUiBatch {           /* libgui's LibguiBatch, byte for byte */
    uint64_t texture;                 /* kind 0: an atlas page's index; 1: an EngUiTexture's or EngUiSurfaceImage's id */
    uint32_t texture_kind;
    uint32_t first;                   /* indices, from its chunk's index_first */
    uint32_t count;
    uint32_t reserved;                /* zero */
} EngUiBatch;
typedef struct EngUiChunk {           /* libgui's LibguiMeshChunk */
    uint32_t vertex_first, vertex_count;   /* at most 65536: its indices fit 16 bits */
    uint32_t index_first, index_count;     /* indices count from vertex_first */
    uint32_t batch_first, batch_count;
} EngUiChunk;
typedef struct EngUiAtlasPage {       /* a glyph atlas page: size x size R8 */
    const uint8_t* r8;                /* NULL with size 0: a released slot, never drawn from */
    uint32_t size;
    uint32_t reserved;                /* zero */
    uint64_t version;                 /* moves when the pixels change: upload again */
} EngUiAtlasPage;
/* An image every UI may draw: RGBA8, sRGB-encoded, rows top first. An id is
 * never reused while the renderer lives, and its pixels never change; one no
 * longer listed is gone. */
typedef struct EngUiTexture {
    uint64_t id;                      /* never 0 */
    const void* rgba8;
    uint32_t width, height;
} EngUiTexture;
/* A UI image that is a surface's picture (contract 7): a batch of texture
 * kind 1 naming `id` draws the OFFSCREEN or EDITOR_VIEWPORT `surface`, its
 * picture as this frame's views and the UIs listed before drew it, else its
 * last at its size; black before any (a resize starts it again). Sampled as sRGB-encoded colour, as an EngUiTexture is. It is how
 * the editor shows its scene and game views, and how a HUD shows a surface (a
 * minimap). Its id is never 0 and no EngUiTexture's in the same packet; its
 * surface is alive and not a window, and no UI shows it over that surface.
 * Passed as an array, so it can never grow. */
typedef struct EngUiSurfaceImage {
    uint64_t id;
    EngSurface surface;
    uint32_t reserved;                /* zero */
} EngUiSurfaceImage;
/* One UI, drawn over its surface after every view of the frame drew there,
 * in the order listed. Its arrays, like every packet array, live during
 * extract only. */
typedef struct EngUiDrawList {
    EngSurface surface;
    uint32_t ui;                      /* which UI, the same each frame: what is kept for it (its
                                       * atlases) stays until the packet names it in ended_uis */
    uint32_t libgui_contract;         /* libgui_contract_version() of the library that built it */
    uint32_t vertex_stride;           /* bytes: libgui_vertex_stride() */
    float width, height;              /* logical units (LibguiGlobals) */
    float scale;                      /* pixels per logical unit */
    uint32_t vertex_count, index_count, batch_count, chunk_count, atlas_page_count;
    const void* vertices;
    const uint32_t* indices;
    const EngUiBatch* batches;
    const EngUiChunk* chunks;
    const EngUiAtlasPage* atlas_pages;
    /* sRGB-encoded RGBA, each in [0,1]: what its surface is cleared to first
     * when no view drew there this frame (a panel's background, or the screen
     * under a title UI). */
    float clear_color[4];
} EngUiDrawList;

typedef struct EngFramePacket {
    uint32_t struct_size;
    uint32_t view_count;     /* 0 is a frame that draws nothing */
    uint64_t frame_index;    /* one more than the last packet's */
    double time_seconds;     /* the simulation's clock */
    const EngRenderView* views;
    const EngDebugLine* debug_lines;   /* drawn only with CAP_DEBUG_DRAW */
    const EngAsset* reloaded_assets;   /* changed or deleted since the last packet: acquire them again */
    uint32_t debug_line_count;
    uint32_t reloaded_asset_count;
    float interpolation_alpha;         /* 0 to 1, between the last two fixed steps */
    uint32_t reserved;                 /* must be zero */
    /* Drawn only with CAP_UI. Every image the lists may draw is listed. */
    const EngUiDrawList* uis;
    const EngUiTexture* ui_images;
    uint32_t ui_count;
    uint32_t ui_image_count;
    /* Drawn only with CAP_UI (contract 7). */
    const EngUiSurfaceImage* ui_surface_images;
    uint32_t ui_surface_image_count;
    uint32_t reserved2;                /* must be zero */
    /* The UIs ended since the last packet (contract 8), by EngUiDrawList.ui:
     * what the renderer keeps for each goes now. A UI absent from `uis` is
     * only not drawn this frame, and keeps what it has: a panel redrawn when
     * it changes is drawn in some frames and not others. An ended id is never
     * in this packet's `uis` nor twice in this list, and the engine never
     * uses it again; one the renderer never saw is no error. */
    const uint32_t* ended_uis;
    uint32_t ended_ui_count;
    uint32_t reserved3;                /* must be zero */
} EngFramePacket;

typedef struct EngPresentInfo {
    uint32_t struct_size;    /* set by the engine */
    EngBool presented;       /* a frame reached a window: the engine's pacing counts it */
    uint64_t gpu_time_ns;    /* the last finished frame's GPU time; 0: not known */
} EngPresentInfo;

/* ── Assets: the engine's CPU bytes, cooked for the renderer's profile ── */
typedef uint32_t EngAssetKind;
enum {
    ENG_ASSET_KIND_MESH = 0,
    ENG_ASSET_KIND_TEXTURE = 1,
    ENG_ASSET_KIND_MATERIAL = 2,
    ENG_ASSET_KIND_SKELETON = 3,
    ENG_ASSET_KIND_OTHER = 4
};
/* An asset's id names its kind: the top 4 bits are its EngAssetKind, the low
 * 28 the engine's id for it among that kind (EngMeshRenderer.mesh is a mesh's,
 * .material_override a material's). A mesh's id is its own, kind 0. 0 is none. */
#define ENG_ASSET_KIND_SHIFT 28u
#define ENG_ASSET_ID_MASK 0x0FFFFFFFu
#define ENG_ASSET(kind, id) ((EngAsset)(((uint32_t)(kind) << ENG_ASSET_KIND_SHIFT) | ((uint32_t)(id) & ENG_ASSET_ID_MASK)))
#define ENG_ASSET_KIND_OF(asset) ((EngAssetKind)((uint32_t)(asset) >> ENG_ASSET_KIND_SHIFT))
#define ENG_ASSET_ID_OF(asset) ((uint32_t)(asset) & ENG_ASSET_ID_MASK)

typedef struct EngAssetBytes {
    uint32_t struct_size;    /* set by the renderer */
    EngAssetKind kind;
    uint64_t size;
    const void* bytes;       /* until every acquire of the asset is released */
    uint32_t revision;       /* bumps each time the asset is reloaded */
    uint32_t reserved;
    const char* profile;     /* the cook profile they were made for: one the renderer declared */
    const char* name;        /* the asset's path, for messages */
} EngAssetBytes;

/* What the engine gives a renderer, besides the world. Valid until destroy. */
typedef struct EngRendererHost {
    uint32_t struct_size;
    uint32_t reserved;
    void* user;              /* passed back to each function */
    /* Never blocks. ENG_NOT_READY while it loads (ask again next frame);
     * ENG_ERROR_NOT_FOUND for no such asset. ENG_OK: hold the bytes, and each
     * acquire needs its release. */
    EngResult (*acquire_asset)(void* user, EngAsset asset, EngAssetBytes* out);
    void (*release_asset)(void* user, EngAsset asset);   /* undoes one acquire */
    /* The asset a cooked asset's bytes name by path (a mesh's material's
     * texture: its cooked path), of that kind, to acquire. In engine-cooked a
     * mesh names its textures by basename, beside it: the path is the
     * directory of the mesh's EngAssetBytes.name joined to that basename.
     * Never blocks, and finding is not acquiring. ENG_ERROR_NOT_FOUND for no
     * such asset. */
    EngResult (*find_asset)(void* user, EngAssetKind kind, const char* path, EngAsset* out);
    /* The pose a skinned mesh's entity is drawn in this frame: the engine
     * animates, every renderer only skins (DR-0039). *matrices is the bone
     * palette, *bone_count matrices of the whole skeleton, each laid out as
     * EngRenderView's view, taking the mesh's bind pose to its posed place
     * in the entity's space; a vertex's joint indices name bones of it, after
     * its range's bone map (engine-cooked). During extract only, and valid
     * until extract returns: ENG_ERROR_REFUSED outside it. ENG_ERROR_NOT_FOUND
     * for an entity with no pose: drawn in its bind pose. */
    EngResult (*get_pose)(void* user, EngEntity entity, const float** matrices, uint32_t* bone_count);
} EngRendererHost;

typedef struct EngRendererCreateDesc {
    uint32_t struct_size;
    uint32_t contract_version;     /* ENG_RENDERER_CONTRACT_VERSION the engine speaks */
    EngWorld* world;               /* read during extract only, never written */
    const EngRendererHost* host;
    const char* cache_dir;         /* the renderer may keep its caches here; NULL: none */
    const char* config_json;       /* its own block from project.json, verbatim; NULL: none */
} EngRendererCreateDesc;

/* ── The table a renderer gives ──
 * Static, never freed. Renderers are linked into the engine and registered
 * from the build's generated list (DR-0037); loading one from a shared
 * library is not in this version. */
typedef struct EngRendererProvider {
    uint32_t struct_size;
    uint32_t contract_version;     /* ENG_RENDERER_CONTRACT_VERSION it was built with */
    const char* name;              /* its manifest's name: "forward-bgfx", "none" */
    EngRendererCaps caps;
    uint32_t cook_profile_count;
    const char* const* cook_profiles;  /* the cook profiles it reads; none for a renderer that loads nothing */

    /* On failure *out_self stays NULL and reason holds why, terminated and
     * cut to reason_capacity. reason may be NULL with capacity 0. */
    EngResult (*create)(const EngRendererCreateDesc* desc, void** out_self,
                        char* reason_or_null, uint32_t reason_capacity);
    /* Frees everything, surfaces included. Also after DEVICE_LOST. */
    void (*destroy)(void* self);
    /* The last failure's reason; its length in bytes without the terminator,
     * whatever the capacity (as engGetEntityName). "" when none. */
    uint32_t (*last_error)(void* self, char* buffer_or_null, uint32_t capacity);

    EngResult (*create_surface)(void* self, const EngSurfaceDesc* desc, EngSurface* out);
    EngResult (*resize_surface)(void* self, EngSurface surface, uint32_t width, uint32_t height);
    void (*destroy_surface)(void* self, EngSurface surface);

    EngResult (*extract)(void* self, const EngFramePacket* packet);
    /* out may be NULL. */
    EngResult (*present)(void* self, EngPresentInfo* out_or_null);

    /* An optional part by name and version, or NULL when the renderer does
     * not offer that version of it. The table is static, like this one. */
    const void* (*query_interface)(void* self, const char* name, uint32_t version);

    /* Another world to read from the next extract on (contract 7): the
     * editor's Play shows the simulation's copy, and its Stop the authored
     * world again. Between a present and the next extract only (else
     * ENG_ERROR_REFUSED); NULL is ENG_ERROR_INVALID_ARGUMENT. The old world
     * is still alive during the call and never read after it returns: end what
     * was made through it (change streams) here. What the renderer uploaded
     * from assets stays: the assets are the engine's, whichever world names
     * them. Its surfaces stay too. The same world again: nothing happens. */
    EngResult (*set_world)(void* self, EngWorld* world);

    /* With CAP_UI, the most UI draw lists one packet may carry, at least 1
     * (contract 9); a packet with more is ENG_ERROR_INVALID_ARGUMENT. The
     * engine sizes what it hands on by it (the editor's tool windows). 0
     * without CAP_UI, whose packets' lists are checked and not drawn. */
    uint32_t max_ui_count;
    uint32_t reserved;             /* zero */
} EngRendererProvider;

/* ── Optional parts ── */

/* "picking" 1: the entity drawn at a pixel of a surface's last presented
 * frame, or 0. ENG_NOT_READY while the answer is still on the GPU: ask again
 * next frame. */
#define ENG_RENDERER_PICKING "picking"
typedef struct EngRendererPicking {
    uint32_t struct_size;
    uint32_t version;              /* 1 */
    EngResult (*pick)(void* self, EngSurface surface, uint32_t x, uint32_t y, EngEntity* out);
} EngRendererPicking;

/* "stats" 1: what the last finished frame cost, for the profiler. */
#define ENG_RENDERER_STATS "stats"
typedef struct EngRendererFrameStats {
    uint32_t struct_size;          /* set by the engine */
    uint32_t draws;
    uint64_t triangles;
    uint64_t gpu_time_ns;          /* 0: not known */
    uint64_t gpu_memory_bytes;     /* 0: not known */
} EngRendererFrameStats;
typedef struct EngRendererStats {
    uint32_t struct_size;
    uint32_t version;              /* 1 */
    EngResult (*get)(void* self, EngRendererFrameStats* out);
} EngRendererStats;

/* "capture" 1: a surface's last presented frame as 8-bit sRGB RGBA, rows top
 * first, width * height * 4 bytes. ENG_ERROR_BUFFER_TOO_SMALL and *size the
 * bytes needed when capacity is short; ENG_NOT_READY until a frame has been
 * presented to it. What golden-image tests read. */
#define ENG_RENDERER_CAPTURE "capture"
typedef struct EngRendererCapture {
    uint32_t struct_size;
    uint32_t version;              /* 1 */
    EngResult (*read_pixels)(void* self, EngSurface surface, void* rgba8, uint64_t* size);
} EngRendererCapture;

/* "present" 1: how frames reach windows. set_vsync: every window the
 * renderer presents to waits for the display's refresh (ENG_TRUE, what a
 * renderer starts with) or does not (a frame shows as soon as it is done, and
 * may tear). From the next frame presented. A renderer without this part
 * always waits. */
#define ENG_RENDERER_PRESENT "present"
typedef struct EngRendererPresent {
    uint32_t struct_size;
    uint32_t version;              /* 1 */
    EngResult (*set_vsync)(void* self, EngBool on);
} EngRendererPresent;

/* "reload" 1: rebuild shaders from source, keeping every resource. */
#define ENG_RENDERER_RELOAD "reload"
typedef struct EngRendererReload {
    uint32_t struct_size;
    uint32_t version;              /* 1 */
    EngResult (*reload_shaders)(void* self);
} EngRendererReload;

ENG_EXTERN_C_END
#endif /* ENG_RENDERER_H */
