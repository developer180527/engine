// ── ForwardPipeline: the colour pass ─────────────────────────────────────────
// View uniforms, the visible set, batch runs, per-item state, material binding
// (fixed-struct and data-driven), instanced runs, submeshes, debug lines.
//
// This was 274 lines inside an 812-line header, and it is where every change of
// the last month landed — instancing, the draw ceiling, the submit counters. It is
// its own unit now so that reading "how does a frame get submitted" does not mean
// reading program creation and shadow matrices first.
#include "render/pipeline/debug_lines.h"
#include <cstring>   // std::memcpy/std::strlen — libc++ pulls these in
#include "render/gpu_bgfx.h"   // toBgfx — renderer-internal, see G1
                     // transitively, libstdc++ does not, so the Linux legs
                     // are where a missing one surfaces
#include "render/forward_pipeline.h"
#include "render/pipeline/pass_states.h"
#include "render/pipeline/skin_gather.h"   // per-range bones (WO-053)
#include "render/clear_colour.h"

#include "core/profiler.h"

void ForwardPipeline::render(const RenderView& v, RenderContext& ctx) {
        // Lights are packed FIRST, because the shadow pass and the lighting
        // shader must agree on which slot is shadowed, and only packing knows
        // the packed slot numbering (rworld::PackedLights::shadowLightIndex).
        m_submitStats.reset();   // per view; the shadow pass counts into it too
        m_boundMat.reset();      // R7: no material carried over from another view
        const rworld::PackedLights lights = rworld::packLights(v.lights, v.ambient);
        { ENGINE_PROFILE_SCOPE("Render.shadow");
          renderShadow(v, ctx, lights); }

        const bgfx::ViewId id = v.baseViewId;

        bgfx::setViewFrameBuffer(id, gpu::toBgfx(v.target.fb));
        bgfx::setViewRect(id, 0, 0, v.target.w, v.target.h);

        // ── The clear colour, into a LINEAR target ──────────────────────────
        // Decoded, or the output encode would brighten it (0.102 grey would
        // display as ~0.35). HOW it is set — float palette for views 0..15, a
        // rounded packed colour above, because the palette is one per frame and
        // a shared slot takes another view's colour — is render/clear_colour.h's
        // decision, where colour_test pins it.
        uint16_t clearFlags = gpu::toBgfxClear(v.target.clearFlags);
        if (clearFlags & BGFX_CLEAR_COLOR) {
            const ViewClearColour c = viewClearColour(
                id, v.target.clearColor.x, v.target.clearColor.y,
                v.target.clearColor.z, v.target.clearColor.w);
            if (c.usePalette) {
                bgfx::setPaletteColor(c.slot, c.linear);
                // The palette overload switches the view to palette clearing
                // itself whenever a slot index is given (bgfx_p.h, Clear::set).
                bgfx::setViewClear(id, clearFlags, v.target.clearDepth, 0, c.slot);
            } else {
                bgfx::setViewClear(id, clearFlags, c.packedRgba,
                                   v.target.clearDepth, 0);
            }
        } else {
            bgfx::setViewClear(id, clearFlags, 0x000000ff, v.target.clearDepth, 0);
        }
        bgfx::setViewTransform(id, v.view.ptr(), v.proj.ptr());
        bgfx::touch(id);

        // Light packing lives in rworld::packLights now. It used to be ~30
        // lines here, which meant a project swapping the pipeline to change how
        // surfaces LOOK also had to reimplement the uniform layout — and the
        // layout was invisible to any test.
        bgfx::setUniform(m_uLights, lights.data, (uint16_t)lights.vec4Count());
        const float lp[4] = { lights.ambient, (float)lights.count, 0.0f, 0.0f };
        bgfx::setUniform(m_uLightParams, lp);
        bgfx::setUniform(m_uCamPos, v.camPos.ptr());
        bgfx::setUniform(m_uShadowMtx, m_shadowMtx);
        const float sp[4] = { m_hasShadowCaster ? 1.0f : 0.0f, SHADOW_BIAS,
                              1.0f / (float)SHADOW_SIZE, (float)m_shadowLightIndex };
        bgfx::setUniform(m_uShadowParams, sp);

        // Cull + key + sort. This is rworld::buildVisibleSet now: a pipeline is
        // a statement about how surfaces LOOK, and it should not have to own
        // visibility to make one. m_visible is reused across frames for its
        // capacity (buildVisibleSet clears it).
        { ENGINE_PROFILE_SCOPE("Render.cull");
            rworld::buildVisibleSet(v.world(), v.camera(), m_visible,
                                    &m_cullParallel);
        m_submitStats.itemsConsidered = m_visible.consideredCount;
        m_submitStats.itemsCulled     = m_visible.culledCount;

        } // Render.cull

        // ── Expand submesh ranges into their own draws ──────────────────────
        // The cull produces one draw per ITEM. A multi-material mesh needs one
        // draw per range, and each range must carry ITS OWN material in the key —
        // otherwise the sort groups by the item's material, submission binds
        // A,B,C per item, and neither instancing nor bind dedup can ever apply.
        //
        // Done here rather than in rworld because this is where Mesh* is legal:
        // world/ is deliberately GPU-free and never dereferences a Mesh, which is
        // what makes culling and sorting unit-testable. The cost is one pass plus
        // one extra radix sort over ~1.7x the entries on real content, and ZERO on
        // content without submeshes — that case skips both and uses the cull's
        // list as-is.
        const std::vector<rworld::VisibleDraw>* drawList = &m_visible.draws;
        { ENGINE_PROFILE_SCOPE("Render.expand");
          // SKINNED items are deliberately NOT expanded. Their bone palette is a
          // per-ITEM uniform (4.7 KB for 73 bones), uploaded once per item and
          // relied upon to persist across that item's submits — audit R4. Expanding
          // them scatters their ranges across the sorted list, so other items'
          // palettes land in between and each range needs its own re-upload: the
          // exact regression R4 fixed, re-introduced. Expansion buys them nothing
          // anyway, since skinned draws are excluded from instancing.
          auto expandable = [&](const RenderItem& it) {
              return !it.mesh->submeshes.empty()
                  && !(it.boneMatrices != nullptr && it.boneCount > 0);
          };
          bool anySub = false;
          for (const auto& d : m_visible.draws)
              if (expandable(v.items[d.index])) { anySub = true; break; }
          if (anySub) {
              m_drawList.clear();
              m_drawList.reserve(m_visible.draws.size() * 2);
              for (const auto& d : m_visible.draws) {
                  const RenderItem& it = v.items[d.index];
                  if (!expandable(it)) { m_drawList.push_back(d); continue; }
                  // Depth is already quantised in the key; only the material half
                  // is rebuilt, so ranges of one mesh sort next to each other and
                  // ranges sharing a material sort together across items.
                  const uint32_t depth = rworld::depthOf(d.key);
                  uint16_t si = 0;
                  for (const auto& sub : it.mesh->submeshes) {
                      const uint32_t matKey = sub.material.valid() ? sub.material.id
                                                                  : it.matKey;
                      rworld::VisibleDraw e;
                      e.key = rworld::withOpaqueDepthCode(
                                  rworld::opaqueKeyBase(matKey, it.meshKey), depth);
                      e.index   = d.index;
                      e.submesh = si++;
                      m_drawList.push_back(e);
                  }
              }
              rworld::sortDraws(m_drawList, m_drawScratch);
              drawList = &m_drawList;
          }
        }

        // Runs of consecutive draws sharing mesh, material AND submesh range —
        // counted over the EXPANDED list, because that is the list submission walks
        // and therefore what instancing can actually collapse. draws - batchRuns is
        // the saving, stated as a number rather than assumed (audit R5).
        for (std::size_t i = 0; i < drawList->size(); ) {
            i += rworld::batchRunLength(*drawList, i);
            ++m_submitStats.batchRuns;
        }

        ENGINE_PROFILE_SCOPE("Render.submit");

        // Walk RUNS, not individual draws. rworld::batchRunLength returns how
        // many consecutive sorted draws share mesh AND material — the sort key
        // was built so that adjacency means batchability (see world/sort_key.h),
        // and a run longer than 1 collapses into a single instanced submit.
        // Instancing is part of bgfx's renderer baseline since API 159 (every
        // backend has it, and BGFX_CAPS_INSTANCING is gone), so a run is
        // instanced whenever it can be; what still falls back to per-draw is a
        // run the instance buffer cannot hold.
        for (std::size_t di = 0; di < drawList->size(); ) {
            const rworld::VisibleDraw& d = (*drawList)[di];
            const std::size_t runLen = rworld::batchRunLength(*drawList, di);
            const RenderItem& it = v.items[d.index];
            const uint64_t state = passstate::opaque(it.mesh->doubleSided);

            // Select skinned or static program
            const bool skinned = it.boneMatrices != nullptr && it.boneCount > 0;
            // The default. A data-driven material overrides it with its own
            // shader's program — which is what "a project defines its own look"
            // actually means at the draw call.
            const bgfx::ProgramHandle defaultProg = skinned ? m_skinnedProgram : m_program;
            bgfx::ProgramHandle drawProgram = defaultProg;

            // ONCE PER ITEM, not per submesh (audit R4). A bone palette belongs
            // to the skinned MESH, so every submesh of it wants the same values;
            // uploading inside bindMaterial re-sent the whole thing for each
            // range, every frame — 73 bones is 4.7 KB memcpy'd into the frame's
            // uniform buffer per submesh, for identical data.
            //
            // Safe to hoist because bgfx uniform VALUES persist across submits:
            // setUniform records an update, submit applies it, and it stays in
            // effect until something overwrites it. BGFX_DISCARD_STATE discards
            // the pending update RANGE, not the applied values — which is why the
            // view-level uniforms above (lights, camPos, shadow) can also be set
            // once before this loop and still reach every draw.
            // A mesh with bone maps (WO-053) gathers per range instead, below:
            // each range's vertices index its own map.
            const bool mapped = skinned && !it.mesh->boneMap.empty();
            if (skinned) ++m_submitStats.skinnedItems;
            if (mapped) ++m_submitStats.skinnedMappedItems;
            if (skinned && !mapped) {
                const skin::Upload up = skin::gatherBones(it.boneMatrices, (uint32_t)it.boneCount, nullptr, 0,
                                                          m_boneScratch);
                bgfx::setUniform(m_uBoneMatrices, up.matrices, (uint16_t)(up.count * 4));
                ++m_submitStats.bonePaletteUploads;   // ONCE per item — R4
                m_submitStats.bonesUploaded += up.count;
            }

            // Resolve ONE material handle to its uniforms/textures + bind. Runs
            // per submesh, so a merged multi-material mesh draws each range with
            // its OWN material (falling back to the item's material when unset)
            // instead of the whole mesh sharing a single material.
            auto bindMaterial = [&](MaterialHandle mh) {
                // Resolving the handle is cheap (a vector index) and the fixed path
                // below needs `mat` only when it actually re-uploads; the
                // data-driven path needs it every draw.
                const Material* mat = mh.valid() ? ctx.materials.getMaterial(mh) : nullptr;

                // ── Data-driven: a cooked .material ─────────────────────────
                // Upload what the cook produced. No name lookup, no defaulting,
                // no validation — all of that happened offline against the
                // shader's declared interface, and repeating it here would be a
                // second source of truth that can drift from the first.
                if (mat) {
                    const bgfx::ProgramHandle mp = programFor(*mat, ctx);
                    if (bgfx::isValid(mp)) {
                        // ── R7 dedup, carried over to the one path ──────
                        // Only the UNIFORM uploads are skippable: in bgfx a
                        // uniform VALUE persists until something overwrites it,
                        // whereas setTexture/setState/setTransform/
                        // setVertexBuffer are per-draw encoder state that
                        // submit() discards — so those are re-issued below every
                        // draw regardless.
                        //
                        // The old data-driven path deliberately did NOT dedup,
                        // on the grounds that R7 had measured as saving nothing.
                        // That measurement came from a scene where binds were
                        // already 1:1 with draws. On a scene with real content
                        // (a submeshed car + pistol) the pre-migration fixed
                        // path did 2 binds for 6 draws and this path did 6 —
                        // so it does work, and the earlier conclusion was drawn
                        // from a scene that could not show it.
                        const bool matChanged = !m_boundMat.holds(mh.id);
                        if (matChanged) {
                            ++m_submitStats.materialBinds;
                            for (const auto& b : mat->blocks) {
                                if (b.values.empty()) continue;
                                const bgfx::UniformHandle u = ctx.shaders->uniform(
                                    b.name, bgfx::UniformType::Vec4,
                                    (uint16_t)(b.values.size() / 4));
                                bgfx::setUniform(u, b.values.data(),
                                                 (uint16_t)(b.values.size() / 4));
                            }
                        }
                        // Every DECLARED sampler binds, set or not: an unbound
                        // stage keeps whatever the previous draw left there.
                        // Re-issued per draw because setTexture is encoder state.
                        float texFlags[4] = { 0, 0, 0, 0 };
                        for (const auto& tb : mat->textureBinds) {
                            const Texture* t = tb.texture.valid()
                                             ? ctx.textures.getTexture(tb.texture) : nullptr;
                            // ctx's fallbacks are the RENDERER's own bgfx
                            // textures; an asset texture is a gpu:: handle.
                            // Converting here rather than storing bgfx in
                            // Texture is the whole point of G1.
                            const bgfx::TextureHandle h = gpu::toBgfx(
                                t ? t->handle
                                  : (tb.fallback == "flatNormal" ? ctx.flatNormalTex
                                                                 : ctx.whiteTex));
                            bgfx::setTexture((uint8_t)tb.stage,
                                ctx.shaders->uniform(tb.uniform,
                                                     bgfx::UniformType::Sampler),
                                h);
                            // Engine-driven, never authored: which optional
                            // maps are actually resident. Kept out of the
                            // material's own vec4 (see fs_triangle.sc) because a
                            // material block owns its whole register.
                            if (t && tb.stage == 0) texFlags[0] = 1.0f;
                            if (t && tb.stage == 1) texFlags[1] = 1.0f;
                        }
                        // A uniform, so it rides with the material — but it is
                        // computed from the walk above, which has to happen
                        // anyway for setTexture.
                        if (matChanged) {
                            bgfx::setUniform(m_uTexFlags, texFlags);
                            m_boundMat.id = mh.id;
                        }
                        bgfx::setTexture(2, m_sShadowMap, bgfx::isValid(m_shadowMap) ? m_shadowMap : m_noShadowMap);
                        bgfx::setState(mat->doubleSided ? passstate::opaque(true) : state);
                        bgfx::setTransform(it.model.ptr());
                        bgfx::setVertexBuffer(0, gpu::toBgfx(it.mesh->vbh));
                        // Once per material. The difference between "the
                        // .cmat loaded" and "the .cmat is what you are looking
                        // at" is exactly this branch being taken.
                        if (m_boundDataDriven.insert(mat->shaderName + "/"
                                + std::to_string(mh.id)).second)
                            LOG_INFO("Renderer",
                                     "data-driven bind: material %u on shader "
                                     "\"%s\" (%zu block(s), %zu texture(s))",
                                     mh.id, mat->shaderName.c_str(),
                                     mat->blocks.size(),
                                     mat->textureBinds.size());
                        // A skinned draw keeps the skinned program. The material
                        // decides uniforms and textures, never the vertex stage:
                        // a material's program (the built-in one for a material
                        // with no named shader) skins nothing, so taking it drew
                        // every textured character in its raw bind pose, the
                        // palette uploaded and ignored. No cooked shader has a
                        // skinned variant yet; a named one on a skinned mesh is
                        // reported once and drawn with the built-in skinning.
                        if (skinned && mat->shaderName.size()
                            && m_skinnedOwnShader.insert(mat->shaderName).second)
                            LOG_WARN("Renderer",
                                     "shader \"%s\" has no skinned variant; skinned "
                                     "meshes using it draw with the built-in program",
                                     mat->shaderName.c_str());
                        // The same for an instanced run (BUG-0256): taking the
                        // material's program drew the run's first object
                        // alone, at its own transform, and none of the rest.
                        // A run instances only on the built-in program
                        // (`instanceable`), so the instanced variant is it.
                        drawProgram = skinned ? defaultProg : m_instancing ? m_instancedProgram : mp;
                        return;
                    }
                    // programFor() cannot fail any more: it falls back to the
                    // compiled-in program, which declares the same uniforms. The
                    // branch stays because an invalid handle would otherwise
                    // submit a draw with no program at all.
                }

                // Reached only when there is no material at all — an entity
                // whose MaterialHandle never resolved. Bind the defaults so the
                // draw renders as untextured white rather than inheriting
                // whatever the previous draw left in the registers.
                //
                // THIS IS NOT THE OLD FIXED PATH. That path uploaded a material's
                // values from dedicated struct fields, in parallel with the
                // block path, and which of the two ran depended on where the
                // material came from. There is one upload path now; this is its
                // null case.
                if (!m_boundMat.holds(UINT32_MAX - 1)) {
                    const float params[4]   = { 0.0f, 0.7f, 0.0f, 0.0f };
                    const float texFlags[4] = { 0, 0, 0, 0 };
                    const float factor[4]   = { 1, 1, 1, 1 };
                    bgfx::setUniform(m_uTexFlags, texFlags);
                    bgfx::setUniform(m_uParams, params);
                    bgfx::setUniform(m_uColorFactor, factor);
                    m_boundMat.id   = UINT32_MAX - 1;
                    m_boundMat.base = gpu::toBgfx(ctx.whiteTex);
                    m_boundMat.norm = gpu::toBgfx(ctx.flatNormalTex);
                    ++m_submitStats.materialBinds;
                }
                bindDrawState(m_boundMat.base, m_boundMat.norm, state, it);
            };

            if (drawBudgetExhausted()) { ++di; continue; }

            // ── Instanced run ───────────────────────────────────────────────
            // Restricted on purpose. Skinned items carry a per-item bone palette
            // in uniforms, so they cannot share a submit. Submeshes need per-range
            // index draws. A data-driven material supplies its OWN program, which
            // is not the instanced variant — instancing it would silently render
            // with the wrong shader, so those fall through to per-draw.

            // The index range this draw covers, and the material that owns it.
            const bool whole = d.submesh == rworld::VisibleDraw::kWholeMesh
                            || d.submesh >= it.mesh->submeshes.size();
            const SubmeshRange* sub = whole ? nullptr
                                            : &it.mesh->submeshes[d.submesh];
            const MaterialHandle drawMat =
                (sub && sub->material.valid()) ? sub->material : it.material;
            // SUBMESHED MESHES CAN NOW INSTANCE. batchRunLength requires the whole
            // run to share the same submesh ordinal, so every instance in the run
            // draws the same index range with the same material — which is exactly
            // the condition instancing needs. Before submesh expansion this had to
            // exclude them, and that single clause is why 96 of the kit's 176 meshes
            // never instanced. The material asked is the one the range draws
            // with, not the item's (BUG-0257): a range with its own shader under
            // a plain item material instanced on the built-in program.
            const Material* runMat = drawMat.valid()
                ? ctx.materials.getMaterial(drawMat) : nullptr;
            const bool instanceable =
                   runLen > 1 && !skinned
                && !(runMat && usesOwnProgram(*runMat, ctx))
                && bgfx::isValid(m_instancedProgram);

            if (instanceable) {
                const uint16_t stride = 64;               // one mat4 per instance
                const uint32_t want   = (uint32_t)runLen;
                const uint32_t avail  =
                    bgfx::getAvailInstanceDataBuffer(want, stride);
                if (avail > 1) {
                    bgfx::InstanceDataBuffer idb;
                    bgfx::allocInstanceDataBuffer(&idb, avail, stride);
                    uint8_t* dst = idb.data;
                    for (uint32_t k = 0; k < avail; ++k) {
                        const RenderItem& ri = v.items[(*drawList)[di + k].index];
                        std::memcpy(dst, ri.model.ptr(), stride);
                        dst += stride;
                    }
                    m_instancing = true;
                    drawProgram = m_instancedProgram;
                    bindMaterial(drawMat);               // shared by the whole run
                    bgfx::setInstanceDataBuffer(&idb);
                    if (sub) bgfx::setIndexBuffer(gpu::toBgfx(it.mesh->ibh), sub->indexOffset,
                                                  sub->indexCount);
                    else     bgfx::setIndexBuffer(gpu::toBgfx(it.mesh->ibh));
                    bgfx::submit(id, drawProgram);
                    m_instancing = false;
                    ++m_submitStats.draws;
                    if (sub) ++m_submitStats.submeshDraws;
                    ++m_submitStats.instancedDraws;
                    m_submitStats.instancedItems += avail;
                    di += avail;
                    continue;
                }
                // Instance buffer exhausted this frame — fall through to
                // per-draw rather than dropping the objects.
                if (!m_warnedInstanceBuf) {
                    m_warnedInstanceBuf = true;
                    LOG_WARN("Renderer",
                             "instance data buffer exhausted (%u of %u instances "
                             "available) — this run and later ones submit per-draw, "
                             "so the draw count for this frame is higher than the "
                             "batch runs suggest", avail, want);
                }
            }

            // One draw per list entry — EXCEPT an unexpanded multi-range item, which
            // today means a skinned one (see `expandable`). That still needs its
            // ranges walked here, which is safe because its palette was uploaded
            // once above and persists across these submits.
            if (!sub && !it.mesh->submeshes.empty()) {
                // The last map uploaded: a range with the same one (identical
                // maps share their table run) draws on the values in place.
                int32_t uploadedMap = -1;
                for (const auto& sm : it.mesh->submeshes) {
                    if (drawBudgetExhausted()) break;
                    if (mapped && sm.boneMapCount && (int32_t)sm.boneMapOffset != uploadedMap &&
                        (size_t)sm.boneMapOffset + sm.boneMapCount <= it.mesh->boneMap.size()) {
                        const skin::Upload up = skin::gatherBones(it.boneMatrices, (uint32_t)it.boneCount,
                                                                  it.mesh->boneMap.data() + sm.boneMapOffset,
                                                                  sm.boneMapCount, m_boneScratch);
                        bgfx::setUniform(m_uBoneMatrices, up.matrices, (uint16_t)(up.count * 4));
                        uploadedMap = sm.boneMapOffset;
                        ++m_submitStats.boneMapGathers;
                        m_submitStats.bonesUploaded += up.count;
                    } else if (mapped && !sm.boneMapCount && uploadedMap != -2) {
                        // A range without a map in a mesh with maps (the
                        // cook writes none, the loader allows it): its joints
                        // index the skeleton, so it gets the palette as it is.
                        const skin::Upload up = skin::gatherBones(it.boneMatrices, (uint32_t)it.boneCount,
                                                                  nullptr, 0, m_boneScratch);
                        bgfx::setUniform(m_uBoneMatrices, up.matrices, (uint16_t)(up.count * 4));
                        uploadedMap = -2;
                        ++m_submitStats.boneMapGathers;
                        m_submitStats.bonesUploaded += up.count;
                    }
                    drawProgram = defaultProg;   // a data-driven range must not leak
                    bindMaterial(sm.material.valid() ? sm.material : it.material);
                    bgfx::setIndexBuffer(gpu::toBgfx(it.mesh->ibh), sm.indexOffset, sm.indexCount);
                    bgfx::submit(id, drawProgram);
                    ++m_submitStats.draws;
                    ++m_submitStats.submeshDraws;
                    if (skinned) ++m_submitStats.skinnedDraws;
                    if (skinned && drawProgram.idx == m_skinnedProgram.idx) ++m_submitStats.skinnedProgramDraws;
                }
                ++di;
                continue;
            }

            drawProgram = defaultProg;
            bindMaterial(drawMat);
            if (sub) bgfx::setIndexBuffer(gpu::toBgfx(it.mesh->ibh), sub->indexOffset,
                                          sub->indexCount);
            else     bgfx::setIndexBuffer(gpu::toBgfx(it.mesh->ibh));
            bgfx::submit(id, drawProgram);
            ++m_submitStats.draws;
            if (sub) ++m_submitStats.submeshDraws;
            if (skinned) ++m_submitStats.skinnedDraws;
            if (skinned && drawProgram.idx == m_skinnedProgram.idx) ++m_submitStats.skinnedProgramDraws;
            ++di;
        }

        submitDebugLines(id, ctx);   // debug lines last, drawn over the meshes
    }

// PER-DRAW state only. Everything here is discarded by submit(), so it must be
// re-issued for every draw — which is exactly why the material UNIFORMS were split
// out of it (R7): those persist, these do not.
void ForwardPipeline::bindDrawState(bgfx::TextureHandle base,
              bgfx::TextureHandle norm, uint64_t state, const RenderItem& it) {
        bgfx::setTexture(0, m_sBaseColor, base);
        bgfx::setTexture(1, m_sNormalMap, norm);
        bgfx::setTexture(2, m_sShadowMap, bgfx::isValid(m_shadowMap) ? m_shadowMap : m_noShadowMap);
        bgfx::setState(state);
        // INSTANCED draws must not set a transform: the model matrix arrives as
        // instance data (vs_instanced.sc), and a setTransform here would be
        // ignored by that shader while still costing a matrix-cache slot.
        if (!m_instancing) bgfx::setTransform(it.model.ptr());
        bgfx::setVertexBuffer(0, gpu::toBgfx(it.mesh->vbh));
    }

void ForwardPipeline::submitDebugLines(bgfx::ViewId id, RenderContext& ctx) {
        if (!ctx.debugDraw || ctx.debugDraw->empty() || !bgfx::isValid(m_lineProgram)) return;
        const auto& verts = ctx.debugDraw->vertices();
        const uint32_t want = (uint32_t)std::min<size_t>(verts.size(), UINT32_MAX);
        // What fits: the engine's ceiling, then what bgfx's transient pool can
        // give, rounded down to whole lines. This used to draw ALL or NOTHING,
        // silently: a frame with one line too many lost every line in it.
        uint32_t count = std::min(want, kMaxDebugLineVertices);
        count = std::min(count, bgfx::getAvailTransientVertexBuffer(count, m_lineLayout));
        count &= ~1u;
        m_submitStats.debugLineVertices        += count;
        m_submitStats.debugLineVerticesDropped += want - count;
        if (count < want && m_debugLinesReportedFrame != ctx.frameNo) {
            m_debugLinesReportedFrame = ctx.frameNo;   // once per frame, not per view
            LOG_WARN("Renderer", "debug lines: %u of %u vertices drawn this frame, the rest "
                     "DROPPED (%s)", count, want,
                     want > kMaxDebugLineVertices
                         ? "past the per-frame ceiling; something is drawing without bound"
                         : "the transient vertex pool could not give more");
        }
        if (count == 0) return;
        bgfx::TransientVertexBuffer tvb;
        bgfx::allocTransientVertexBuffer(&tvb, count, m_lineLayout);
        // Converted to this renderer's line layout (debug_lines.h, WO-087).
        render::toLineVertices(verts.data(), count, reinterpret_cast<render::LineVertex*>(tvb.data));
        bgfx::setVertexBuffer(0, &tvb);
        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A
                       | BGFX_STATE_DEPTH_TEST_LESS | BGFX_STATE_PT_LINES);
        bgfx::submit(id, m_lineProgram);
    }
