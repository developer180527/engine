//! Reading the engine's cooked mesh format from outside C++.
//!
//! ## Why this crate exists
//!
//! A `.cooked` file is what a SHIPPED GAME reads. That makes its byte layout a
//! real ABI — as much as `engine_api_table.h` is — and it has never been checked
//! from anywhere except the C++ that writes it. A round-trip through
//! `saveMesh`/`loadMesh` proves the two agree with each other, which is a weaker
//! statement than it looks: both could move together and no test would notice.
//!
//! Parsing it here, from a hand-written layout with no engine code and no
//! generated bindings, is the other half — the same relationship
//! `tests/audio_abi_check.c` has with the Rust audio suite, pointed the other
//! way. It also settles a question the format's existence implies: can a tool
//! that is not this engine read a cooked asset? A packager, a validator, an
//! asset browser written in something else.
//!
//! ## Layout, from `modules/assetlib/include/assetlib/mesh_asset.h`
//!
//! ```text
//! MeshHeader        80 bytes   (static_assert'd in the C++ header)
//! vertexData        vertexCount * vertexStride
//! indexData         indexCount  * indexStride
//! submeshes         submeshCount  * 32     (MeshSubmesh)
//! materials         materialCount * 1052   (CookedMaterial)
//! skinned payload   boneCount > 0: CookedBone[boneCount] (244 each), the
//!                   skeleton archive (u32 size, v6+ u64 digest, bytes), the
//!                   clips (u32 count; each: u32 name length, name, i32 mapped,
//!                   i32 total, u32 size, v6+ u64 digest, bytes)
//! LODs              v4+: u32 count; each: u32 vertexCount, vertexBytes,
//!                   indexCount, indexBytes, v5+ rangeCount; the bytes; v5+
//!                   rangeCount * 32
//! bone maps         v7+: u32 count, then count * u16 (WO-053)
//! ```
//!
//! `read_materials` stops after the materials. `read_mesh` walks to the end,
//! and a byte left over is an error: a section this reader does not know.
//!
//! The sizes are transcribed rather than derived, so a change on the C++ side
//! that shifts the payload shows up as a parse failure here instead of as
//! plausible-looking garbage.

pub mod ddc_manifest;
pub mod harness;
pub mod material;
pub mod shader;
pub mod texture;

pub use ddc_manifest::{read_manifest, read_manifest_from, Manifest};
pub use material::{read_material, read_material_from, MaterialAsset};
pub use shader::{read_shader, read_shader_from, ShaderAsset};
pub use texture::{read_texture, read_texture_from, TexFormat, TextureAsset};

use std::path::Path;

pub const MESH_MAGIC: u32 = 0x4D45_5348; // 'MESH'
pub const MESH_HEADER_BYTES: usize = 80;
pub const SUBMESH_BYTES: usize = 32;
pub const COOKED_MATERIAL_BYTES: usize = 1052;
pub const COOKED_BONE_BYTES: usize = 244;
/// The newest mesh version `read_mesh` knows.
pub const MESH_VERSION_MAX: u32 = 7;
/// The most bones one submesh's map may hold (assetlib::kBoneMapMax).
pub const BONE_MAP_MAX: u16 = 128;

/// One submesh record (MeshSubmesh, 32 bytes).
#[derive(Debug, Clone, Copy)]
pub struct Submesh {
    pub index_offset: u32,
    pub index_count: u32,
    pub material_index: u32,
    /// v7: this submesh's bone map, into `MeshLayout::bone_map`. Count 0: none.
    pub bone_map_offset: u16,
    pub bone_map_count: u16,
}

/// A whole cooked mesh, walked section by section to its last byte.
#[derive(Debug, Clone)]
pub struct MeshLayout {
    pub header: MeshHeader,
    /// Where the vertex data starts, so a caller can read vertices.
    pub vertex_offset: usize,
    pub index_offset: usize,
    pub submeshes: Vec<Submesh>,
    pub clip_count: u32,
    pub lod_count: u32,
    /// v7: the submeshes' bone maps end to end (skeleton bone indices).
    pub bone_map: Vec<u16>,
}

#[derive(Debug, Clone, Copy)]
pub struct MeshHeader {
    pub magic: u32,
    pub version: u32,
    pub vertex_flags: u32,
    pub vertex_stride: u32,
    pub vertex_count: u32,
    pub index_count: u32,
    pub index_stride: u32,
    pub submesh_count: u32,
    pub material_count: u32,
    pub bone_count: u32,
}

/// One embedded material, as the mesh cookers write it.
#[derive(Debug, Clone)]
pub struct CookedMaterial {
    pub base_color_factor: [f32; 4],
    pub roughness: f32,
    pub metallic: f32,
    pub flags: u32,
    pub base_color_path: String,
    pub normal_map_path: String,
}

#[derive(Debug)]
pub enum ReadError {
    Io(String),
    TooShort { need: usize, have: usize },
    BadMagic(u32),
    BadVersion { found: u32, expected: u32 },
    /// The walk finished before the file did. For a variable-length format that
    /// means the writer emits a section this reader does not know about, which
    /// is indistinguishable from a forgotten version bump — and silently
    /// ignoring it is how a reader drifts out of date without anyone noticing.
    TrailingBytes { parsed: usize, total: usize },
    UnknownFormat(u32),
    Manifest(String),
    /// A text field that is not valid UTF-8.
    ///
    /// REFUSED RATHER THAN REPAIRED. Every one of these used
    /// `String::from_utf8_lossy`, which substitutes U+FFFD for each bad byte and
    /// hands back a string that parses cleanly — so a corrupt name arrived
    /// looking like a slightly odd name, and, worse, any RULE APPLIED
    /// AFTERWARDS was applied to the repaired text rather than to the bytes the
    /// engine actually wrote. That is the same "a format we do not fully
    /// understand is a miss, not a best effort" rule the DDC states outright,
    /// and lossy decoding is the definition of a best effort.
    BadUtf8 { what: &'static str, at: usize, preview: String },
}

impl std::fmt::Display for ReadError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ReadError::Io(e) => write!(f, "io: {e}"),
            ReadError::TooShort { need, have } => write!(
                f,
                "file is shorter than the layout requires: need {need} bytes, have {have} \
                 — the C++ layout and this transcription have diverged"
            ),
            ReadError::BadMagic(m) => write!(f, "bad magic {m:#x}"),
            ReadError::BadVersion { found, expected } => write!(
                f,
                "format version {found}, this reader knows {expected} — bump the \
                 reader deliberately rather than letting it guess at a new layout"
            ),
            ReadError::TrailingBytes { parsed, total } => write!(
                f,
                "parsed {parsed} of {total} bytes — the writer emits a section this \
                 reader does not know about"
            ),
            ReadError::UnknownFormat(v) => write!(f, "unknown enum id {v}"),
            ReadError::Manifest(m) => write!(f, "ddc manifest: {m}"),
            ReadError::BadUtf8 { what, at, preview } => write!(
                f,
                "{what} at byte {at} is not valid UTF-8 ({preview:?} after lossy \
                 repair) — refused rather than repaired, because every check \
                 after this one would otherwise run against text the engine \
                 never wrote"
            ),
        }
    }
}

fn u32_at(b: &[u8], off: usize) -> u32 {
    u32::from_le_bytes([b[off], b[off + 1], b[off + 2], b[off + 3]])
}
fn f32_at(b: &[u8], off: usize) -> f32 {
    f32::from_le_bytes([b[off], b[off + 1], b[off + 2], b[off + 3]])
}
/// A fixed-width NUL-padded char array. Stops at the first NUL; anything after
/// it is padding the writer did not clear and is not content.
fn cstr_at(b: &[u8], off: usize, cap: usize, what: &'static str)
        -> Result<String, ReadError> {
    let s = &b[off..off + cap];
    let end = s.iter().position(|&c| c == 0).unwrap_or(cap);
    utf8(&s[..end], off, what)
}

/// Bytes to `String`, refusing rather than repairing. The lossy preview goes in
/// the error because "not valid UTF-8" with no hint is a message that sends
/// someone to a hex editor.
pub(crate) fn utf8(b: &[u8], at: usize, what: &'static str) -> Result<String, ReadError> {
    std::str::from_utf8(b).map(str::to_owned).map_err(|_| ReadError::BadUtf8 {
        what,
        at,
        preview: String::from_utf8_lossy(b).chars().take(48).collect(),
    })
}

pub fn read_header(bytes: &[u8]) -> Result<MeshHeader, ReadError> {
    if bytes.len() < MESH_HEADER_BYTES {
        return Err(ReadError::TooShort { need: MESH_HEADER_BYTES, have: bytes.len() });
    }
    let magic = u32_at(bytes, 0);
    if magic != MESH_MAGIC {
        return Err(ReadError::BadMagic(magic));
    }
    // Offsets follow the declaration order in mesh_asset.h: magic, version,
    // uuid[16], then the counts.
    Ok(MeshHeader {
        magic,
        version: u32_at(bytes, 4),
        vertex_flags: u32_at(bytes, 24),
        vertex_stride: u32_at(bytes, 28),
        vertex_count: u32_at(bytes, 32),
        index_count: u32_at(bytes, 36),
        index_stride: u32_at(bytes, 40),
        submesh_count: u32_at(bytes, 44),
        // boundsMin[3] and boundsMax[3] occupy 48..72.
        material_count: u32_at(bytes, 72),
        bone_count: u32_at(bytes, 76),
    })
}

/// Every embedded material in a cooked mesh.
pub fn read_materials(bytes: &[u8]) -> Result<Vec<CookedMaterial>, ReadError> {
    let h = read_header(bytes)?;
    // The material section sits after the variable-length payloads. Computing
    // the offset rather than searching for it is the point: if the C++ side
    // grows a section without this crate learning about it, the parse lands in
    // the wrong place and the assertions fail loudly instead of reading
    // plausible floats out of vertex data.
    let mut off = MESH_HEADER_BYTES;
    off += h.vertex_count as usize * h.vertex_stride as usize;
    off += h.index_count as usize * h.index_stride as usize;
    off += h.submesh_count as usize * SUBMESH_BYTES;

    let need = off + h.material_count as usize * COOKED_MATERIAL_BYTES;
    if bytes.len() < need {
        return Err(ReadError::TooShort { need, have: bytes.len() });
    }

    let mut out = Vec::with_capacity(h.material_count as usize);
    for i in 0..h.material_count as usize {
        let m = off + i * COOKED_MATERIAL_BYTES;
        out.push(CookedMaterial {
            base_color_factor: [
                f32_at(bytes, m),
                f32_at(bytes, m + 4),
                f32_at(bytes, m + 8),
                f32_at(bytes, m + 12),
            ],
            roughness: f32_at(bytes, m + 16),
            metallic: f32_at(bytes, m + 20),
            flags: u32_at(bytes, m + 24),
            base_color_path: cstr_at(bytes, m + 28, 512, "material baseColor path")?,
            normal_map_path: cstr_at(bytes, m + 540, 512, "material normalMap path")?,
        });
    }
    Ok(out)
}

fn u16_at(b: &[u8], off: usize) -> u16 {
    u16::from_le_bytes([b[off], b[off + 1]])
}

/// Walks every section of a cooked mesh and returns where things are. Any byte
/// left at the end is `TrailingBytes`: the writer emits something this reader
/// does not know, which is how a forgotten version bump shows up.
pub fn read_mesh(bytes: &[u8]) -> Result<MeshLayout, ReadError> {
    let h = read_header(bytes)?;
    if h.version < 2 || h.version > MESH_VERSION_MAX {
        return Err(ReadError::BadVersion { found: h.version, expected: MESH_VERSION_MAX });
    }
    let mut off = MESH_HEADER_BYTES;
    // Every advance is checked before anything at `off` is read.
    let take = |off: &mut usize, n: usize| -> Result<usize, ReadError> {
        let at = *off;
        let end = at.checked_add(n).ok_or(ReadError::TooShort { need: usize::MAX, have: bytes.len() })?;
        if end > bytes.len() {
            return Err(ReadError::TooShort { need: end, have: bytes.len() });
        }
        *off = end;
        Ok(at)
    };
    let vertex_offset = take(&mut off, h.vertex_count as usize * h.vertex_stride as usize)?;
    let index_offset = take(&mut off, h.index_count as usize * h.index_stride as usize)?;
    let subs_at = take(&mut off, h.submesh_count as usize * SUBMESH_BYTES)?;
    let submeshes = (0..h.submesh_count as usize)
        .map(|i| {
            let s = subs_at + i * SUBMESH_BYTES;
            Submesh {
                index_offset: u32_at(bytes, s),
                index_count: u32_at(bytes, s + 4),
                // materialUUID[16] is bytes 8..24
                material_index: u32_at(bytes, s + 24),
                bone_map_offset: u16_at(bytes, s + 28),
                bone_map_count: u16_at(bytes, s + 30),
            }
        })
        .collect();
    take(&mut off, h.material_count as usize * COOKED_MATERIAL_BYTES)?;

    let mut clip_count = 0;
    if h.version >= 3 && h.bone_count > 0 {
        take(&mut off, h.bone_count as usize * COOKED_BONE_BYTES)?;
        let at = take(&mut off, 4)?;
        let skel = u32_at(bytes, at) as usize;
        if h.version >= 6 {
            take(&mut off, 8)?;
        }
        take(&mut off, skel)?;
        let at = take(&mut off, 4)?;
        clip_count = u32_at(bytes, at);
        for _ in 0..clip_count {
            let at = take(&mut off, 4)?;
            let name = u32_at(bytes, at) as usize;
            take(&mut off, name + 8)?; // name, mappedTracks, totalTracks
            let at = take(&mut off, 4)?;
            let blob = u32_at(bytes, at) as usize;
            if h.version >= 6 {
                take(&mut off, 8)?;
            }
            take(&mut off, blob)?;
        }
    }

    let mut lod_count = 0;
    if h.version >= 4 {
        let at = take(&mut off, 4)?;
        lod_count = u32_at(bytes, at);
        for _ in 0..lod_count {
            let fields = if h.version >= 5 { 5 } else { 4 };
            let at = take(&mut off, fields * 4)?;
            let vbytes = u32_at(bytes, at + 4) as usize;
            let ibytes = u32_at(bytes, at + 12) as usize;
            let ranges = if h.version >= 5 { u32_at(bytes, at + 16) as usize } else { 0 };
            take(&mut off, vbytes)?;
            take(&mut off, ibytes)?;
            take(&mut off, ranges * SUBMESH_BYTES)?;
        }
    }

    let mut bone_map = Vec::new();
    if h.version >= 7 {
        let at = take(&mut off, 4)?;
        let n = u32_at(bytes, at) as usize;
        let at = take(&mut off, n * 2)?;
        bone_map = (0..n).map(|i| u16_at(bytes, at + i * 2)).collect();
    }
    if off != bytes.len() {
        return Err(ReadError::TrailingBytes { parsed: off, total: bytes.len() });
    }
    Ok(MeshLayout { header: h, vertex_offset, index_offset, submeshes, clip_count, lod_count, bone_map })
}

pub fn read_mesh_from(path: &Path) -> Result<MeshLayout, ReadError> {
    let bytes = std::fs::read(path).map_err(|e| ReadError::Io(e.to_string()))?;
    read_mesh(&bytes)
}

pub fn read_materials_from(path: &Path) -> Result<Vec<CookedMaterial>, ReadError> {
    let bytes = std::fs::read(path).map_err(|e| ReadError::Io(e.to_string()))?;
    read_materials(&bytes)
}
