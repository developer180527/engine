# Fixed bugs

One line each: what broke, and the test that fails if it comes back. The checker
refuses a line whose test is gone. To read an old record, see "Old pages" in
[docs/README.md](../../README.md).

| id | class | what | pinned by |
|---|---|---|---|
| BUG-0001 | memory | UndoStack::push computed an iterator before begin() | tests/editor_undo_test.cpp |
| BUG-0002 | memory | base64 helper read past its buffer on the short final group | tests/cooker_test.cpp |
| BUG-0003 | threading | every external thread shared enkiTS thread-slot 0 | tests/api_primitives_test.cpp |
| BUG-0004 | coverage | the audio ABI's frozen-layout asserts had never been compiled | tests/audio_abi_check.c |
| BUG-0005 | abi | the API table's version gate rejected every older module | tests/api_abi_compat_test.cpp |
| BUG-0006 | memory | warned[7] guarded nine API groups | tests/api_abi_compat_test.cpp |
| BUG-0007 | abi | sample rate and host clock could not be correlated | tests/audio_conformance/src/lib.rs |
| BUG-0008 | logic | miniaudio's node-graph clock reported as a device clock | tests/audio_conformance/src/lib.rs |
| BUG-0009 | build | GLFW was linked into every build, including SDL3 ones | scripts/check_no_glfw.py, src/CMakeLists.txt |
| BUG-0010 | coverage | kit_lifecycle_test could never pass in CI | tests/CMakeLists.txt |
| BUG-0011 | logic | two material representations, and which one ran was incidental | tests/material_form_test.cpp |
| BUG-0012 | logic | glTF's absent-factor default reaches a renderer that cannot use it | tests/cooked_format/tests/gltf_pbr_factors.rs |
| BUG-0014 | logic | a behaviour change smuggled into a behaviour-preserving migration | src/assets/info.md |
| BUG-0015 | memory | a bounds check that overflowed and accepted the worst input | tests/cooked_format/tests/cshader_ddc.rs |
| BUG-0016 | coverage | four cooked-asset lanes that never ran and reported ok | tests/cooked_format/src/harness.rs |
| BUG-0017 | coverage | assertions that disarmed instead of failing | tests/cooked_format/tests/cshader_ddc.rs |
| BUG-0018 | logic | lossy UTF-8 repair ran BEFORE the name-safety check | tests/cooked_format/tests/cshader_ddc.rs |
| BUG-0019 | threading | the reference audio provider's clock could not keep up with itself | tests/audio_conformance/src/reference.rs |
| BUG-0020 | threading | a process-global counter driven by two parallel tests | tests/audio_conformance/tests/conformance.rs |
| BUG-0021 | build | std::memcpy without <cstring>, in four files | .github/workflows/ci.yml |
| BUG-0022 | memory | maRealloc read past the end of every block it grew | tests/audio_conformance/tests/conformance.rs |
| BUG-0023 | coverage | the one test that exercises the audio provider is the one ASan cannot see | tests/audio_provider_asan_test.cpp |
| BUG-0024 | threading | engineInit published without a happens-before edge | tests/audio_conformance/tests/conformance.rs |
| BUG-0025 | threading | a cross-thread field hidden under a comment saying it was not one | tests/audio_conformance/tests/conformance.rs |
| BUG-0026 | logic | an overrun counter that measured the runner instead of the mixer | tests/audio_conformance/tests/conformance.rs |
| BUG-0027 | coverage | a generated file gated on content the commit itself changes | scripts/engine_doctor.py |
| BUG-0028 | memory | the replacement operator new promised less alignment than the standard requires | tests/animator_system_test.cpp |
| BUG-0029 | build | "Windows hosts do everything" was true of x64 only | tests/shader_cooker_test.cpp |
| BUG-0030 | coverage | the doc-staleness gate could not be seen until after the commit | scripts/engine_doctor.py |
| BUG-0031 | logic | src/core/info.md said the allocator never pools | src/core/info.md |
| BUG-0032 | logic | the probe's verdicts travelled on a channel the thing under test could write | tests/module_abi/tests/gate.rs |
| BUG-0033 | build | twelve defects in a shipped package, every one of them at exit 0 | tests/addon_protocol_test.cpp |
| BUG-0034 | logic | a cooked sibling path the result format could not carry | tests/cooked_format/tests/cook_result_frame.rs |
| BUG-0035 | logic | recordExact guarded the value and left the key open | tests/addon_protocol_test.cpp |
| BUG-0036 | logic | a spec that used whitespace decoratively | include/engine/addon_protocol.h |
| BUG-0037 | coverage | the doc gate counted documentation as code, so fixing docs broke the gate | scripts/engine_doctor.py |
| BUG-0038 | coverage | a `pinned-by` that pointed at the ledger could never fail | scripts/engine_doctor.py |
| BUG-0039 | coverage | the doc gate counted bug records as documents | scripts/engine_doctor.py |
| BUG-0040 | threading | the test fixture's own allocator raced, under the sanitizer written to catch races | tests/audio_provider_asan_test.cpp |
| BUG-0041 | logic | `verified:` dates from a UTC+5:30 machine read as the future to a UTC runner | scripts/engine_doctor.py |
| BUG-0042 | logic | render_status claimed staleness a shallow clone cannot know | scripts/engine_doctor.py |
| BUG-0043 | coverage | a test that asked "did the worker run" and believed it asked "did the cook succeed" | tests/cooked_format/tests/cook_result_frame.rs |
| BUG-0044 | memory | Recast and Detour allocated through malloc, at runtime, behind a frozen API | tests/nav_test.cpp |
| BUG-0045 | memory | a truncated ozz archive was read into uninitialised memory and used | tests/fuzz_cooked_skin_test.cpp |
| BUG-0046 | memory | ozz asserts on corrupt counts that a short-read guard cannot see | tests/fuzz_cooked_skin_test.cpp |
| BUG-0047 | perf | the residency sweep paid for a full ECS scan it then threw away | tests/residency_test.cpp |
| BUG-0048 | logic | a plugin header documented a dynamic_cast that never happened | tests/ui_backend_test.cpp |
| BUG-0049 | coverage | the regression test compared a constant to itself | tests/null_renderer_test.cpp |
| BUG-0050 | memory | a unique_ptr renderer was null before init | tests/null_renderer_test.cpp |
| BUG-0051 | memory | unloading a shared texture destroyed it for everyone | tests/texture_ownership_test.cpp |
| BUG-0052 | memory | unloading a shared mesh destroyed it for everyone | tests/mesh_ownership_test.cpp |
| BUG-0053 | logic | gameplay clocks advanced at render rate | tests/determinism_gate_test.cpp |
| BUG-0054 | threading | collision events reached scripts in thread-race order | tests/determinism_gate_test.cpp |
| BUG-0055 | threading | Jolt jobs on a general work-stealing pool: a use-after-free and a re-entrancy assert | tests/determinism_gate_test.cpp |
| BUG-0056 | threading | a jobs::run control block was registered while it still read as "complete" | tests/determinism_gate_test.cpp |
| BUG-0057 | logic | a gameplay pose write to a physics body was silently discarded | tests/physics_authority_test.cpp |
| BUG-0058 | logic | a kinematic body could not be moved | tests/physics_authority_test.cpp |
| BUG-0059 | logic | a character's collision shape never rotated | tests/physics_authority_test.cpp |
| BUG-0060 | logic | a headless host discarded all input | tests/sim_intent_test.cpp |
| BUG-0061 | memory | every animated entity a session spawned kept its animation buffers until Play stopped | tests/animator_system_test.cpp |
| BUG-0062 | logic | Snapshot Play aborted on its first tick in any scene with a skinned entity | tests/snapshot_skinned_test.cpp |
| BUG-0063 | logic | A cooked static OBJ or FBX lost every external texture | tests/cooked_texture_resolution_test.cpp |
| BUG-0064 | logic | A single-submesh mesh drew with the file's first material, not its own | tests/cooked_texture_resolution_test.cpp |
| BUG-0065 | logic | Every textured skinned mesh drew unskinned, in its raw bind pose | tests/render_pipeline_test.cpp |
| BUG-0066 | logic | A cooked glTF spawned in the editor without its skeleton, so it could not animate | tests/async_loader_test.cpp |
| BUG-0067 | logic | A skinned mesh was bounded in bind space, so it spawned floating and culled wrong | tests/real_gltf_test.cpp |
| BUG-0068 | memory | mem::realloc lost the alignment Jolt needs, and SSE code segfaulted on x86-64 | tests/mem_test.cpp |
| BUG-0069 | parse | A deep node tree crashed an import with a stack overflow | tests/frontend_cgltf_test.cpp, tests/frontend_assimp_test.cpp |
| BUG-0070 | logic | A rig over the bone limit was silently truncated, or cooked never to animate | tests/mesh_backend_test.cpp, tests/frontend_assimp_test.cpp, tests/frontend_cgltf_test.cpp, tests/render_pipeline_test.cpp |
| BUG-0071 | logic | Stacked bodies overflowed Jolt's caches, and the dropped contacts went unreported | tests/collision_events_test.cpp |
| BUG-0072 | logic | A material override was never saved, and a streamed mesh dropped it at load | tests/scene_material_roundtrip_test.cpp |
| BUG-0073 | numeric | parallelFor over a count near 2^32 ran ranges again, forever | tests/jobs_torture_test.cpp |
| BUG-0074 | memory | An exception from a parallelFor body left tickets pointing at a dead stack frame | tests/jobs_torture_test.cpp |
| BUG-0075 | threading | A thief that lost a race took Background work ahead of queued Frame work | tests/jobs_torture_test.cpp |
| BUG-0076 | memory | A failed init() left its profiler channels and job pool behind | tests/providers_test.cpp |
| BUG-0077 | logic | Every instance after the first of a shared skinned mesh had no skeleton | tests/mesh_ownership_test.cpp |
| BUG-0078 | logic | A rigid body saved without bodyType became dynamic | tests/scene_schema_test.cpp, tests/sdk_only_game_test.cpp |
| BUG-0079 | logic | A skinned mesh loaded from its cooked file in the editor never animated | tests/scene_schema_test.cpp |
| BUG-0080 | logic | An animator clip that did not resolve was erased on save | tests/scene_schema_test.cpp |
| BUG-0081 | parse | Invalid UTF-8 in a corrupt cooked scene threw out of the load | tests/fuzz_scene_service_test.cpp |
| BUG-0082 | build | The packed scene header did not compile with MSVC | src/assets/packed_scene.h |
| BUG-0083 | parse | A packed scene loaded NaN and infinity the JSON reader refused | tests/scene_schema_test.cpp |
| BUG-0084 | logic | A malformed "extensions" block was read as declaring nothing | tests/scene_extensions_test.cpp |
| BUG-0085 | build | The Clang shipping player could not link Jolt | scripts/shipped_player_check.py |
| BUG-0086 | logic | A kit's query in a reused slot outlived the kit | tests/eng_world_scene_test.cpp |
| BUG-0087 | logic | A C component's vector ignored a short or partly bad array | tests/eng_world_scene_test.cpp |
| BUG-0088 | build | MSVC dropped a char-array default from eng.hpp's prototype | tests/eng_cpp_test.cpp |
| BUG-0089 | logic | A C component's scene data aborted the second snapshot Play, and never reached the first | tests/c_kit_host_test.cpp |
| BUG-0090 | logic | A stable id minted inside the simulation was random | tests/stable_id_test.cpp |
| BUG-0091 | threading | The audio plugin read its device before the flag that publishes it | tests/eng_play_test.cpp |
| BUG-0092 | logic | The shadow pass spun forever at the draw ceiling | tests/render_pipeline_test.cpp |
| BUG-0093 | logic | The kit refusal lost its guide past one changed component | tests/module_abi/tests/gate.rs |
| BUG-0094 | perf | `brief` spawned a git process per touched path, and its budget failed under load | tests/work_orders_test.py |
| BUG-0095 | perf | Bone maps sent more bones than the palette for overlapping sections | tests/mesh_backend_test.cpp |
| BUG-0096 | logic | A contact cache overflow reported contacts twice | tests/physics_conformance_test.cpp |
| BUG-0097 | logic | A RigidBody removed from a live entity left its collider | tests/physics_authority_test.cpp |
| BUG-0098 | logic | A long kit log category claimed a new category per line | tests/logger_test.cpp |
| BUG-0099 | logic | An exception inside eng.hpp's Query::each left the iteration open | tests/eng_cpp_exceptions_test.cpp |
| BUG-0100 | numeric | NaN skin weights passed the import check, and the front ends kept them | tests/import_frontend_contract_test.cpp, tests/frontend_cgltf_test.cpp, tests/assimp_weights_test.cpp |
| BUG-0101 | memory | A kit's handle ended at unload read a freed C world | tests/cpp_kit_host_test.cpp, tests/fixtures/cpp_module_fails.cpp |
| BUG-0102 | abi | A kit built against another flecs loaded, and crashed | tests/kit_lifecycle_test.cpp |
| BUG-0103 | logic | An engine destroyed without shutdown() aborted the process | tests/runtime_raii_exit_test.cpp |
| BUG-0104 | memory | bgfx was handed 8-byte-aligned blocks where it assumes 16 | tests/eng_window_test.c |
| BUG-0105 | threading | A TSan suppression hid races in every Metal handler, and bgfx's GPU timer had four | tests/eng_window_test.c |
| BUG-0106 | memory | A short ozz count read left it indeterminate, and ozz allocated from it | tests/cooked_skin_truncation_test.cpp |
| BUG-0107 | build | The editor's UI shaders were a format bgfx 1.172 refuses | tests/editor_imgui_shaders_test.cpp |
| BUG-0108 | memory | libeng handed libc++ engine-heap memory, and a Release libeng aborted at engine start | scripts/check_eng_global_new.py, tests/eng_shared_test.c |
| BUG-0109 | logic | the SDL3 editor took ImGui's window IDs for windows: no Scene View camera, and a crash on tearing off a panel | scripts/editor_smoke.py, src/editor/main.cpp |
| BUG-0110 | coverage | CI's "Assimp is not linked in" check printed OK exactly when Assimp was linked | scripts/check_no_assimp.py, tests/CMakeLists.txt |
| BUG-0111 | build | an SDL3 build had no raw mouse on macOS | tests/raw_mouse_backend_test.cpp, CMakeLists.txt |
| BUG-0112 | memory | a skeleton archive with fewer names than joints gave the leftover joints a pointer past ozz's allocation | tests/cooked_skin_truncation_test.cpp |
| BUG-0113 | build | the engine took an installed SDL3 without a word: a checkout without the submodule, hid on SDL3 in a GLFW build, and the SDK's consumers | scripts/check_no_system_sdl.py, scripts/check_sdk_sdl3.py, tests/CMakeLists.txt |
| BUG-0114 | logic | engWaitEvents with an infinite, NaN or very long timeout: undefined on SDL3, an abort on GLFW | tests/eng_wait_events_window_test.cpp |
| BUG-0115 | logic | a frame cap within 1 % below the refresh was ignored | tests/frame_pacer_test.cpp |
| BUG-0116 | logic | C API calls made in the wrong place crashed the engine | tests/eng_api_misuse_test.cpp |
| BUG-0117 | threading | exit() with the engine alive aborted the process | tests/eng_exit_without_destroy_test.c |
| BUG-0118 | parse | bad files and bad arguments crashed, hung, or deleted things | tests/cli_bad_input_test.cmake, tests/data_bad_input_test.cpp, tests/gpu_seam_test.cpp, tests/frame_pacer_test.cpp |
| BUG-0119 | threading | exit() off the main thread, or inside a job, hung or aborted | tests/jobs_exit_test.cpp |
| BUG-0120 | numeric | a frame cap at the display's nominal rate ran at half of it | tests/frame_pacer_test.cpp |
| BUG-0121 | logic | minimised and not simulating, finished background work was never picked up | tests/frame_pacing_window_test.cpp |
| BUG-0122 | parse | a deeply nested project.json overflowed the stack | tests/data_bad_input_test.cpp |
| BUG-0123 | memory | a script call on a destroyed entity aborted the engine | scripts/script_torture.py |
| BUG-0124 | logic | parents set in one frame could make a cycle or an over-deep chain | scripts/script_torture.py |
| BUG-0125 | logic | a script could destroy or reuse the engine's own entities by name | scripts/script_torture.py |
| BUG-0126 | logic | Lua errors outside a protected call, or after Play, ended the process | scripts/script_torture.py |
| BUG-0127 | parse | hashing a long name overflowed the stack | scripts/script_torture.py |
| BUG-0128 | numeric | scripts could put NaN, infinity or huge numbers into poses and physics | scripts/script_torture.py |
| BUG-0129 | logic | a script that never ended froze the game | scripts/script_torture.py, tests/script_time_limit_test.cpp |
| BUG-0130 | logic | a script could load a device file and block for ever | scripts/script_torture.py |
| BUG-0131 | memory | a world or engine that had ended crashed the next call | scripts/native_torture.py |
| BUG-0132 | threading | calls from another thread corrupted the engine | scripts/native_torture.py |
| BUG-0133 | memory | a query iteration ended twice, or never, crashed the engine | scripts/native_torture.py |
| BUG-0134 | memory | a kit could destroy a component and abort the game | scripts/native_torture.py |
| BUG-0135 | logic | an exception leaving a system stopped or crashed the game | scripts/native_torture.py |
| BUG-0136 | perf | creating many systems got slower with each one | scripts/native_torture.py |
| BUG-0137 | logic | an exception through the C++ wrapper ended the program | tests/eng_cpp_exceptions_test.cpp |
| BUG-0138 | logic | a script's onStart ran before the project's kits started | tests/lua_components_test.cpp |
| BUG-0139 | memory | a C++ system that ended itself was freed while it ran | tests/eng_cpp_lifetime_test.cpp |
| BUG-0140 | logic | a refused reset() lost the only handle | tests/eng_cpp_lifetime_test.cpp |
| BUG-0141 | memory | adding a component found by name read past the C++ value | tests/eng_cpp_lifetime_test.cpp |
| BUG-0142 | memory | a field could claim the bytes of the fields beside it | tests/eng_cpp_lifetime_test.cpp |
| BUG-0143 | logic | "not ready" looked like a failure | tests/eng_cpp_lifetime_test.cpp |
| BUG-0144 | memory | a component handle built by hand had no size check | tests/eng_cpp_lifetime_test.cpp |
| BUG-0145 | abi | one missing engine function stopped a kit from loading | tests/eng_client_test.c |
| BUG-0146 | build | ENG_INIT could not be passed, assigned or returned in C | tests/eng_client_test.c |
| BUG-0147 | logic | Code that runs once a frame missed a button press, or saw it several times | tests/eng_input_test.cpp |
| BUG-0148 | logic | A player named by a kit or script had no mouse look in its intents | tests/eng_input_test.cpp |
| BUG-0149 | logic | engMoveCharacter and engJumpCharacter did nothing in UPDATE and said ENG_OK | tests/eng_input_test.cpp |
| BUG-0150 | logic | A character's foot offset was lost when its scene was saved | tests/eng_world_scene_test.cpp |
| BUG-0151 | logic | A handle from another world meant something else in this one | tests/eng_two_worlds_test.cpp |
| BUG-0152 | logic | Some calls could not say they had failed | tests/eng_two_worlds_test.cpp, tests/eng_play_test.cpp |
| BUG-0153 | logic | A model still loading looked like one that is missing | tests/eng_play_test.cpp |
| BUG-0154 | threading | A renderer call on the wrong thread touched the renderer | tests/renderer_conformance/renderer_conformance.cpp |
| BUG-0155 | logic | A DONE.md row work_orders.py could not read took its order off the ledger without a word | tests/work_orders_test.py |
| BUG-0156 | coverage | The docs' page limit counted no pages outside a git checkout | tests/doc_size_limit_test.py |
| BUG-0157 | logic | run() presented every frame while the window was minimised | tests/frame_pacing_window_test.cpp |
| BUG-0158 | coverage | jobs_exit_test passed with BUG-0119's guard removed | tests/jobs_exit_test.cpp |
| BUG-0159 | memory | A program's module ran on after its on_world_stop in a world the project's kits held | tests/eng_module_shared_world_test.cpp |
| BUG-0160 | memory | eng::System::over a Query that was not made ran with no batch, and crashed | tests/eng_cpp_lifetime_test.cpp |
| BUG-0161 | logic | A destroyed query's handle named a new query after 65 535 reuses of its slot | tests/eng_api_misuse_test.cpp |
| BUG-0162 | logic | A system that threw after making its successor got its successor stopped | tests/eng_api_misuse_test.cpp |
| BUG-0163 | logic | A kit calling a function its engine lacks was told an earlier call's error | tests/eng_client_test.c |
| BUG-0164 | parse | A script file that was a binary chunk was run; a crafted one crashed the game | tests/script_time_limit_test.cpp |
| BUG-0165 | logic | A script that caught its stop with `return pcall(...)` ran the whole time limit every frame | tests/script_time_limit_test.cpp |
| BUG-0166 | perf | A chain of weak-keyed tables froze the game where the time limit does not reach | tests/script_time_limit_test.cpp |
| BUG-0167 | logic | A script's cycle check used parents set earlier in the tick, and flecs aborted on the loop | tests/script_physics_scope_test.cpp |
| BUG-0168 | logic | Physics.raycast took an infinite or NaN length and missed without a word | tests/script_physics_scope_test.cpp |
| BUG-0169 | logic | The starting guide named the kit without its extension, and the player found no module | scripts/guide_kit_check.py |
| BUG-0170 | logic | The starting guide's kit layout was one engine_build cannot rebuild, so the game did not ship | scripts/guide_kit_check.py |
| BUG-0171 | logic | The starting guide said the editor opens the last project; it shows the list of projects | docs/START.md |
| BUG-0172 | build | A push that changed only docs/START.md skipped the build that compiles its code | tests/ci_paths_test.py |
| BUG-0173 | logic | The docs rewrite dropped every `where` line, and `brief` stopped linking open questions to orders | tests/work_orders_test.py |
| BUG-0174 | logic | `engine_doctor bugs` read the open records only, and called 168 bugs "1 bug" | tests/CMakeLists.txt::docs_bugs_lists_fixed |
| BUG-0175 | perf | Each system call copied the system's name: an allocation per system per step for a long name | tests/eng_step_test.cpp |
| BUG-0176 | perf | Every write to a script's own global took three lookups under the lock: 5.6 times as long | tests/script_sandbox_test.cpp |
| BUG-0177 | logic | A project whose kit did not load ran without it; the player said "no errors" and exited 0 | tests/eng_kit_engine_test.cpp, scripts/guide_kit_check.py |
| BUG-0178 | memory | Move-assigning over an Engine, OwnedWorld, System or ChangeStream the engine refused to end left it with no owner | tests/eng_cpp_lifetime_test.cpp |
| BUG-0179 | logic | Entity::setParent took a parent from another world, and parented to whatever had its id here | tests/eng_cpp_lifetime_test.cpp |
| BUG-0180 | memory | eng::module kept its caller's strings, and a second name for one Kit overwrote the first | tests/eng_cpp_lifetime_test.cpp |
| BUG-0181 | threading | The C client's "said once" flag for a missing function was a data race | tests/eng_client_absent_race_test.c |
| BUG-0182 | logic | core.CharacterState and core.CollisionEvents, which only physics writes, took WRITE queries, add, set and remove through the C API | tests/eng_api_misuse_test.cpp |
| BUG-0183 | logic | A run_after name no system had did nothing, and nothing said so | tests/eng_api_misuse_test.cpp |
| BUG-0184 | logic | An entity handle went stale for only 65,535 reuses of its slot: the 65,536th entity had it, and every call on the old handle acted on the new entity | tests/eng_api_misuse_test.cpp |
| BUG-0185 | logic | A release build masked the 65,536th live material's id to 16 bits in the draw key, so it batched with material 0 and drew with the wrong one bound | tests/render_registry_test.cpp |
| BUG-0186 | memory | A WAV whose sample rate said 3 Hz was resampled to the device rate, and 9 KB asked for 268 MB | tests/fuzz/corpus/audio_decode/found.seeds |
| BUG-0187 | memory | A full decode whose buffer could not grow leaked miniaudio's decoder (ma_decode_memory never ended it) | tests/audio_provider_asan_test.cpp |
| BUG-0188 | logic | .ogg files shipped with a game, but the audio provider had no Vorbis decoder: every .ogg was E_BAD_DATA | tests/fuzz_audio_decode.cpp, tests/audio_provider_asan_test.cpp |
| BUG-0189 | memory | stb_vorbis sized its setup tables from the file's header: a 1.5 KB .ogg asked for 640 MB | tests/fuzz/corpus/audio_decode/found.seeds |
| BUG-0190 | logic | A mesh's cache key ignored COOK_TEX_TARGET, though its embedded textures are encoded for it: a mesh cooked on a desktop was a shared-cache hit for a phone build, with BC textures | tests/texture_format_test.cpp |
| BUG-0191 | logic | The cook worker's result file was read loosely: the last RESULT won, unknown lines were skipped, and a DEP that was not a uuid became a dependency on the null uuid | tests/fuzz/corpus/cook_result/found.seeds |
| BUG-0192 | logic | A shared cache's manifest could name a cooked file CON, AUX or COM1 (with any extension), or a second name for another file ("a.ctex."); on Windows the fetch wrote to a device | tests/cook_infra_test.cpp |
| BUG-0193 | logic | An unreadable source was never cooked and never reported: its key was empty, which read as up to date; a folder the scan could not open had every asset in it marked Missing | tests/cook_hardening_test.cpp |
| BUG-0194 | logic | An unknown COOK_TEX_TARGET cooked textures for desktop with only a warning in the log, so a misspelled mobile target shipped blocks no phone can decode | tests/texture_format_test.cpp |
| BUG-0195 | numeric | A cooked mesh named its sibling textures "<uuid>_tN.ctex" and stored the name, so the same file cooked to different bytes in every project and on every machine, and the cache served whichever came first | tests/real_gltf_test.cpp |
| BUG-0196 | numeric | Clang and GCC fused a*b + c into one FMA where the CPU had one: arm64 and x86-64 cooked different bytes for nearly every asset | tests/fp_contract_test.cpp |
| BUG-0197 | numeric | An assimp built at -O0 (no build type) cooked an FBX clip differently from every other build on the same Mac: optimized, Clang merges sin and cos into Apple's __sincosf_stret, which differs from sinf/cosf in the last bit | CMakeLists.txt |
| BUG-0198 | parse | A scene's animator `clipIndex` of `-inf` was converted to int (undefined), and five id reads had the same defect for a negative or non-finite number; now `jsonread::readI32`/`readU32` | tests/fuzz/corpus/entity_serde/found.seeds |
| BUG-0199 | numeric | sin, cos, pow and the rest came from each platform's libm, none correctly rounded, so a cooked clip or texture could differ by platform (Apple's sinf is off on 1.4% of inputs) | tests/cr_libm_test.cpp |
| BUG-0200 | logic | A mesh whose texture another mesh (or its own last cook) had already placed lost it: the sibling `.ctex` is named by its bytes and the cache places it as a read-only hardlink, so the cooker's in-place write failed and the slot was left empty in a cook that reported success; `saveTexture` also returned true over a short write | tests/real_gltf_test.cpp |
| BUG-0201 | build | Every Windows leg failed to link cr_libm_test: the UCRT's `hypotf` is an inline function of its header, and cr_libm.c defined it too (LNK2005); on Windows only `_hypotf` is defined | tests/cr_libm_test.cpp |
| BUG-0202 | logic | The mesh cooker wrote the asset's uuid into the cooked header: an in-process cook (`COOK_INPROC`, or no worker binary) had it and a worker's cook had zeros, so one file cooked to different bytes by how and where it was cooked | tests/real_gltf_test.cpp |
| BUG-0203 | numeric | Assimp's unqualified `sqrt(float)` was C's double sqrt under libstdc++ (libc++ and the UCRT have the float overload), so Linux cooked an FBX Phong material's roughness one ulp from macOS | tests/frontend_assimp_test.cpp |
| BUG-0204 | memory | A thread the pool did not start could check the init flag, see true, and then push into, steal from or read stats out of queues `shutdown()` freed a moment later (ASan: SEGV in `jobs::stats` and in the injection queue's lock); `g_spinMicros` was also written by `init()` under a waiter's read (mode `submit_vs_shutdown`) | tests/jobs_lifecycle_test.cpp |
| BUG-0205 | threading | `shutdown()` from a pool job, an I/O job or a job the main thread ran while waiting joined its own thread (`Resource deadlock avoided`, std::terminate); from any other thread it raced the main thread's use of the pool (mode `shutdown_in_job`, `shutdown_in_io`, `shutdown_off_main`) | tests/jobs_lifecycle_test.cpp |
| BUG-0206 | threading | With the pool stopped, `engineJobsOnMain` ran a main-thread-only callback on whichever thread called it, and `pumpMain()` ran the queue on any thread, because "main thread" meant "anyone, while there is no pool" (mode `onmain_foreign_stopped`, `pump_foreign_stopped`) | tests/jobs_lifecycle_test.cpp |
| BUG-0207 | logic | `shutdown()` cleared the main-thread queue before the pool drained, so a callback a still-running job queued afterwards was left for whatever pumped next, after plugins were detached (mode `onmain_after_shutdown`) | tests/jobs_lifecycle_test.cpp |
| BUG-0208 | threading | `shutdown()` destroyed queued main-thread callbacks while holding the queue lock: one whose captures' destructor called `onMain()` deadlocked shutdown (mode `clear_deadlock`) | tests/jobs_lifecycle_test.cpp |
| BUG-0209 | memory | `run()` with no pool and a `parallelFor` at or under its grain ran with no ScratchScope, so every scratch allocation in them leaked into the thread's arena until it overflowed to the heap (mode `scratch_inline`) | tests/jobs_lifecycle_test.cpp |
| BUG-0210 | logic | A `run()` job that threw with no pool reached its caller and its captures were never destroyed; with a pool the same throw ended the process (mode `throw_inline`) | tests/jobs_lifecycle_test.cpp |
| BUG-0211 | threading | `FrameArena::warnOverflowOnce` set a plain static bool from every thread whose arena overflowed (TSan data race) (mode `arena_warn_race`) | tests/jobs_lifecycle_test.cpp |
| BUG-0212 | logic | `pumpMain()` from inside a callback swapped out the batch the outer call was still walking, so every callback ran again (4 4 4 4 for 1 1 1 1) (mode `pump_reentrant`) | tests/jobs_lifecycle_test.cpp |
| BUG-0213 | logic | A main-thread callback that threw left the whole batch queued: the next pump ran the ones before it again, and the ones after it were lost when a later pump replaced the batch (mode `pump_throw`) | tests/jobs_lifecycle_test.cpp |
| BUG-0214 | memory | `init()` that failed to create a worker left the ones already started running for ever on queues nobody freed (2 threads before, 6144 after on macOS) (mode `init_fail`) | tests/jobs_lifecycle_test.cpp |
| BUG-0215 | logic | `stats()` after a second `init()` still counted the first pool's wakes, foreign-thread jobs and I/O jobs (mode `stats_reset`) | tests/jobs_lifecycle_test.cpp |
| BUG-0216 | memory | bgfx's Metal backend popped a debug group on a null render encoder when a frame ended on a blit (a read back after the last view): a C++ member call on null under UBSan, in any Debug build that reads pixels headless; `third_party/patches/bgfx__mtl-no-pop-after-final-blit.patch` | tests/render_golden_test.cpp |
| BUG-0217 | threading | `shutdown()` returned while a thread the pool did not start was still running a job it took from the pool's queues (its admission ended before the job ran); the callback that job queued then ran at the next pump, from the next pool (mode `foreign_steal_shutdown`) | tests/jobs_lifecycle_test.cpp |
| BUG-0218 | threading | The same for a foreign thread's own `parallelFor` ranges (7 of 8 done when `shutdown()` returned) and for a job it ran itself because its queue was full (modes `foreign_pfor_shutdown`, `foreign_inline_shutdown`) | tests/jobs_lifecycle_test.cpp |
| BUG-0219 | logic | A main-thread callback whose destructor queued another was still queued after `shutdown()` or `drainMain()` gave up after 8 rounds, and ran at the next pump; one left queued at exit pushed into the queue being destroyed and the process hung (mode `reposter_rounds`) | tests/jobs_lifecycle_test.cpp |
| BUG-0220 | memory | `run()` with an exhausted engine heap constructed its job block at address zero, or relocated a callable over 64 bytes into a null block (segfault) (mode `alloc_fail`) | tests/jobs_lifecycle_test.cpp |
| BUG-0221 | memory | `runIo()` leaked the job and the callable in it when the queue push threw, and let a lane thread that could not be started escape to the caller as an exception (mode `alloc_fail`) | tests/jobs_lifecycle_test.cpp |
| BUG-0222 | numeric | `parallelFor` counted its ranges as `(count + chunk - 1) / chunk`, which wrapped near 2^32: 2^32-1 items at a grain of 2^31 queued 8 tickets for 2 ranges (mode `pfor_chunk_overflow`) | tests/jobs_lifecycle_test.cpp |
| BUG-0223 | coverage | `eng_step_test`'s allocation check compared one run against one run; noise from the engine's own threads (478 against 404 on a CI Mac) passed its margin with no copy at all. Now the least of three | tests/eng_step_test.cpp |
| BUG-0224 | coverage | `script_torture` reported a sanitized script that kept logging but passed the 240 s total cap (`runaway_async_loads` under TSan on CI; ~170 s alone, locally) as frozen. Now reported as too long, with 480 s under a sanitizer | scripts/script_torture.py |
| BUG-0225 | threading | A pool job running on a thread the pool did not start, resubmitting itself while `shutdown()` ran, was refused the queues and ran each successor inline, one stack frame per job, until the stack ran out (SIGBUS) (mode `foreign_chain_shutdown`) | tests/jobs_lifecycle_test.cpp |
| BUG-0226 | threading | The same on the I/O lane once it closed: an I/O job queueing its successor (the editor's `AsyncLoader` does, and it outlives `jobs::shutdown()`) recursed until the lane thread's stack ran out (mode `io_chain_shutdown`) | tests/jobs_lifecycle_test.cpp |
| BUG-0227 | logic | `pumpMain()`/`drainMain()` inside a job ran main-thread callbacks whenever the main thread happened to take that job while waiting, in the middle of whatever it waited in (200 of 200) (mode `pump_inside_job`) | tests/jobs_lifecycle_test.cpp |
| BUG-0228 | logic | A throwing `runIo()` job escaped the lane's thread with no word of which job threw, and with no pool reached `runIo()`'s caller; `run()` ends the process with a message either way (mode `io_throw_inline`) | tests/jobs_lifecycle_test.cpp |
| BUG-0229 | abi | The kit API with no pool: `engineJobsWorkerCount()` was 0 (a kit dividing by it crashed; `jobs::workerCount()` is 1), and `engineJobsParallelFor` called the kit's fn itself, with no scratch scope, so a range's scratch was never rewound (cases `life_no_pool_at_all`, `kit_scratch_in_ranges`) | tests/torture/jobs_torture_host.cpp |
| BUG-0230 | threading | `frameBegin()` from any thread but the main one wrote every slot's `lastFrameRun` unguarded: a data race under ThreadSanitizer when two threads called it (case `observers_from_everywhere`); it now does nothing off the main thread, like `pumpMain()` | tests/torture/jobs_torture_host.cpp |
| BUG-0231 | threading | A job's recursion that a Linux worker held (8 MB of stack) overflowed a macOS worker (512 KB) or a Windows one (1 MB): `run_wait_chain` and `scratch_scopes_nested_deep` died of SIGBUS now and then under load. Every engine thread now takes 8 MB, on every OS (mode `worker_stack_2mb`) | tests/torture/jobs_torture_host.cpp |
| BUG-0232 | memory | A path a script was refused (`Audio.play('../x')`, every `checkPath`) left its reason, a `std::string`, alive across Lua's error, which is a longjmp: one allocation never freed per refusal, 2000 of 2000 | tests/eng_lua_test.cpp |
| BUG-0233 | logic | `engRegisterComponent` inside a deferred scope (a script's callback, a kit's system) aborted the process in flecs: the component's layout was set deferred and read back at once | tests/eng_lua_test.cpp |
| BUG-0234 | logic | The first blob a world made inside a deferred scope went to a store the world never kept: `engGetBlob` on it was `ENG_ERROR_STALE_HANDLE` at once | tests/eng_lua_test.cpp |
| BUG-0235 | numeric | `engRaycast` sent a ray of infinite length on to the physics, and took a NaN or infinite origin or direction as a miss, where the scripts' raycast had refused both (BUG-0128). Such a ray is now `ENG_ERROR_INVALID_ARGUMENT` and none is cast (mode `ray_inf_nan`) | tests/script_physics_scope_test.cpp |
| BUG-0236 | logic | `engSetEntityParent` in a deferred scope (a script's callback, a C system over a query) checked cycles and depth against flecs alone, not the parents queued in that scope: a loop or a 3000-deep chain of queued parents aborted the process in flecs. It now checks the script host's queue (BUG-0167) or the world's own (mode `timing_parent_cycle`) | tests/eng_systems_test.c |
| BUG-0237 | numeric | `core.Transform` took NaN, infinity and 1e30 through `engSetComponent`/`engAddComponent` and every Lua float `eng` read, which then poisoned every matrix below it; the scripts' old setTransform had refused them. Refused now in the C API and in the Lua binding (mode `values_transform_nan`) | tests/eng_world_test.c |
| BUG-0238 | memory | `eng.registerComponent` kept the component's and its fields' names as bare pointers after popping them: a name an `__index` metamethod built was freed by Lua's collector before `engRegisterComponent` copied it, and the engine read freed memory (a name of `'k'`, "not namespaced"). Every name now stays on the Lua stack until the call returns | tests/eng_lua_test.cpp |
| BUG-0239 | logic | `engTeleport`, `engSetVelocity`, `engApplyImpulse`, `engMoveCharacter`, `engJumpCharacter` and `engRaycast`'s origin passed values beyond 1e9 on to a host that refused them in silence: the call returned success and nothing moved. They are now `ENG_ERROR_INVALID_ARGUMENT` | tests/eng_lua_test.cpp |
| BUG-0240 | logic | The generated `eng` struct readers ignored misspelt keys (`{positon=...}` set nothing and succeeded), wrapped integers into narrower fields (`cast_shadows = 256` stored 0) and truncated integer arguments (an entity of 2^32+1 became 1). Unknown keys, out-of-range integers, over-long or NUL-holding text are now Lua errors | tests/eng_lua_test.cpp |
| BUG-0241 | threading | `jobs_native_torture`'s `run_capture_destructors_submit` failed 1 run in 5 ("LOST DATA"): it waited for the 10000 jobs the captures' destructors submit, but such a job can run before its destructor has queued its main-thread callback, so the drain missed the last ones. It now waits for the destructors too, with the window held open | tests/torture/jobs_torture_host.cpp |
| BUG-0242 | logic | libgui's bgfx renderer asked bgfx for a 0-vertex transient buffer when a UI frame built nothing (libgui still reports one empty chunk); debug bgfx asserts and kills the process. The editor never built an empty frame, so it was not reached until game UI: `eng_ui_test`'s frame begun and left open, under the ASan build's debug bgfx. Empty chunks are skipped | tests/eng_ui_test.c |
| BUG-0243 | build | The TSan leg could not link `libeng.dylib` once game UI put libgui (Rust) in runtime builds: Apple's linker encodes at most three personality routines in compact unwind, and a game-UI libeng has C++'s, Rust's and Objective-C's, to which TSan's instrumentation adds C's in every C++ function. Red on CI from 45159fe. `-no_compact_unwind` links but aborts every throw (clang on Apple omits the DWARF unwind compact unwind can describe), so a TSan build on Apple has no game UI, as before 45159fe | CMakeLists.txt |
| BUG-0244 | coverage | `jobs_native_torture`'s `pfor_throw_through_nesting` threw only from a range STARTING at outer 13 and inner 7. parallelFor's chunk is about count/(threads x 8), so 64 items on a 12-thread pool make chunks of 1 and the case passed locally, but on a CI runner's 3 threads every chunk is 2, no range starts at an odd index, nothing threw, and the case failed on every macOS and Linux leg. The case walks each range; the suite also runs on a pool of 3 (`JOBS_TORTURE_WORKERS`) everywhere | tests/torture/jobs_torture_host.cpp, tests/CMakeLists.txt |
| BUG-0245 | coverage | `eng_lua_test` part 6 (BUG-0238's proof) makes 400000 tables a lookup to bring Lua's collector round; under TSan that took longer than the project's 2 s script limit, the script was stopped before it registered anything, and the test failed on the TSan leg from c42e7f4 on, without exercising the names at all. The test's project gives scripts 60 s | tests/eng_lua_test.cpp |
| BUG-0246 | build | Game UI and the editor's ImGui were not drawn on Windows on ARM: bgfx picks Direct3D 12 there, whose embedded shaders are DXIL, which shaderc cannot make on ARM, so libgui's program failed to create (`ui_panel_render_test`, `eng_ui_test` red on the Windows arm64 leg, CI run 47533963086). D3D12 now falls back to the DXBC blob, as the engine's own compiled-in program does (mode `windows_arm64_d3d12`) | tests/ui_panel_render_test.cpp |
| BUG-0247 | logic | `os_contract_test` failed on every Windows leg: the child's stdio is in text mode there and writes `\r\n`, and the test looked for `\n`; `runProcess` was right. The test reads the child's lines with `\r` removed (mode `windows_crlf`) | tests/os_contract_test.cpp |
| BUG-0248 | logic | A code-first program (no project path) had no input actions at all: bindings came only from a project's input.json, so `Move`, `Jump` and `Fire` read as at rest and nothing could be steered (found by WO-124). A program with no project now gets the default actions in memory, with no file written; `Reload` (R) joins them | tests/eng_play_test.cpp |
| BUG-0249 | logic | `engRaycast` passed through characters: a Jolt `CharacterVirtual` is in no query, so a shooter's hitscan could never hit an enemy, and characters walked through each other (found by WO-124). Each character now has an inner body that follows its capsule; a ray that stops there names the character (`EnginePhysicsRayHit.character`, appended) | tests/eng_play_test.cpp |
| BUG-0250 | logic | A body on a built-in cube or sphere was half its drawn size: the primitives span -1..1 and a default box or sphere body is 1 wide (found by WO-124). A new body now fits its own mesh (`RigidBody::fitToMesh`, `EngRigidBody.fit_to_mesh`): sized from the mesh's bounds when made, offset by `center`, the sizes written back; primitives exist headless so a server makes the same body. A body saved before keeps its sizes | tests/eng_play_test.cpp |
| BUG-0251 | perf | A headless `engRun` (or engStep loop) with engine pacing spun on the real clock: frames so short that a thousand made almost no simulation step, at a whole core (found by WO-124). Headless engine pacing now ends each frame when the next step is due, on a grid so sleep overshoot is made up | tests/eng_play_test.cpp |
| BUG-0252 | memory | `engUnloadMaterial` freed any live material id, the engine's own included: a UI panel's (engUiCreatePanel) or a model's. The registry has no generations, so the game's next `engCreateMaterial` got the same slot, and destroying the panel then freed the game's material. Reachable from Lua (`eng.unloadMaterial` on any id) and, since engCreateMaterial, without a simulation. `AssetService` releases only what a game was handed (loaded by name or made in code); the rest is `ENG_ERROR_REFUSED` | tests/eng_ui_test.c |
| BUG-0253 | build | `eng::Engine::run` stored `Fn*`; for a named lambda (`run(frame)`) `Fn` is a reference, and a pointer to a reference does not compile. Only a lambda written in the call worked. It points at `std::remove_reference_t<Fn>` | tests/eng_cpp_exceptions_test.cpp |
| BUG-0254 | logic | Nothing in the engine baked a navigation mesh: `NavService::build` had no caller outside a test, so every game's `engNavReady` was false and `engNavFindPath` had no points (found by WO-124). `engNavBuild` bakes it from the world's static bodies as physics makes them (fitted, scaled, at their world pose), with the agent's size; and the bake's log said "1 polys" for any mesh, the count of meshes, not of polygons | tests/eng_play_test.cpp |
| BUG-0255 | logic | The renderer drew every rotation the opposite way from physics: `Transform::getMatrix` took `bx::mtxFromQuaternion` as it came, and that is the column-vector matrix, while this pipeline multiplies row vectors. A box turned +45 degrees about Y collided along (1,0,-1) and was drawn along (1,0,1). A camera turned to face east faced west, so The Last Rotor's player saw the west wall while shooting east (found by WO-124). The import conjugated bind rotations to suit it, lights took -Z as toward the light, and the gizmo's own extraction disagreed with it. A rotation is now a right-handed Hamilton quaternion everywhere: `rotationMatrix` writes the row-vector matrix and `quatFromMatrix` inverts it, the import conjugation and its undo in the ozz bridge are gone (mesh cooker v28), a light's toward-the-light direction is its local +Z, the gizmo uses `decomposeMatrix`, and Transform is kit-ABI revision 1. Saved rotations keep their numbers, since physics and the editor's Euler fields always read them this way | tests/rotation_convention_test.cpp, tests/eng_play_test.cpp |
| BUG-0256 | logic | An instanced run drew its first object alone: the opaque pass set the instanced program, then `bindMaterial` replaced it with the material's own program (every material takes that path since materials became data-driven). That program reads `u_model`, so the run drew once at its first item's transform. Five crates with one mesh and material showed one crate and five shadows, and The Last Rotor's town showed one house of eight (found by WO-124). A material sets uniforms and textures, never the vertex stage: an instanced run keeps the instanced program, as a skinned draw keeps the skinned one | tests/render_golden_test.cpp |
| BUG-0257 | logic | A mesh range with its own shader could instance on the built-in program: the opaque pass asked whether the ITEM's material had its own program, while the run draws with the range's material when the range has one. A submesh naming a cooked shader under a plain item material drew all its objects with the built-in instanced program, and its own shader never ran (found reviewing BUG-0256). The pass asks the material the range draws with | tests/render_pipeline_test.cpp |
| BUG-0258 | logic | The editor never restored the selection it saved: `editor.json` keeps the selected entity's `Name`, and opening the project looked it up with `ecs.lookup`, which finds flecs entity names, and a scene's entities have none. Every reopen started with nothing selected, in the ImGui editor too (found by WO-105). The session finds it by its `Name` | tests/editor_session_test.cpp |
| BUG-0259 | logic | Undoing the first path given to a Script crashed the editor: a Script with no path is not saved (the schema's `savedWhen`), and `UndoStack::snapshotComponent` asked whether the component is SAVED, so the "before" of that edit was null and the undo's load threw "not an object" out of the frame. Typing a path into a new Script, picking one, or dropping a .lua on it, then Undo, in either editor (found by WO-105's panel test). A schema now says separately whether the entity carries the component (`present`, which `savedWhen` keeps as "has one"), and the snapshot asks that | tests/editor_undo_test.cpp |
| BUG-0260 | logic | A program on the C API with an SDL3 window got no keyboard, mouse or wheel, so The Last Rotor's player could not move on a default (SDL3) build: engine startup and `engStepWithDelta` skipped `InputSystem::init` and the platform's event pump on SDL3 ("inert until the SDL3 window input source lands"); it had landed, and the editor used it. Both backends now install the window input source and the native event hook, and the step pumps on both | tests/eng_sdl3_window_input_test.cpp |
| BUG-0261 | logic | `engGetActionState` read every action with `axis2`, which is 0 for an Axis1 action, so a script reading a one-axis action (the default Zoom, a trigger) saw nothing however the device moved. It falls back to `axis1` when the 2D read is zero | tests/eng_sdl3_window_input_test.cpp |
| BUG-0262 | logic | Undoing the delete of an entity with children brought back the entity alone: flecs deletes the children with their parent, and the undo snapshot was the parent's. Add and delete now snapshot the whole tree, parents first, and respawn it with its parent links and the references between its entities | tests/editor_undo_test.cpp |
| BUG-0263 | logic | Undo or redo of a C kit's component left its entity fields naming nothing: undo restores one component with no list of references to resolve, and a kit component's load deferred each reference into that missing list, where it was dropped. A link set in the inspector (this key opens that door), undone and redone, opened nothing. The load now keeps a list of its own when it was given none, and resolves it once the component is set, as an engine component's load already did (found by WO-126) | tests/editor_link_test.cpp |
| BUG-0264 | numeric | A path or projection asked from a point far off the navigation mesh (a coordinate of 1e12) or from NaN was undefined behaviour: Detour turns a point into a tile index with a float-to-int conversion, undefined past INT_MAX and for NaN. NavService answers no path and no point for any point beyond the search box's reach of the mesh before Detour sees it (found by WO-125's fuzz of saved meshes) | tests/nav_test.cpp |
| BUG-0265 | logic | A scene loaded while the editor's Play ran (`engLoadScene`, from a kit or a script) went into the edited world, not the game's: the scene service was bound to the edited world for good. Its entities stayed after Stop and were saved with the level. The service now enters the simulation's world at Play and leaves it at Stop (found by WO-126's next area) | tests/scene_change_test.cpp |
| BUG-0266 | logic | A scene saved by a host with no GPU (a server, a headless tool) dropped every built-in mesh: the saver looked meshes up with the drawing lookup, which calls a mesh without GPU buffers missing, and a headless host's primitives have none. The saver now reads the mesh's record, buffers or not (found exporting the Last Rotor town square) | samples/last_rotor/tools/export_town.cpp |
| BUG-0267 | logic | A material a scene names that was not cooked yet (every material on a project's first open: the editor loads the scene before its cook starts) or did not exist resolved to nothing, and the next save, the editor's own on quit included, wrote the entity with no material: the name was gone. The loader keeps the name (UnresolvedMaterial), saves and snapshots write it back, and the editor resolves it once the cook lands (found opening the exported town square) | samples/last_rotor/tools/export_town.cpp |
| BUG-0268 | threading | Pool work a foreign thread ran itself escaped `jobs::shutdown()`'s wait: a `parallelFor` small enough to run inline, a `parallelFor` or `run` whose queue was full or whose allocation failed. Shutdown could return, and the pool be torn down, while that work was still running. Admitted work now counts as foreign work wherever it runs; calls not admitted (no pool, or one stopping) stay the caller's own (found by review) | tests/jobs_lifecycle_test.cpp |
| BUG-0269 | threading | `runIo()`'s inline fallback (the I/O queue or its thread could not be made) ran outside shutdown's wait, so `jobs::shutdown()` could return with that I/O still running. Inline I/O started before the lane closes is now counted, and shutdown waits for it (found by review) | tests/jobs_lifecycle_test.cpp |
| BUG-0270 | logic | A `RigidBody` or `CharacterController` changed on an entity that already had a body (shape, size, sensor, restitution, motion type, radius) left the physics body as first made: the change stream only made bodies for new entities. A changed descriptor now remakes the body, keeping its linear velocity (found by review) | tests/physics_runtime_sync_test.cpp |
| BUG-0271 | logic | `prefab::entitiesOf` accepted a file that was not a tree with its parents first: an entity under itself, two entities under each other, or a child listed before its parent. A deleted parent listed after its child left the child in the instance with no parent. Every entity's parent must now be listed before it, as the format says (found by review) | tests/prefab_test.cpp |
| BUG-0272 | perf | the editor never went idle: `EngineConfig::defaultScene` was on by default and only the game runtimes turned it off, so both editors built the demo grid (nine spinning cubes, not listed, not saved) under every project, and its spinners were a reason to redraw at the display's rate: 20 to 46 % of a core on an empty project, 119 redraws a second. The editor's Game View also showed cubes the game does not have. The default is now off; the smokes' idle check had zeroed every Spinner first, which hid it, and now checks the world holds no demo grid (found profiling idle cost). Found with it: a running game at rest drew every frame too, 10 to 27 % of a core, because `still_frame.h` took "the simulation stepped" as a reason; now a step is none, a reported change or an interpolation still in flight is (0.4 to 0.6 %) | scripts/editor_smoke.py, src/editor/libgui/libgui_editor.h, tests/still_frame_test.cpp |
| BUG-0273 | logic | the renderer sized its cull streams only when a view had parentless meshes, and cleared them nowhere else, so once the last parentless mesh was deleted with a parented one left the streams kept the previous view's length and the children were appended after it. A debug build aborted on the length assert (Cut and Delete in the libgui editor's smoke); a release build culled the child with stale bounds, and it vanished from the picture (the test fails there without the fix). The streams are now emptied with the items (found building Edit > Cut) | tests/render_golden_test.cpp |
| BUG-0274 | logic | Reload Scene, in either editor, loaded the scene on top of itself: `EditorSession::setProject` called `SceneSerializer::loadAsync`, which adds to the world, so each reload added the scene's entities again (a three-entity scene with one unsaved entity: 4 named, then 7, then 10). A load now first takes out what a save writes (every entity with a Name and a Transform), with the undo history and the selection; Open Scene and New Scene go through the same path (found building File > Open Scene) | tests/editor_session_test.cpp |
| BUG-0275 | perf | libgui's glyph atlas cost The Last Rotor most of its GPU memory beyond macOS's own. Each new glyph sent the whole 2048x2048 page through `bgfx::updateTexture2D`: a 4 MB copy and, on Metal, a temporary texture and a GPU blit into the Managed atlas (13 in the first 600 frames). Worse, after even one such update the driver held about 68 MB more, which it purged and took back every few seconds (graphics memory 130 to 198 MB; found by switching the renderer's passes off one at a time); a texture created with its pixels does not. A changed page is now a new texture made with its pixels. With it: no swap chain depth (nothing drew into it; 11.5 MB at 1920x1200), and view depth D32F, not D24S8 that Metal made 5 bytes a pixel with an unused stencil. About 98 MB of what remains is macOS's for any process presenting through a Metal layer (a 40-line Swift app with one cleared layer holds the same, at any size, rate or drawable count). The Last Rotor at 1920x1200: peak 352 to 276 MB, steady 255-332 to 263-267 MB (found profiling its memory) | tests/libgui_bgfx_render_test.cpp |
| BUG-0276 | logic | bgfx lit a rotated mesh as if its normals were turned by the transposed rotation: the standard, instanced and skinned vertex shaders built the normal matrix from `model[k].xyz`, a column only in GLSL and a row on Metal, D3D and Vulkan (`bgfx_shader.sh`). No golden scene rotated a mesh, and an unrotated matrix is its own transpose. The axes are now taken through `mul()`, as the position is | tests/render_golden_test.cpp |
| BUG-0277 | logic | Both editors crashed (SIGSEGV) when a project named on the command line chose `forward-wgpu`: the editor's UI draws through bgfx (`LibguiBgfx`, ImGui's bgfx backend), and with the wgpu renderer bgfx had no device, so the first `bgfx::makeRef` dereferenced a null allocator. WO-150's contract says such a project is refused by name; nothing refused it. Each editor now refuses a renderer other than `forward-bgfx` right after the runtime starts, by name, and exits 1 before recording the project as last opened (found reviewing WO-146) | scripts/editor_smoke.py |
