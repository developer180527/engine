// wgpu_forward.cpp — the opaque and output passes on wgpu. See wgpu_forward.h.
#include "render/wgpu/wgpu_forward.h"

#include <cmath>
#include <cstring>
#include <functional>

#include <bx/math.h>

#include "core/jobs/jobs.h"
#include "core/cube_lut.h"
#include "core/logger.h"
#include "core/profiler.h"
#include "render/material.h"
#include "render/material_registry.h"
#include "render/mesh.h"
#include "core/debug_draw.h"
#include "render/pipeline/debug_lines.h"
#include "render/pipeline/skin_gather.h"
#include "render/submesh_expand.h"
#include "render/texture.h"
#include "render/texture_registry.h"
#include "render/world/shadow_setup.h"
#include "render/wgpu/wgpu_gpu.h"

#include <wgpu.h>   // wgpuDevicePoll

#include <assetlib/mesh_asset.h>

namespace wgpufwd {
namespace {

// shaders/standard.slang and shaders/output.slang, compiled to WGSL as the
// engine builds (cmake/EngineSlang.cmake).
#include "wgpu/standard_wgsl.h"
#include "wgpu/output_wgsl.h"
#include "wgpu/lines_wgsl.h"

constexpr WGPUTextureFormat kHdrFormat = WGPUTextureFormat_RGBA16Float;
constexpr WGPUTextureFormat kDepthFormat = WGPUTextureFormat_Depth32Float;

// The layouts standard.slang declares (std140 / std430; all float4-aligned).
// Frame, in floats: viewProj 0, camPos 16, lightParams 20, lightViewProj 24,
// shadowMtx 40, shadowParams 56, lights 60.
constexpr uint32_t kLightViewProj = 24, kShadowMtx = 40, kShadowParams = 56, kLights = 60;
constexpr uint64_t kFrameBytes = 4 * (kLights + 16 * rworld::kMaxLights);
constexpr uint32_t kDrawFloats = 20;      // model (4 columns) + material, 3 pad
constexpr uint32_t kMaterialFloats = 12;  // colorFactor, params, texFlags

// The vertex inputs the standard shader reads, at its WGSL locations.
struct Input { assetlib::VertexFlags flag; uint32_t location; uint32_t defaultOffset; };
constexpr Input kInputs[] = {
    {assetlib::VF_POSITION, 0, 0},
    {assetlib::VF_NORMAL, 1, 0},
    {assetlib::VF_TANGENT, 2, 12},
    {assetlib::VF_UV0, 3, 28},
};
// A skinned item's two more, at vsSkinned's locations (vsShadowSkinned reads
// them at 1 and 2). A mesh without both draws as a static one.
constexpr uint32_t kSkinFlags = assetlib::VF_JOINTS | assetlib::VF_WEIGHTS;
constexpr Input kSkinInputs[] = {
    {assetlib::VF_JOINTS, 4, 0},
    {assetlib::VF_WEIGHTS, 5, 0},
};
// What an input reads when the mesh does not carry it, from a buffer read
// with a stride of 0: normal +Y, tangent +X (right-handed), uv 0.
constexpr float kDefaults[12] = {0, 1, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0};

WGPUStringView sv(const char* s) { return WGPUStringView{s, WGPU_STRLEN}; }

WGPUShaderModule module(WGPUDevice device, const char* wgsl, const char* label) {
    WGPUShaderSourceWGSL src = WGPU_SHADER_SOURCE_WGSL_INIT;
    src.code = sv(wgsl);
    WGPUShaderModuleDescriptor smd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    smd.nextInChain = &src.chain;
    smd.label = sv(label);
    return wgpuDeviceCreateShaderModule(device, &smd);
}

WGPUBindGroupLayoutEntry bufferEntry(uint32_t binding, WGPUShaderStage stages, WGPUBufferBindingType type) {
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = binding;
    e.visibility = stages;
    e.buffer.type = type;
    return e;
}
WGPUBindGroupLayoutEntry textureEntry(uint32_t binding) {
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = binding;
    e.visibility = WGPUShaderStage_Fragment;
    e.texture.sampleType = WGPUTextureSampleType_Float;
    e.texture.viewDimension = WGPUTextureViewDimension_2D;
    return e;
}
WGPUBindGroupLayoutEntry depthTextureEntry(uint32_t binding) {
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = binding;
    e.visibility = WGPUShaderStage_Fragment;
    e.texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;   // loaded, never filtered
    e.texture.viewDimension = WGPUTextureViewDimension_2D;
    return e;
}
WGPUBindGroupLayoutEntry volumeEntry(uint32_t binding) {
    WGPUBindGroupLayoutEntry e = textureEntry(binding);
    e.texture.viewDimension = WGPUTextureViewDimension_3D;
    return e;
}
WGPUBindGroupLayoutEntry samplerEntry(uint32_t binding) {
    WGPUBindGroupLayoutEntry e = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
    e.binding = binding;
    e.visibility = WGPUShaderStage_Fragment;
    e.sampler.type = WGPUSamplerBindingType_Filtering;
    return e;
}
WGPUBindGroupLayout groupLayout(WGPUDevice device, std::initializer_list<WGPUBindGroupLayoutEntry> entries) {
    WGPUBindGroupLayoutDescriptor d = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    d.entryCount = entries.size();
    d.entries = entries.begin();
    return wgpuDeviceCreateBindGroupLayout(device, &d);
}
WGPUPipelineLayout pipelineLayout(WGPUDevice device, std::initializer_list<WGPUBindGroupLayout> groups) {
    WGPUPipelineLayoutDescriptor d = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    d.bindGroupLayoutCount = groups.size();
    d.bindGroupLayouts = groups.begin();
    return wgpuDeviceCreatePipelineLayout(device, &d);
}

WGPUBindGroupEntry bufferBinding(uint32_t binding, WGPUBuffer buffer, uint64_t size) {
    WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
    e.binding = binding;
    e.buffer = buffer;
    e.size = size;
    return e;
}
WGPUBindGroupEntry viewBinding(uint32_t binding, WGPUTextureView view) {
    WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
    e.binding = binding;
    e.textureView = view;
    return e;
}
WGPUBindGroupEntry samplerBinding(uint32_t binding, WGPUSampler sampler) {
    WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
    e.binding = binding;
    e.sampler = sampler;
    return e;
}
WGPUBindGroup group(WGPUDevice device, WGPUBindGroupLayout layout, std::initializer_list<WGPUBindGroupEntry> entries) {
    WGPUBindGroupDescriptor d = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    d.layout = layout;
    d.entryCount = entries.size();
    d.entries = entries.begin();
    return wgpuDeviceCreateBindGroup(device, &d);
}

WGPUBuffer buffer(WGPUDevice device, uint64_t bytes, WGPUBufferUsage usage, const char* label) {
    WGPUBufferDescriptor d = WGPU_BUFFER_DESCRIPTOR_INIT;
    d.label = sv(label);
    d.size = bytes;
    d.usage = usage | WGPUBufferUsage_CopyDst;
    return wgpuDeviceCreateBuffer(device, &d);
}

template <class T> void releaseIf(T& h, void (*fn)(T)) { if (h) fn(h); h = nullptr; }

} // namespace

bool ForwardPass::init(WGPUDevice device, WGPUQueue queue, WGPUTextureFormat targetFormat,
                       const Fallbacks& fallbacks, std::string& why) {
    m_device = device;
    m_queue = queue;
    m_targetFormat = targetFormat;
    m_fallbacks = fallbacks;
    m_standard = module(device, kStandardWgsl, "forward-wgpu standard");
    m_output = module(device, kOutputWgsl, "forward-wgpu output");
    m_lines = module(device, kLinesWgsl, "forward-wgpu lines");
    if (!m_standard || !m_output || !m_lines) { why = "a forward-wgpu shader did not compile"; return false; }

    const WGPUShaderStage vf = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    m_frameLayout = groupLayout(device, {
        bufferEntry(0, vf, WGPUBufferBindingType_Uniform),
        bufferEntry(1, WGPUShaderStage_Vertex, WGPUBufferBindingType_ReadOnlyStorage),
        bufferEntry(2, WGPUShaderStage_Fragment, WGPUBufferBindingType_ReadOnlyStorage),
        bufferEntry(3, WGPUShaderStage_Vertex, WGPUBufferBindingType_ReadOnlyStorage)});
    m_materialLayout = groupLayout(device, {textureEntry(0), textureEntry(1), samplerEntry(2)});
    m_outputLayout = groupLayout(device, {
        bufferEntry(0, WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform),
        textureEntry(1), samplerEntry(2), volumeEntry(3), samplerEntry(4)});
    m_shadowLayout = groupLayout(device, {depthTextureEntry(0)});
    m_sceneLayout = pipelineLayout(device, {m_frameLayout, m_materialLayout, m_shadowLayout});
    m_casterLayout = pipelineLayout(device, {m_frameLayout});
    m_outputPipelineLayout = pipelineLayout(device, {m_outputLayout});

    m_frame = buffer(device, kFrameBytes, WGPUBufferUsage_Uniform, "forward-wgpu frame");
    m_display = buffer(device, 64, WGPUBufferUsage_Uniform, "forward-wgpu display");
    m_defaults = buffer(device, sizeof kDefaults, WGPUBufferUsage_Vertex, "forward-wgpu vertex defaults");
    if (m_defaults) wgpuQueueWriteBuffer(queue, m_defaults, 0, kDefaults, sizeof kDefaults);
    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    m_point = wgpuDeviceCreateSampler(device, &sd);   // nearest, clamped
    sd.magFilter = WGPUFilterMode_Linear;
    sd.minFilter = WGPUFilterMode_Linear;
    m_lutSampler = wgpuDeviceCreateSampler(device, &sd);   // trilinear within the volume, clamped
    {   // No grade: an identity 2^3, bound so the layout never changes.
        CubeLut identity;
        identity.size = 2;
        for (int b = 0; b < 2; ++b)
            for (int g = 0; g < 2; ++g)
                for (int r = 0; r < 2; ++r) identity.rgb.insert(identity.rgb.end(), {float(r), float(g), float(b)});
        m_identityLut = uploadLut(identity);
    }
    {   // The stand-in shadow map: bound until a light casts, never read.
        WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
        td.label = sv("forward-wgpu no shadow");
        td.size = {1, 1, 1};
        td.format = kDepthFormat;
        td.usage = WGPUTextureUsage_TextureBinding;
        m_noShadow = wgpuDeviceCreateTexture(device, &td);
        m_noShadowView = m_noShadow ? wgpuTextureCreateView(m_noShadow, nullptr) : nullptr;
        if (m_noShadowView) m_shadowGroup = group(device, m_shadowLayout, {viewBinding(0, m_noShadowView)});
    }
    m_defaultGroup = group(device, m_materialLayout, {
        viewBinding(0, fallbacks.white), viewBinding(1, fallbacks.flatNormal),
        samplerBinding(2, fallbacks.linear)});

    WGPUColorTargetState ct = WGPU_COLOR_TARGET_STATE_INIT;
    ct.format = targetFormat;
    WGPUFragmentState fs = WGPU_FRAGMENT_STATE_INIT;
    fs.module = m_output;
    fs.entryPoint = sv("fsMain");
    fs.targetCount = 1;
    fs.targets = &ct;
    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.label = sv("forward-wgpu output");
    pd.layout = m_outputPipelineLayout;
    pd.vertex.module = m_output;
    pd.vertex.entryPoint = sv("vsMain");
    pd.fragment = &fs;
    m_outputPipeline = wgpuDeviceCreateRenderPipeline(device, &pd);

    {   // Debug lines: bgfx's line state (depth test Less, no depth write, line list).
        m_linesGroupLayout = groupLayout(device, {bufferEntry(0, WGPUShaderStage_Vertex, WGPUBufferBindingType_Uniform)});
        m_linesLayout = pipelineLayout(device, {m_linesGroupLayout});
        m_lineGroup = group(device, m_linesGroupLayout, {bufferBinding(0, m_frame, kFrameBytes)});
        WGPUVertexAttribute la[2] = {WGPU_VERTEX_ATTRIBUTE_INIT, WGPU_VERTEX_ATTRIBUTE_INIT};
        la[0].format = WGPUVertexFormat_Float32x3;
        la[0].offset = 0;
        la[0].shaderLocation = 0;
        la[1].format = WGPUVertexFormat_Unorm8x4;
        la[1].offset = 12;
        la[1].shaderLocation = 1;
        WGPUVertexBufferLayout lvb = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
        lvb.stepMode = WGPUVertexStepMode_Vertex;
        lvb.arrayStride = sizeof(render::LineVertex);
        lvb.attributeCount = 2;
        lvb.attributes = la;
        WGPUColorTargetState lct = WGPU_COLOR_TARGET_STATE_INIT;
        lct.format = kHdrFormat;
        WGPUFragmentState lfs = WGPU_FRAGMENT_STATE_INIT;
        lfs.module = m_lines;
        lfs.entryPoint = sv("fsMain");
        lfs.targetCount = 1;
        lfs.targets = &lct;
        WGPUDepthStencilState lds = WGPU_DEPTH_STENCIL_STATE_INIT;
        lds.format = kDepthFormat;
        lds.depthWriteEnabled = WGPUOptionalBool_False;
        lds.depthCompare = WGPUCompareFunction_Less;
        WGPURenderPipelineDescriptor lpd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
        lpd.label = sv("forward-wgpu lines");
        lpd.layout = m_linesLayout;
        lpd.vertex.module = m_lines;
        lpd.vertex.entryPoint = sv("vsMain");
        lpd.vertex.bufferCount = 1;
        lpd.vertex.buffers = &lvb;
        lpd.primitive.topology = WGPUPrimitiveTopology_LineList;
        lpd.depthStencil = &lds;
        lpd.fragment = &lfs;
        m_linePipeline = wgpuDeviceCreateRenderPipeline(device, &lpd);
    }

    m_parallel = [](uint32_t count, uint32_t grain, const std::function<void(uint32_t, uint32_t)>& fn) {
        if (!jobs::initialized()) { fn(0, count); return; }
        jobs::parallelFor("Cull.range", count, grain, fn);
    };

    if (!m_linePipeline || !m_lineGroup || !m_frameLayout || !m_materialLayout || !m_outputLayout || !m_shadowLayout || !m_casterLayout ||
        !m_shadowGroup || !m_frame || !m_display ||
        !m_defaults || !m_point || !m_lutSampler || !m_identityLut.view || !m_defaultGroup || !m_outputPipeline || !pipelineFor(assetlib::VF_POSITION | assetlib::VF_NORMAL | assetlib::VF_TANGENT | assetlib::VF_UV0, false, false)) {
        why = "the forward pass's objects could not be made (see wgpu's error above)";
        return false;
    }
    return true;
}

void ForwardPass::release() {
    for (auto& [k, p] : m_pipelines) wgpuRenderPipelineRelease(p);
    m_pipelines.clear();
    for (auto& [k, p] : m_shadowPipelines) wgpuRenderPipelineRelease(p);
    m_shadowPipelines.clear();
    releaseIf(m_shadowGroup, wgpuBindGroupRelease);
    releaseIf(m_shadowView, wgpuTextureViewRelease);
    releaseIf(m_noShadowView, wgpuTextureViewRelease);
    releaseIf(m_shadowMap, wgpuTextureRelease);
    releaseIf(m_noShadow, wgpuTextureRelease);
    m_shadowMapSize = 0;
    m_shadowActive = false;
    releaseIf(m_casterLayout, wgpuPipelineLayoutRelease);
    releaseIf(m_shadowLayout, wgpuBindGroupLayoutRelease);
    for (auto& [k, e] : m_materialGroups) wgpuBindGroupRelease(e.group);
    m_materialGroups.clear();
    releaseIf(m_defaultGroup, wgpuBindGroupRelease);
    releaseIf(m_frameGroup, wgpuBindGroupRelease);
    releaseIf(m_outputGroup, wgpuBindGroupRelease);
    releaseIf(m_outputPipeline, wgpuRenderPipelineRelease);
    releaseIf(m_linePipeline, wgpuRenderPipelineRelease);
    releaseIf(m_linesLayout, wgpuPipelineLayoutRelease);
    releaseIf(m_lineGroup, wgpuBindGroupRelease);
    releaseIf(m_linesGroupLayout, wgpuBindGroupLayoutRelease);
    releaseIf(m_lineVertices, wgpuBufferRelease);
    releaseIf(m_lines, wgpuShaderModuleRelease);
    m_lineCap = 0;
    m_lineCount = 0;
    if (m_queryMapping && m_queryRead) wgpuBufferUnmap(m_queryRead);
    releaseIf(m_queries, wgpuQuerySetRelease);
    releaseIf(m_queryResolve, wgpuBufferRelease);
    releaseIf(m_queryRead, wgpuBufferRelease);
    m_queryCopied = m_queryMapping = false;
    m_gpuMs = -1.0;
    releaseIf(m_hdrView, wgpuTextureViewRelease);
    releaseIf(m_depthView, wgpuTextureViewRelease);
    releaseIf(m_hdr, wgpuTextureRelease);
    releaseIf(m_depth, wgpuTextureRelease);
    releaseIf(m_point, wgpuSamplerRelease);
    releaseIf(m_lutSampler, wgpuSamplerRelease);
    for (Lut* l : {&m_identityLut, &m_lut}) {
        releaseIf(l->view, wgpuTextureViewRelease);
        releaseIf(l->texture, wgpuTextureRelease);
        l->source.reset();
    }
    m_outputLutView = nullptr;
    for (WGPUBuffer* b : {&m_frame, &m_display, &m_defaults, &m_draws, &m_materials, &m_bones})
        releaseIf(*b, wgpuBufferRelease);
    m_drawsCap = m_materialsCap = m_bonesCap = 0;
    releaseIf(m_sceneLayout, wgpuPipelineLayoutRelease);
    releaseIf(m_outputPipelineLayout, wgpuPipelineLayoutRelease);
    releaseIf(m_frameLayout, wgpuBindGroupLayoutRelease);
    releaseIf(m_materialLayout, wgpuBindGroupLayoutRelease);
    releaseIf(m_outputLayout, wgpuBindGroupLayoutRelease);
    releaseIf(m_standard, wgpuShaderModuleRelease);
    releaseIf(m_output, wgpuShaderModuleRelease);
    m_w = m_h = 0;
    m_prepared = false;
}

// One pipeline per vertex layout and face culling. The mesh's buffer is read
// at the standard shader's locations; an input the mesh lacks reads the
// defaults buffer (stride 0) instead.
WGPURenderPipeline ForwardPass::pipelineFor(uint32_t flags, bool doubleSided, bool skinned) {
    const PipelineKey key{flags, doubleSided, skinned};
    if (auto it = m_pipelines.find(key); it != m_pipelines.end()) return it->second;

    WGPUVertexAttribute meshAttrs[6], defaultAttrs[4];
    uint32_t nMesh = 0, nDefault = 0;
    if (skinned)
        for (const Input& in : kSkinInputs) {
            WGPUVertexAttribute a = WGPU_VERTEX_ATTRIBUTE_INIT;
            a.format = wgpugpu::vertexFormat(in.flag);
            a.shaderLocation = in.location;
            a.offset = assetlib::vertexAttributeOffset(flags, in.flag);
            meshAttrs[nMesh++] = a;
        }
    for (const Input& in : kInputs) {
        WGPUVertexAttribute a = WGPU_VERTEX_ATTRIBUTE_INIT;
        a.format = wgpugpu::vertexFormat(in.flag);
        a.shaderLocation = in.location;
        if (flags & in.flag) {
            a.offset = assetlib::vertexAttributeOffset(flags, in.flag);
            meshAttrs[nMesh++] = a;
        } else {
            a.offset = in.defaultOffset;
            defaultAttrs[nDefault++] = a;
        }
    }
    WGPUVertexBufferLayout vbl[2] = {WGPU_VERTEX_BUFFER_LAYOUT_INIT, WGPU_VERTEX_BUFFER_LAYOUT_INIT};
    vbl[0].stepMode = WGPUVertexStepMode_Vertex;
    vbl[0].arrayStride = assetlib::vertexStride(flags);
    vbl[0].attributeCount = nMesh;
    vbl[0].attributes = meshAttrs;
    vbl[1].stepMode = WGPUVertexStepMode_Vertex;
    vbl[1].arrayStride = 0;
    vbl[1].attributeCount = nDefault;
    vbl[1].attributes = defaultAttrs;

    WGPUColorTargetState ct = WGPU_COLOR_TARGET_STATE_INIT;
    ct.format = kHdrFormat;
    WGPUFragmentState fs = WGPU_FRAGMENT_STATE_INIT;
    fs.module = m_standard;
    fs.entryPoint = sv("fsMain");
    fs.targetCount = 1;
    fs.targets = &ct;
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = kDepthFormat;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;
    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.label = sv("forward-wgpu standard");
    pd.layout = m_sceneLayout;
    pd.vertex.module = m_standard;
    pd.vertex.entryPoint = sv(skinned ? "vsSkinned" : "vsMain");
    pd.vertex.bufferCount = nDefault ? 2 : 1;
    pd.vertex.buffers = vbl;
    // bgfx's opaque state: counter-clockwise front faces, back faces culled
    // unless the mesh or material is double-sided (pass_states.h).
    pd.primitive.frontFace = WGPUFrontFace_CCW;
    pd.primitive.cullMode = doubleSided ? WGPUCullMode_None : WGPUCullMode_Back;
    pd.depthStencil = &ds;
    pd.fragment = &fs;
    WGPURenderPipeline p = wgpuDeviceCreateRenderPipeline(m_device, &pd);
    if (p) m_pipelines.emplace(key, p);
    return p;
}

// The casters' pipeline: positions only, depth only; bgfx's shadow state
// (passstate::shadowCaster: depth Less, back faces culled, CCW front).
WGPURenderPipeline ForwardPass::shadowPipelineFor(uint32_t flags, bool skinned) {
    const uint32_t key = flags | (skinned ? 1u << 16 : 0u);
    if (auto it = m_shadowPipelines.find(key); it != m_shadowPipelines.end()) return it->second;
    WGPUVertexAttribute a[3];
    const uint32_t attrFlags[3] = {assetlib::VF_POSITION, assetlib::VF_JOINTS, assetlib::VF_WEIGHTS};
    const uint32_t count = skinned ? 3 : 1;
    for (uint32_t k = 0; k < count; ++k) {
        a[k] = WGPU_VERTEX_ATTRIBUTE_INIT;
        a[k].format = wgpugpu::vertexFormat(attrFlags[k]);
        a[k].offset = assetlib::vertexAttributeOffset(flags, assetlib::VertexFlags(attrFlags[k]));
        a[k].shaderLocation = k;
    }
    WGPUVertexBufferLayout vbl = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    vbl.stepMode = WGPUVertexStepMode_Vertex;
    vbl.arrayStride = assetlib::vertexStride(flags);
    vbl.attributeCount = count;
    vbl.attributes = a;
    WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
    ds.format = kDepthFormat;
    ds.depthWriteEnabled = WGPUOptionalBool_True;
    ds.depthCompare = WGPUCompareFunction_Less;
    WGPURenderPipelineDescriptor pd = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    pd.label = sv("forward-wgpu shadow");
    pd.layout = m_casterLayout;
    pd.vertex.module = m_standard;
    pd.vertex.entryPoint = sv(skinned ? "vsShadowSkinned" : "vsShadow");
    pd.vertex.bufferCount = 1;
    pd.vertex.buffers = &vbl;
    pd.primitive.frontFace = WGPUFrontFace_CCW;
    pd.primitive.cullMode = WGPUCullMode_Back;
    pd.depthStencil = &ds;
    WGPURenderPipeline p = wgpuDeviceCreateRenderPipeline(m_device, &pd);
    if (p) m_shadowPipelines.emplace(key, p);
    return p;
}

// Made the first time a light casts and kept (WO-050): a light toggling its
// shadow should not re-allocate it each time. Remade at a new resolution.
bool ForwardPass::ensureShadowMap() {
    if (m_shadowMap && m_shadowMapSize == m_shadowSize) return true;
    releaseIf(m_shadowView, wgpuTextureViewRelease);
    releaseIf(m_shadowMap, wgpuTextureRelease);
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.label = sv("forward-wgpu shadow map");
    td.size = {m_shadowSize, m_shadowSize, 1};
    td.format = kDepthFormat;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    m_shadowMap = wgpuDeviceCreateTexture(m_device, &td);
    m_shadowView = m_shadowMap ? wgpuTextureCreateView(m_shadowMap, nullptr) : nullptr;
    if (!m_shadowView) { releaseIf(m_shadowMap, wgpuTextureRelease); m_shadowMapSize = 0; return false; }
    m_shadowMapSize = m_shadowSize;
    LOG_INFO("Renderer", "forward-wgpu: shadow map %ux%u Depth32Float = %.1f MB (a light casts shadows)",
             m_shadowSize, m_shadowSize, double(m_shadowSize) * m_shadowSize * 4.0 / (1024.0 * 1024.0));
    WGPUBindGroup g = group(m_device, m_shadowLayout, {viewBinding(0, m_shadowView)});
    if (!g) return false;
    releaseIf(m_shadowGroup, wgpuBindGroupRelease);
    m_shadowGroup = g;
    return true;
}

std::pair<uint32_t, uint32_t> ForwardPass::appendBones(const RenderItem& it, const SubmeshRange* range) {
    const bool useMap = range && range->boneMapCount && !it.mesh->boneMap.empty() &&
                        size_t(range->boneMapOffset) + range->boneMapCount <= it.mesh->boneMap.size();
    m_boneScratch.resize(size_t(skin::kDrawBones) * 16);
    const skin::Upload up = skin::gatherBones(it.boneMatrices, uint32_t(it.boneCount),
                                              useMap ? it.mesh->boneMap.data() + range->boneMapOffset : nullptr,
                                              useMap ? range->boneMapCount : 0, m_boneScratch.data());
    const uint32_t base = uint32_t(m_boneData.size() / 16);
    m_boneData.insert(m_boneData.end(), up.matrices, up.matrices + size_t(up.count) * 16);
    m_stats.bonesUploaded += up.count;
    return {base, up.count};
}

// One per-draw entry: the model matrix as columns, then material, boneBase,
// boneCount as the shader's u32s.
void ForwardPass::appendDraw(const RenderItem& it, uint32_t material, std::pair<uint32_t, uint32_t> bones) {
    m_drawData.insert(m_drawData.end(), it.model.ptr(), it.model.ptr() + 16);
    const uint32_t tail[4] = {material, bones.first, bones.second, 0};
    float f[4];
    std::memcpy(f, tail, 16);
    m_drawData.insert(m_drawData.end(), f, f + 4);
}

// The caster light and its casters: culled against the light, sorted, and
// recorded as instanced runs of the whole mesh (a depth-only draw binds no
// material, so a mesh whose ranges tile its indices is one draw), their
// matrices appended to the frame's per-draw data.
void ForwardPass::prepareShadow(const RenderView& v, const rworld::PackedLights& lights, float* frame) {
    m_shadowRuns.clear();
    shadowsetup::Caster sl;
    m_shadowActive = shadowsetup::find(v.lights, lights, /*homogeneousDepth*/ false,
                                       /*originBottomLeft*/ false, sl) && ensureShadowMap();
    m_stats.shadowed = m_shadowActive;
    if (!m_shadowActive) return;
    std::memcpy(frame + kLightViewProj, sl.viewProj, 64);
    std::memcpy(frame + kShadowMtx, sl.shadowMtx, 64);
    const float params[4] = {1.0f, shadowsetup::kBias, 1.0f / float(m_shadowMapSize), float(sl.index)};
    std::memcpy(frame + kShadowParams, params, 16);

    { ENGINE_PROFILE_SCOPE("Render.shadowCull");
      rworld::buildVisibleSet(v.world(), sl.camera, m_shadowVisible, &m_parallel); }
    m_stats.shadowConsidered = m_shadowVisible.consideredCount;
    m_stats.shadowCulled = m_shadowVisible.culledCount;
    const auto& list = m_shadowVisible.draws;
    for (std::size_t di = 0; di < list.size();) {
        const std::size_t runLen = rworld::batchRunLength(m_shadowVisible, di);
        const RenderItem& it = v.items[list[di].index];
        const std::size_t first = di;
        di += runLen;
        if (!it.mesh) continue;
        const wgpugpu::VertexBuffer vb = wgpugpu::vertexBuffer(m_device, it.mesh->vbh);
        const wgpugpu::IndexBuffer ib = wgpugpu::indexBuffer(m_device, it.mesh->ibh);
        const uint64_t indexBytes = uint64_t(it.mesh->indexCount) * (ib.use32 ? 4 : 2);
        if (!vb.buffer || !ib.buffer || indexBytes > ib.bytes || !it.mesh->indexCount) continue;
        Run r;
        r.vertices = vb.buffer;
        r.indices = ib.buffer;
        r.flags = vb.flags;
        r.use32 = ib.use32;
        r.skinned = it.boneMatrices && it.boneCount > 0 && (vb.flags & kSkinFlags) == kSkinFlags;
        if (r.skinned) {
            // Each item its own bones: a draw per item, or per range when the
            // ranges' bone maps differ or the ranges do not tile (bgfx's rule).
            const auto& subs = it.mesh->submeshes;
            bool oneMap = true;
            for (const auto& sm : subs)
                oneMap &= sm.boneMapOffset == subs.front().boneMapOffset && sm.boneMapCount == subs.front().boneMapCount;
            const bool whole = subs.empty() || (it.mesh->submeshesTile() && (it.mesh->boneMap.empty() || oneMap));
            for (std::size_t k = 0; k < runLen; ++k) {
                const RenderItem& ri = v.items[list[first + k].index];
                r.instances = 1;
                if (whole) {
                    r.firstInstance = uint32_t(m_drawData.size() / kDrawFloats);
                    appendDraw(ri, 0, appendBones(ri, subs.empty() ? nullptr : &subs.front()));
                    r.firstIndex = 0;
                    r.indexCount = it.mesh->indexCount;
                    m_shadowRuns.push_back(r);
                } else {
                    for (const SubmeshRange& sm : subs) {
                        if (!sm.indexCount) continue;
                        r.firstInstance = uint32_t(m_drawData.size() / kDrawFloats);
                        appendDraw(ri, 0, appendBones(ri, &sm));
                        r.firstIndex = sm.indexOffset;
                        r.indexCount = sm.indexCount;
                        m_shadowRuns.push_back(r);
                    }
                }
                ++m_stats.shadowInstances;
            }
            continue;
        }
        r.firstInstance = uint32_t(m_drawData.size() / kDrawFloats);
        r.instances = uint32_t(runLen);
        for (std::size_t k = 0; k < runLen; ++k) appendDraw(v.items[list[first + k].index], 0, {0, 0});
        if (it.mesh->submeshes.empty() || it.mesh->submeshesTile()) {
            r.firstIndex = 0;
            r.indexCount = it.mesh->indexCount;
            m_shadowRuns.push_back(r);
        } else {
            for (const SubmeshRange& sm : it.mesh->submeshes) {
                if (!sm.indexCount) continue;
                r.firstIndex = sm.indexOffset;
                r.indexCount = sm.indexCount;
                m_shadowRuns.push_back(r);
            }
        }
        m_stats.shadowInstances += r.instances;
    }
}

// A material's textures as one bind group, kept while the views it holds are
// the ones the material names. A held view cannot be freed, so its address
// cannot come back as another texture's.
WGPUBindGroup ForwardPass::materialGroup(uint32_t key, WGPUTextureView base, WGPUTextureView normal) {
    MaterialEntry& e = m_materialGroups[key];
    e.usedFrame = m_frameNo;
    if (e.group && e.base == base && e.normal == normal) return e.group;
    if (e.group) wgpuBindGroupRelease(e.group);
    e.base = base;
    e.normal = normal;
    e.group = group(m_device, m_materialLayout, {
        viewBinding(0, base), viewBinding(1, normal), samplerBinding(2, m_fallbacks.linear)});
    return e.group;
}

// Grown to the next power of two, never shrunk; the frame group is remade
// when one of its buffers is.
void ForwardPass::write(WGPUBuffer& buf, uint64_t& capacity, WGPUBufferUsage usage, const void* data,
                        uint64_t bytes, const char* label) {
    if (bytes > capacity || !buf) {
        uint64_t cap = 256;
        while (cap < bytes) cap <<= 1;
        if (buf) wgpuBufferRelease(buf);
        buf = buffer(m_device, cap, usage, label);
        capacity = buf ? cap : 0;
        releaseIf(m_frameGroup, wgpuBindGroupRelease);
    }
    if (buf && bytes) wgpuQueueWriteBuffer(m_queue, buf, 0, data, bytes);
}

void ForwardPass::prepare(const RenderView& v, const MaterialRegistry& materials,
                          const TextureRegistry& textures) {
    ++m_frameNo;
    m_stats = {};
    readTimestamps();
    m_runs.clear();
    m_shadowRuns.clear();
    m_drawData.clear();
    m_materialData.clear();
    m_boneData.clear();
    m_materialSlot.clear();

    { ENGINE_PROFILE_SCOPE("Render.cull");
      rworld::buildVisibleSet(v.world(), v.camera(), m_visible, &m_parallel); }
    m_stats.considered = m_visible.consideredCount;
    m_stats.culled = m_visible.culledCount;
    const std::vector<rworld::VisibleDraw>& list = expandSubmeshes(v.items, m_visible.draws, m_expanded, m_scratch);

    ENGINE_PROFILE_SCOPE("Render.pack");
    // A material's entry and bind group, once per frame; none (or one that
    // does not resolve) gets the standard defaults and the fallbacks.
    auto slotFor = [&](MaterialHandle mh, WGPUBindGroup& groupOut) -> uint32_t {
        const Material* mat = mh.valid() ? materials.getMaterial(mh) : nullptr;
        const uint32_t key = mat ? mh.id : UINT32_MAX;
        if (auto it = m_materialSlot.find(key); it != m_materialSlot.end()) {
            groupOut = key == UINT32_MAX ? m_defaultGroup : m_materialGroups[key].group;
            return it->second;
        }
        float entry[kMaterialFloats] = {1, 1, 1, 1, 0, Material::kStdDefaultRoughness, 0, 0, 0, 0, 0, 0};
        groupOut = m_defaultGroup;
        if (mat) {
            if (!mat->shaderName.empty() && mat->shaderName != Material::kStdName && !m_warnedShader) {
                m_warnedShader = true;
                LOG_WARN("Renderer", "forward-wgpu: material %u uses shader \"%s\"; a material's own "
                         "shader is not drawn on wgpu yet, so it draws with the standard one",
                         mh.id, mat->shaderName.c_str());
            }
            // Missing blocks keep the defaults, as bgfx's uniforms keep the
            // values the shader declares.
            if (const float* c = mat->block(Material::kStdColorBlock, 4)) std::memcpy(entry, c, 16);
            if (const float* p = mat->block(Material::kStdParamsBlock, 4)) std::memcpy(entry + 4, p, 16);
            WGPUTextureView views[2] = {m_fallbacks.white, m_fallbacks.flatNormal};
            const char* names[2] = {"baseColor", "normalMap"};
            for (int k = 0; k < 2; ++k)
                for (const auto& tb : mat->textureBinds) {
                    if (tb.name != names[k]) continue;
                    if (tb.fallback == "flatNormal") views[k] = m_fallbacks.flatNormal;
                    else if (tb.fallback == "white") views[k] = m_fallbacks.white;
                    const Texture* t = tb.texture.valid() ? textures.getTexture(tb.texture) : nullptr;
                    if (WGPUTextureView tv = t ? wgpugpu::textureView(m_device, t->handle) : nullptr) {
                        views[k] = tv;
                        entry[8 + k] = 1.0f;   // texFlags: bgfx sets them for a resolved texture
                    }
                }
            groupOut = materialGroup(mh.id, views[0], views[1]);
        }
        const uint32_t slot = uint32_t(m_materialData.size() / kMaterialFloats);
        m_materialData.insert(m_materialData.end(), entry, entry + kMaterialFloats);
        m_materialSlot.emplace(key, slot);
        return slot;
    };

    for (std::size_t di = 0; di < list.size();) {
        const std::size_t runLen = rworld::batchRunLength(list, di);
        const rworld::VisibleDraw& d = list[di];
        const RenderItem& it = v.items[d.index];
        di += runLen;
        const wgpugpu::VertexBuffer vb = wgpugpu::vertexBuffer(m_device, it.mesh->vbh);
        const wgpugpu::IndexBuffer ib = wgpugpu::indexBuffer(m_device, it.mesh->ibh);
        const bool whole = d.submesh == rworld::VisibleDraw::kWholeMesh || d.submesh >= it.mesh->submeshes.size();
        const SubmeshRange* sub = whole ? nullptr : &it.mesh->submeshes[d.submesh];
        Run r;
        r.firstIndex = sub ? sub->indexOffset : 0;
        r.indexCount = sub ? sub->indexCount : it.mesh->indexCount;
        const uint64_t indexEnd = (uint64_t(r.firstIndex) + r.indexCount) * (ib.use32 ? 4 : 2);
        if (!vb.buffer || !ib.buffer || indexEnd > ib.bytes || !r.indexCount) {
            m_stats.skippedForeign += uint32_t(runLen);
            if (!m_warnedForeign) {
                m_warnedForeign = true;
                LOG_WARN("Renderer", "forward-wgpu: a mesh whose buffers are not this renderer's "
                         "(or whose range is past them) is not drawn");
            }
            continue;
        }
        const MaterialHandle drawMat = (sub && sub->material.valid()) ? sub->material : it.material;
        const Material* mat = drawMat.valid() ? materials.getMaterial(drawMat) : nullptr;
        const uint32_t slot = slotFor(drawMat, r.group);
        r.vertices = vb.buffer;
        r.indices = ib.buffer;
        r.flags = vb.flags;
        r.use32 = ib.use32;
        r.doubleSided = it.mesh->doubleSided || (mat && mat->doubleSided);
        r.skinned = it.boneMatrices && it.boneCount > 0 && (vb.flags & kSkinFlags) == kSkinFlags;
        if (r.skinned) {
            // Not expanded (submesh_expand.h): each item draws its ranges in
            // turn, each with its material and its range's bones; ranges with
            // one bone map share one upload.
            const auto& subs = it.mesh->submeshes;
            for (std::size_t k = 0; k < runLen; ++k) {
                const RenderItem& ri = v.items[list[di - runLen + k].index];
                if (whole && !subs.empty()) {
                    std::pair<uint32_t, uint32_t> bones{0, 0};
                    int64_t uploaded = -1;
                    for (const SubmeshRange& sm : subs) {
                        if (!sm.indexCount) continue;
                        const int64_t mapKey = int64_t(sm.boneMapOffset) | (int64_t(sm.boneMapCount) << 32);
                        if (mapKey != uploaded) { bones = appendBones(ri, &sm); uploaded = mapKey; }
                        Run rr = r;
                        const MaterialHandle rm = sm.material.valid() ? sm.material : ri.material;
                        const Material* rmat = rm.valid() ? materials.getMaterial(rm) : nullptr;
                        const uint32_t rslot = slotFor(rm, rr.group);
                        rr.doubleSided = it.mesh->doubleSided || (rmat && rmat->doubleSided);
                        rr.firstIndex = sm.indexOffset;
                        rr.indexCount = sm.indexCount;
                        rr.firstInstance = uint32_t(m_drawData.size() / kDrawFloats);
                        rr.instances = 1;
                        appendDraw(ri, rslot, bones);
                        m_runs.push_back(rr);
                        ++m_stats.skinnedDraws;
                    }
                } else {
                    Run rr = r;
                    rr.firstInstance = uint32_t(m_drawData.size() / kDrawFloats);
                    rr.instances = 1;
                    appendDraw(ri, slot, appendBones(ri, sub));
                    m_runs.push_back(rr);
                    ++m_stats.skinnedDraws;
                }
                ++m_stats.instances;
            }
            continue;
        }
        r.firstInstance = uint32_t(m_drawData.size() / kDrawFloats);
        r.instances = uint32_t(runLen);
        // Every item of the run: its model matrix, as columns, and the material.
        for (std::size_t k = 0; k < runLen; ++k) appendDraw(v.items[list[di - runLen + k].index], slot, {0, 0});
        m_runs.push_back(r);
        m_stats.instances += r.instances;
    }
    m_stats.runs = uint32_t(m_runs.size());
    m_stats.materials = uint32_t(m_materialData.size() / kMaterialFloats);

    // Material groups no draw has named for a while are dropped.
    for (auto it = m_materialGroups.begin(); it != m_materialGroups.end();) {
        if (m_frameNo - it->second.usedFrame > 120) { wgpuBindGroupRelease(it->second.group); it = m_materialGroups.erase(it); }
        else ++it;
    }

    // The frame's constants: the same packed lights bgfx's uniforms carry.
    const rworld::PackedLights lights = rworld::packLights(v.lights, v.ambient);
    float frame[kFrameBytes / 4] = {};
    bx::mtxMul(frame, v.view.ptr(), v.proj.ptr());
    std::memcpy(frame + 16, v.camPos.ptr(), 16);
    frame[20] = lights.ambient;
    frame[21] = float(lights.count);
    std::memcpy(frame + kLights, lights.data, sizeof(float) * 4 * lights.vec4Count());
    prepareShadow(v, lights, frame);
    wgpuQueueWriteBuffer(m_queue, m_frame, 0, frame, kFrameBytes);

    // Debug lines, converted to the line layout (debug_lines.h), up to the
    // ceiling; whole lines only, the rest dropped, counted and reported once
    // a frame.
    m_lineCount = 0;
    if (m_debugDraw && !m_debugDraw->empty()) {
        const auto& verts = m_debugDraw->vertices();
        const uint32_t want = uint32_t(std::min<size_t>(verts.size(), UINT32_MAX));
        const uint32_t count = std::min(want, render::kMaxDebugLineVertices) & ~1u;
        m_stats.debugLineVertices = count;
        m_stats.debugLineVerticesDropped = want - count;
        if (count < want && m_linesReportedFrame != m_frameNo) {
            m_linesReportedFrame = m_frameNo;
            LOG_WARN("Renderer", "forward-wgpu: debug lines: %u of %u vertices drawn this frame, the rest "
                     "DROPPED (past the per-frame ceiling; something is drawing without bound)", count, want);
        }
        if (count) {
            std::vector<render::LineVertex> converted(count);
            render::toLineVertices(verts.data(), count, converted.data());
            write(m_lineVertices, m_lineCap, WGPUBufferUsage_Vertex, converted.data(),
                  uint64_t(count) * sizeof(render::LineVertex), "forward-wgpu debug lines");
            m_lineCount = m_lineVertices ? count : 0;
        }
    }
    // Never empty: a binding needs a buffer even when nothing is drawn.
    if (m_drawData.empty()) m_drawData.assign(kDrawFloats, 0.0f);
    if (m_materialData.empty()) m_materialData.assign(kMaterialFloats, 0.0f);
    write(m_draws, m_drawsCap, WGPUBufferUsage_Storage, m_drawData.data(), m_drawData.size() * 4, "forward-wgpu draws");
    write(m_materials, m_materialsCap, WGPUBufferUsage_Storage, m_materialData.data(),
          m_materialData.size() * 4, "forward-wgpu materials");
    if (m_boneData.empty()) m_boneData.assign(16, 0.0f);
    write(m_bones, m_bonesCap, WGPUBufferUsage_Storage, m_boneData.data(), m_boneData.size() * 4, "forward-wgpu bones");
    if (!m_frameGroup && m_draws && m_materials && m_bones)
        m_frameGroup = group(m_device, m_frameLayout, {
            bufferBinding(0, m_frame, kFrameBytes), bufferBinding(1, m_draws, m_drawsCap),
            bufferBinding(2, m_materials, m_materialsCap), bufferBinding(3, m_bones, m_bonesCap)});
    m_prepared = true;
}

void ForwardPass::enableTimestamps(float period) {
    WGPUQuerySetDescriptor qd = WGPU_QUERY_SET_DESCRIPTOR_INIT;
    qd.label = sv("forward-wgpu frame time");
    qd.type = WGPUQueryType_Timestamp;
    qd.count = 2;
    m_queries = wgpuDeviceCreateQuerySet(m_device, &qd);
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.size = 16;
    bd.usage = WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc;
    m_queryResolve = wgpuDeviceCreateBuffer(m_device, &bd);
    bd.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
    m_queryRead = wgpuDeviceCreateBuffer(m_device, &bd);
    m_tickNs = period > 0 ? period : 1.0f;
    if (!m_queries || !m_queryResolve || !m_queryRead) {
        releaseIf(m_queries, wgpuQuerySetRelease);
        releaseIf(m_queryResolve, wgpuBufferRelease);
        releaseIf(m_queryRead, wgpuBufferRelease);
    }
}

void ForwardPass::afterSubmit() {
    if (!m_queryCopied) return;
    m_queryCopied = false;
    m_queryMapping = true;
    m_queryStatus.store(0);
    WGPUBufferMapCallbackInfo ci = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    ci.mode = WGPUCallbackMode_AllowProcessEvents;
    ci.userdata1 = &m_queryStatus;
    ci.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* u, void*) {
        static_cast<std::atomic<int>*>(u)->store(status == WGPUMapAsyncStatus_Success ? 1 : -1);
    };
    wgpuBufferMapAsync(m_queryRead, WGPUMapMode_Read, 0, 16, ci);
}

// The last measured frame, when its map has answered; never waits.
void ForwardPass::readTimestamps() {
    if (!m_queryMapping) return;
    wgpuDevicePoll(m_device, false, nullptr);
    const int st = m_queryStatus.load();
    if (st == 0) return;
    if (st == 1) {
        const auto* t = static_cast<const uint64_t*>(wgpuBufferGetConstMappedRange(m_queryRead, 0, 16));
        if (t && t[1] > t[0]) m_gpuMs = double(t[1] - t[0]) * m_tickNs / 1.0e6;
        wgpuBufferUnmap(m_queryRead);
    }
    m_queryMapping = false;
}

// As bgfx's uploadLut (renderer/output.cpp): RGBA16F, red fastest, alpha 1.
ForwardPass::Lut ForwardPass::uploadLut(const CubeLut& lut) {
    Lut out;
    const uint32_t n = lut.size;
    if (n < 2 || lut.rgb.size() < size_t(n) * n * n * 3) return out;
    std::vector<uint16_t> texels(size_t(n) * n * n * 4);
    const uint16_t one = bx::halfFromFloat(1.0f);
    for (size_t i = 0; i < size_t(n) * n * n; ++i) {
        for (int c = 0; c < 3; ++c) texels[i * 4 + c] = bx::halfFromFloat(lut.rgb[i * 3 + c]);
        texels[i * 4 + 3] = one;
    }
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.label = sv("forward-wgpu grading LUT");
    td.dimension = WGPUTextureDimension_3D;
    td.size = {n, n, n};
    td.format = WGPUTextureFormat_RGBA16Float;
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    out.texture = wgpuDeviceCreateTexture(m_device, &td);
    if (!out.texture) return out;
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = out.texture;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = n * 8;
    layout.rowsPerImage = n;
    const WGPUExtent3D extent{n, n, n};
    wgpuQueueWriteTexture(m_queue, &dst, texels.data(), texels.size() * 2, &layout, &extent);
    out.view = wgpuTextureCreateView(out.texture, nullptr);
    return out;
}

bool ForwardPass::ensureTargets(uint32_t w, uint32_t h) {
    if (m_hdr && m_w == w && m_h == h) return true;
    releaseIf(m_outputGroup, wgpuBindGroupRelease);
    releaseIf(m_hdrView, wgpuTextureViewRelease);
    releaseIf(m_depthView, wgpuTextureViewRelease);
    releaseIf(m_hdr, wgpuTextureRelease);
    releaseIf(m_depth, wgpuTextureRelease);
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.size = {w, h, 1};
    td.label = sv("forward-wgpu scene HDR");
    td.format = kHdrFormat;
    td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    m_hdr = wgpuDeviceCreateTexture(m_device, &td);
    td.label = sv("forward-wgpu scene depth");
    td.format = kDepthFormat;
    td.usage = WGPUTextureUsage_RenderAttachment;
    m_depth = wgpuDeviceCreateTexture(m_device, &td);
    if (!m_hdr || !m_depth) return false;
    m_hdrView = wgpuTextureCreateView(m_hdr, nullptr);
    m_depthView = wgpuTextureCreateView(m_depth, nullptr);
    m_outputLutView = nullptr;   // the group is made by encode, with the LUT
    m_w = w;
    m_h = h;
    return m_hdrView && m_depthView;
}

void ForwardPass::encode(WGPUCommandEncoder enc, WGPUTextureView target, uint32_t w, uint32_t h,
                         const float clear[4], const DisplayTransform& display) {
    if (!m_prepared || !m_frameGroup || !ensureTargets(w, h)) { m_prepared = false; return; }
    m_prepared = false;

    // Timestamps: the first pass's start and the output pass's end, while
    // the last pair is not still being read.
    const bool timing = m_queries && !m_queryMapping;
    WGPUPassTimestampWrites begin = WGPU_PASS_TIMESTAMP_WRITES_INIT, end = WGPU_PASS_TIMESTAMP_WRITES_INIT;
    begin.querySet = end.querySet = m_queries;
    begin.beginningOfPassWriteIndex = 0;
    begin.endOfPassWriteIndex = WGPU_QUERY_SET_INDEX_UNDEFINED;
    end.beginningOfPassWriteIndex = 1;
    end.endOfPassWriteIndex = WGPU_QUERY_SET_INDEX_UNDEFINED;

    // The shadow pass: the casters' depth from the light, the map cleared to
    // far first (so a light with no casters shadows nothing).
    const bool shadowPass = m_shadowActive && m_shadowView;
    if (shadowPass) {
        WGPURenderPassDepthStencilAttachment sa = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
        sa.view = m_shadowView;
        sa.depthLoadOp = WGPULoadOp_Clear;
        sa.depthStoreOp = WGPUStoreOp_Store;
        sa.depthClearValue = 1.0f;
        WGPURenderPassDescriptor sp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        sp.label = sv("forward-wgpu shadow");
        sp.depthStencilAttachment = &sa;
        if (timing) sp.timestampWrites = &begin;
        WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &sp);
        wgpuRenderPassEncoderSetBindGroup(pass, 0, m_frameGroup, 0, nullptr);
        WGPURenderPipeline bound = nullptr;
        for (const Run& r : m_shadowRuns) {
            WGPURenderPipeline p = shadowPipelineFor(r.flags, r.skinned);
            if (!p) continue;
            if (p != bound) { wgpuRenderPassEncoderSetPipeline(pass, p); bound = p; }
            wgpuRenderPassEncoderSetVertexBuffer(pass, 0, r.vertices, 0, WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderSetIndexBuffer(pass, r.indices, r.use32 ? WGPUIndexFormat_Uint32 : WGPUIndexFormat_Uint16,
                                                0, WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderDrawIndexed(pass, r.indexCount, r.instances, r.firstIndex, 0, r.firstInstance);
            ++m_stats.shadowDrawCalls;
        }
        wgpuRenderPassEncoderEnd(pass);
        wgpuRenderPassEncoderRelease(pass);
    }

    // The opaque pass: the HDR target cleared to the camera's colour, decoded
    // to linear as bgfx's clear is (clear_colour.h), and the depth to far.
    auto decode = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = m_hdrView;
    ca.loadOp = WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = {decode(clear[0]), decode(clear[1]), decode(clear[2]), clear[3]};
    WGPURenderPassDepthStencilAttachment da = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    da.view = m_depthView;
    da.depthLoadOp = WGPULoadOp_Clear;
    da.depthStoreOp = WGPUStoreOp_Discard;
    da.depthClearValue = 1.0f;
    WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rp.label = sv("forward-wgpu opaque");
    rp.colorAttachmentCount = 1;
    rp.colorAttachments = &ca;
    rp.depthStencilAttachment = &da;
    if (timing && !shadowPass) rp.timestampWrites = &begin;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc, &rp);
    wgpuRenderPassEncoderSetBindGroup(pass, 0, m_frameGroup, 0, nullptr);
    wgpuRenderPassEncoderSetBindGroup(pass, 2, m_shadowGroup, 0, nullptr);
    WGPURenderPipeline boundPipeline = nullptr;
    WGPUBindGroup boundGroup = nullptr;
    WGPUBuffer boundVertices = nullptr, boundIndices = nullptr;
    for (const Run& r : m_runs) {
        WGPURenderPipeline p = pipelineFor(r.flags, r.doubleSided, r.skinned);
        if (!p || !r.group) continue;
        if (p != boundPipeline) {
            wgpuRenderPassEncoderSetPipeline(pass, p);
            wgpuRenderPassEncoderSetVertexBuffer(pass, 1, m_defaults, 0, WGPU_WHOLE_SIZE);
            boundPipeline = p;
        }
        if (r.group != boundGroup) { wgpuRenderPassEncoderSetBindGroup(pass, 1, r.group, 0, nullptr); boundGroup = r.group; }
        if (r.vertices != boundVertices) {
            wgpuRenderPassEncoderSetVertexBuffer(pass, 0, r.vertices, 0, WGPU_WHOLE_SIZE);
            boundVertices = r.vertices;
        }
        if (r.indices != boundIndices) {
            wgpuRenderPassEncoderSetIndexBuffer(pass, r.indices, r.use32 ? WGPUIndexFormat_Uint32 : WGPUIndexFormat_Uint16,
                                                0, WGPU_WHOLE_SIZE);
            boundIndices = r.indices;
        }
        wgpuRenderPassEncoderDrawIndexed(pass, r.indexCount, r.instances, r.firstIndex, 0, r.firstInstance);
        ++m_stats.drawCalls;
    }
    if (m_lineCount) {
        // The frame's uniform alone: lines read its view-projection, Frame's
        // first member.
        wgpuRenderPassEncoderSetPipeline(pass, m_linePipeline);
        wgpuRenderPassEncoderSetBindGroup(pass, 0, m_lineGroup, 0, nullptr);
        wgpuRenderPassEncoderSetVertexBuffer(pass, 0, m_lineVertices, 0, uint64_t(m_lineCount) * sizeof(render::LineVertex));
        wgpuRenderPassEncoderDraw(pass, m_lineCount, 1, 0, 0);
    }
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);

    // The output pass (output.slang): what this view's camera asked for. A
    // LUT is uploaded when set and kept while it stays set; a grade is not
    // applied to an extended-range image (its domain is display-referred
    // sRGB), and that is said once, as bgfx says it.
    const bool extended = display.output.encoding != display::OutputEncoding::SdrSrgb;
    if (display.lut != m_lut.source) {
        releaseIf(m_lut.view, wgpuTextureViewRelease);
        releaseIf(m_lut.texture, wgpuTextureRelease);
        m_lut = display.lut ? uploadLut(*display.lut) : Lut{};
        m_lut.source = display.lut;
    }
    const bool useLut = m_lut.view && !extended;
    if (m_lut.view && extended && !m_warnedLutOnHdr) {
        m_warnedLutOnHdr = true;
        LOG_WARN("Renderer", "forward-wgpu: a grading LUT is set on an HDR output — skipped: a .cube is "
                 "authored for display-referred sRGB [0,1] (reported once)");
    }
    float params[16] = {display.exposure, display.toneMapper == display::ToneMapper::PbrNeutral ? 1.0f : 0.0f,
                        useLut ? 1.0f : 0.0f, useLut ? float(display.lut->size) : 2.0f,
                        0, 0, 0, 0,  1, 1, 1, 0,
                        extended ? 1.0f : 0.0f, display.output.headroom, display.output.unitScale, 0};
    if (useLut)
        for (int c = 0; c < 3; ++c) {
            params[4 + c] = display.lut->domainMin[c];
            params[8 + c] = 1.0f / (display.lut->domainMax[c] - display.lut->domainMin[c]);
        }
    wgpuQueueWriteBuffer(m_queue, m_display, 0, params, sizeof params);
    WGPUTextureView lutView = useLut ? m_lut.view : m_identityLut.view;
    if (!m_outputGroup || m_outputLutView != lutView) {
        releaseIf(m_outputGroup, wgpuBindGroupRelease);
        m_outputGroup = group(m_device, m_outputLayout, {
            bufferBinding(0, m_display, 64), viewBinding(1, m_hdrView), samplerBinding(2, m_point),
            viewBinding(3, lutView), samplerBinding(4, m_lutSampler)});
        m_outputLutView = lutView;
    }
    WGPURenderPassColorAttachment oa = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    oa.view = target;
    oa.loadOp = WGPULoadOp_Clear;
    oa.storeOp = WGPUStoreOp_Store;
    WGPURenderPassDescriptor op = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    op.label = sv("forward-wgpu output");
    op.colorAttachmentCount = 1;
    op.colorAttachments = &oa;
    // The end mark is the output pass's START: on Metal an end-of-pass write
    // read back the previous frame's value, and an empty pass after it is not
    // sampled at all. So the time is the shadow and opaque passes; the output
    // pass's one triangle is outside it.
    if (timing) op.timestampWrites = &end;

    WGPURenderPassEncoder out = wgpuCommandEncoderBeginRenderPass(enc, &op);
    wgpuRenderPassEncoderSetPipeline(out, m_outputPipeline);
    wgpuRenderPassEncoderSetBindGroup(out, 0, m_outputGroup, 0, nullptr);
    wgpuRenderPassEncoderDraw(out, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(out);
    wgpuRenderPassEncoderRelease(out);
    if (timing) {
        wgpuCommandEncoderResolveQuerySet(enc, m_queries, 0, 2, m_queryResolve, 0);
        wgpuCommandEncoderCopyBufferToBuffer(enc, m_queryResolve, 0, m_queryRead, 0, 16);
        m_queryCopied = true;
    }
}

} // namespace wgpufwd
