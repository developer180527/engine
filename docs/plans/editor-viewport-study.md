---
status: plan
covers:
  - include/eng/eng_renderer.h
  - src/editor/imgui/imgui_bgfx.cpp
---
# How a renderer's output reaches the editor's UI

> **Study for WO-075, 2026-11-30. Settled: the renderer draws the editor's UI
> (option A).** The UI part's shape is drafted in §5. It goes into
> `eng_renderer.h` with the order that moves the editor onto it (WO-100), where
> a renderer implements it and the suite can test it. It does not go in before.

## 1. The question

The renderer contract (DR-0039) lets a renderer use any graphics API. The
editor's UI is Dear ImGui, which draws triangles with a GPU. The editor shows
renderer output inside that UI: the scene view, the game view, and later
previews and thumbnails. So the question is which device draws the UI, and how
the viewport images get into it, for every renderer that offers `CAP_EDITOR`
(the desktop ones; DR-0039, answer 3).

## 2. What the editor needs today (measured in the tree, 2026-11-30)

- **One file draws all of ImGui:** `src/editor/imgui/imgui_bgfx.cpp`, 315 lines
  on bgfx.
  - It uses ImGui 1.92's texture protocol (`ImGuiBackendFlags_RendererHasTextures`):
    ImGui asks the backend to create, update and destroy its textures (the font
    atlas, the icons), and keeps only an `ImTextureID`.
  - It also draws ImGui's extra OS windows (multi-viewport), each into a
    framebuffer of its own.
- **Two `ImGui::Image` calls show renderer output.** The scene view
  (`editor_app.h`) and the game view (`game_view_panel.h`) pass a bgfx texture
  index as the `ImTextureID`.
- **Two `bgfx::getCaps()->homogeneousDepth` reads** in `editor_app.h` build the
  scene and game projections.
- **Nothing else in the editor names the GPU.** There are 1 276 `ImGui::` calls
  across the editor and none of them touch it. Selection is made in the
  hierarchy panel; there is no click-to-select in the viewport yet, so picking
  stays an optional part.
- No draw uses an ImGui user callback (`AddCallback`), so the UI is plain
  textured triangles, clip rectangles and texture ids.

## 3. The options

**A. The renderer draws the UI.** The editor builds ImGui's frame as it does
now and hands the draw lists (vertices, indices, clip rectangles, texture ids)
to an optional `ui` part of the renderer. The renderer draws them on its own
device, into the window surfaces, after the views.
- A viewport is an `ENG_SURFACE_EDITOR_VIEWPORT` surface, and its UI texture
  id is the surface, so `ImGui::Image` shows it with no copy and no sharing.
- ImGui's own textures go through the same part, which maps one-to-one onto
  the 1.92 protocol the editor already uses.
- ImGui's extra OS windows are window surfaces.
- This is what Unreal (Slate draws through the RHI), Unity (the editor shares
  the player's graphics device) and Godot (the editor is drawn by its own
  RenderingServer) do: the editor's UI is drawn by whatever renders the scene.
- Cost: each editor-capable renderer draws textured 2D triangles with
  scissoring, one pipeline. That is `imgui_bgfx.cpp`'s 315 lines, written once
  per renderer, not once per graphics API, because a renderer over librhi draws
  it once for every backend.

**B. Share GPU images between two devices.** The editor keeps a UI device of
its own, and the renderer exports each viewport image for the editor to
import.
- Each platform needs its own export and import: IOSurface on macOS, DXGI
  shared NT handles on Windows, `VK_KHR_external_memory` with dma-buf on
  Linux.
- Each also needs a cross-device fence: `MTLSharedEvent`, a shared D3D12
  fence, an external semaphore. With these the editor never samples a frame
  being written.
- The cost is a matrix (platforms × the renderer's API × the editor's API),
  each cell with its own sync and format rules. The web has none of it, which
  is acceptable only because the editor is desktop-only.
- It buys an editor UI that survives a renderer's lost device, and a renderer
  that could later run in another process. Neither is needed in v1, and both
  stay reachable later: B can be added beside A, as one more way the `ui` part
  can show a surface.

**C. Read back to the CPU and upload.** The renderer copies each viewport to
memory (the contract's `capture` part), and the editor uploads it to its own
device.
- Arithmetic, not measured: a 1920×1080 RGBA8 viewport is 8.3 MB a frame, or
  about 500 MB/s each way at 60 Hz.
- A GPU readback arrives one to three frames late (bgfx's `readTexture` returns
  the frame it will be ready on). So the viewport would lag the gizmo by those
  frames.
- Right for thumbnails, previews and remote viewing; wrong for the scene view.

**D. A native child window per viewport.** O3DE does this: Atom draws into a
native child window inside the Qt editor.
- No sharing at all, but nothing can be drawn over the viewport. That is the
  airspace problem: the OS composites the child window above its parent's UI.
- ImGui's docking draws tabs, drop targets and floating panels over viewports,
  and ImGuizmo draws the gizmo over the scene view, so both break.
- Rejected.

## 4. Decision

**A, with C for previews and thumbnails.**
- A renderer with `CAP_EDITOR` offers the `ui` part (version 1) and the
  `capture` part. The suite checks this once the `ui` part exists (WO-100).
- The editor's projections stop asking the GPU (the `homogeneousDepth` reads):
  - the views it sends are lenses (DR-0039), and each renderer builds its own
    projection;
  - the gizmo's CPU-side projection uses one fixed convention, because
    ImGuizmo never touches the GPU.
- The editor never holds a GPU handle: a viewport is an `EngSurface`, and an
  ImGui texture is the id the `ui` part returns.
- B is not built. It is what to reach for if the editor ever has to outlive its
  renderer, or the renderer moves to another process.

## 5. The `ui` part, drafted (not in the header yet)

It follows the contract's rules: frame thread, reserved fields zero, reasons by
name. Its vertex is ImGui's default `ImDrawVert` (pos, uv, col: 20 bytes), so
the editor passes ImGui's buffers with no conversion, and a `static_assert` in
the editor pins it.

```c
#define ENG_RENDERER_UI "ui"
typedef struct EngUiVertex { float pos[2]; float uv[2]; uint32_t rgba; } EngUiVertex;  /* 20 bytes */
typedef uint64_t EngUiTexture;   /* 0: none; also any EngSurface of kind EDITOR_VIEWPORT */
typedef struct EngUiCommand {    /* an array: never grows */
    float clip[4];               /* x1, y1, x2, y2 in the surface's pixels */
    EngUiTexture texture;
    uint32_t index_offset, index_count, vertex_offset, reserved;
} EngUiCommand;
typedef struct EngUiList {       /* an array: never grows */
    const EngUiVertex* vertices; const uint32_t* indices; const EngUiCommand* commands;
    uint32_t vertex_count, index_count, command_count, reserved;
} EngUiList;
typedef struct EngRendererUi {
    uint32_t struct_size, version;   /* 1 */
    /* ImGui 1.92's texture protocol: create, update a rectangle, destroy. RGBA8. */
    EngResult (*create_texture)(void* self, uint32_t w, uint32_t h, const void* rgba8, EngUiTexture* out);
    EngResult (*update_texture)(void* self, EngUiTexture t, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                const void* rgba8, uint32_t row_bytes);
    void (*destroy_texture)(void* self, EngUiTexture t);
    /* Between extract and present: drawn over the views on that window surface,
     * in list order. The arrays are read during the call only. */
    EngResult (*draw)(void* self, EngSurface window, float scale, const EngUiList* lists, uint32_t count);
} EngRendererUi;
```

Open, for WO-100 to settle by measurement:
- whether `draw` takes the display's framebuffer scale or the editor
  pre-scales;
- 16-bit indices (ImGui's default `ImDrawIdx`) against 32-bit (the draft): a
  copy of every index each frame, against one more case for every renderer.

## 6. Found while studying

The plan's proof for moving the bgfx renderer (`renderer-contract.md` §5 step
3) is "the existing golden images". There are none: no test reads pixels back,
and nothing in the tree calls a readback. WO-098 records them on today's
renderer, through the contract's `capture` shape, before WO-099 moves it.
