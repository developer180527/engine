// librhi.material — how a librhi shader reaches its material's textures
// (WO-090). librhi is bindless: the renderer hands the shader each texture's
// index in librhi's heap as a root constant, user words 0..7 in the order the
// .shader declares its "samplers", and the linear sampler's index in word 8.
// The shader cooker defines MATERIAL_<name> to each declared texture's slot,
// so a shader names a texture as the material does:
//
//   import librhi.material;
//   float4 c = materialTexture(MATERIAL_baseColor).Sample(materialSampler(), uv);
//
// A name the .shader does not declare is an undefined identifier: the cook
// fails, naming it.
module librhi_material;

import rhi.indirect;   // rhi_userWord
import rhi.bindless;   // rhi_texture, rhi_sampler

// src/assets/cookers/shader/shader_manifest.h's kLibrhiMaterialTextures.
public static const uint kMaterialTextures = 8;

public Texture2D materialTexture(uint slot) { return rhi_texture(rhi_userWord(slot)); }
public SamplerState materialSampler() { return rhi_sampler(rhi_userWord(kMaterialTextures)); }
