## BUG-0107 — The editor's UI shaders were a format bgfx 1.172 refuses
- found:     2026-12-02
- status:    fixed
- class:     build
- where:     src/editor/imgui/imgui_shader_blobs.h, src/editor/CMakeLists.txt
- symptom:   after the bgfx.cmake v1.172 update (WO-101 stage 5, commit 3c0a63b), the editor's ImGui program failed to create on every platform: bgfx refuses each shader with *"Unsupported shader binary version 11, expected 12 or newer. Recompile shaders with the matching shaderc."*, so the UI draws nothing. Every test passed, CI included.
- cause:     the ImGui renderer embedded checked-in shader binaries (`vs_/fs_ocornut_imgui.bin.h`, copied in 2026-04 at shader format v11). The engine's own shaders are compiled by the build's shaderc, so they moved to v14 with bgfx; these two could not. No test created the editor's ImGui program, so nothing exercised them.
- fix:       the two shaders are compiled at build time from bgfx's own `vs_/fs_ocornut_imgui.sc` by the build's shaderc (target `editor_imgui_shaders`), one header per profile, and the checked-in binaries are deleted. `imgui_shader_blobs.h` sets bgfx's embedded-shader platform switches to exactly the profiles built, so the table names no blob that doesn't exist.
- pinned-by: tests/editor_imgui_shaders_test.cpp
- lane:      unit
- proof:     a probe against bgfx 1.172 refuses the old v11 blob and loads bgfx's own v12 copy. editor_imgui_shaders_test creates every blob in the editor's table under the Noop renderer (bgfx checks the format before the renderer sees it): with the old v11 Metal blob put back in place of the built one it fails ("vs_ocornut_imgui for Metal (format v11) loads"), and with the built ones all 8 load at v14.

**Follow-up (2026-12-02, WO-101 stage 6).** bgfx's current ImGui fragment
shader didn't build on Windows: `bgfx_compile_shaders` always passes `--Werror`,
and the DXBC compiler warns about `pow` of a possibly negative value in the
shader's sRGB decode. The editor compiles its own copy
(`src/editor/imgui/shaders/`), with that one argument clamped at 0. The CI
Windows legs are the only place DXBC is compiled.
