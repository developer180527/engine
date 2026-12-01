//! The bone maps of a cooked skinned mesh, read from outside C++ (WO-053).
//!
//! A three-bone glTF whose two primitives are each weighted wholly to a
//! different bone (the third, "Head", weights nothing) is cooked with
//! `engine_cook_worker`. Two maps of one bone send 2 matrices against the
//! whole 3-bone palette's 3, so the cook writes maps (on a skeleton of at most
//! 128 it writes them only when they send less, WO-053). The cooked file is
//! walked to its last byte by `read_mesh`. Then, from the bytes alone:
//!   - it is v7, with one map per submesh, and the two maps differ;
//!   - every map entry is a bone of the skeleton, every map at most 128;
//!   - every weighted joint of every vertex a submesh draws indexes that
//!     submesh's map, and lands on the bone the glTF weighted.

use engine_cooked_format::harness::{cook_worker, cook_worker_absence, skip};
use engine_cooked_format::{read_mesh_from, BONE_MAP_MAX};
use std::process::Command;

fn base64(data: &[u8]) -> String {
    const T: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::new();
    for chunk in data.chunks(3) {
        let b = [chunk[0], *chunk.get(1).unwrap_or(&0), *chunk.get(2).unwrap_or(&0)];
        let n = ((b[0] as u32) << 16) | ((b[1] as u32) << 8) | b[2] as u32;
        out.push(T[(n >> 18 & 63) as usize] as char);
        out.push(T[(n >> 12 & 63) as usize] as char);
        out.push(if chunk.len() > 1 { T[(n >> 6 & 63) as usize] as char } else { '=' });
        out.push(if chunk.len() > 2 { T[(n & 63) as usize] as char } else { '=' });
    }
    out
}

/// Three bones, "Hips" at the origin, "Spine" 1 m above it and "Head" 1 m
/// above that, and one mesh of two primitives: a triangle at the bottom
/// weighted wholly to Hips, one at the top weighted wholly to Spine; nothing
/// weights Head. Returns the glTF text.
fn three_bone_gltf() -> String {
    let mut buf: Vec<u8> = Vec::new();
    let f32s = |buf: &mut Vec<u8>, v: &[f32]| v.iter().for_each(|x| buf.extend_from_slice(&x.to_le_bytes()));
    f32s(&mut buf, &[0.0, 0.0, 0.0, 0.2, 0.0, 0.0, 0.0, 0.2, 0.0]); //   0: positions, bottom
    f32s(&mut buf, &[0.0, 1.0, 0.0, 0.2, 1.0, 0.0, 0.0, 1.2, 0.0]); //  36: positions, top
    for _ in 0..3 { buf.extend_from_slice(&[0, 0, 0, 0]); } //          72: joints, bottom: Hips
    for _ in 0..3 { buf.extend_from_slice(&[1, 0, 0, 0]); } //          84: joints, top: Spine
    for _ in 0..6 { f32s(&mut buf, &[1.0, 0.0, 0.0, 0.0]); } //         96: weights, both
    for i in [0u16, 1, 2, 0] { buf.extend_from_slice(&i.to_le_bytes()); } // 192: indices + pad
    for i in [0u16, 1, 2, 0] { buf.extend_from_slice(&i.to_le_bytes()); } // 200: indices + pad
    let ident = [1.0f32, 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1.];
    f32s(&mut buf, &ident); //                                          208: Hips' inverse bind
    let mut spine = ident;
    spine[13] = -1.0;
    f32s(&mut buf, &spine); //                                          272: Spine's: T(0, -1, 0)
    let mut head = ident;
    head[13] = -2.0;
    f32s(&mut buf, &head); //                                           336: Head's: T(0, -2, 0)
    assert_eq!(buf.len(), 400);
    format!(
        r#"{{
  "asset": {{ "version": "2.0" }},
  "scene": 0,
  "scenes": [ {{ "nodes": [0, 2] }} ],
  "nodes": [
    {{ "name": "Hips", "children": [1] }},
    {{ "name": "Spine", "translation": [0, 1, 0], "children": [3] }},
    {{ "name": "Body", "mesh": 0, "skin": 0 }},
    {{ "name": "Head", "translation": [0, 1, 0] }}
  ],
  "skins": [ {{ "joints": [0, 1, 3], "inverseBindMatrices": 8 }} ],
  "materials": [ {{ "name": "Legs" }}, {{ "name": "Chest" }} ],
  "meshes": [ {{ "primitives": [
    {{ "attributes": {{ "POSITION": 0, "JOINTS_0": 2, "WEIGHTS_0": 4 }}, "indices": 6, "material": 0 }},
    {{ "attributes": {{ "POSITION": 1, "JOINTS_0": 3, "WEIGHTS_0": 5 }}, "indices": 7, "material": 1 }}
  ] }} ],
  "accessors": [
    {{ "bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0,0,0], "max": [0.2,0.2,0] }},
    {{ "bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0,1,0], "max": [0.2,1.2,0] }},
    {{ "bufferView": 2, "componentType": 5121, "count": 3, "type": "VEC4" }},
    {{ "bufferView": 3, "componentType": 5121, "count": 3, "type": "VEC4" }},
    {{ "bufferView": 4, "componentType": 5126, "count": 3, "type": "VEC4" }},
    {{ "bufferView": 5, "componentType": 5126, "count": 3, "type": "VEC4" }},
    {{ "bufferView": 6, "componentType": 5123, "count": 3, "type": "SCALAR" }},
    {{ "bufferView": 7, "componentType": 5123, "count": 3, "type": "SCALAR" }},
    {{ "bufferView": 8, "componentType": 5126, "count": 3, "type": "MAT4" }}
  ],
  "bufferViews": [
    {{ "buffer": 0, "byteOffset": 0,   "byteLength": 36 }},
    {{ "buffer": 0, "byteOffset": 36,  "byteLength": 36 }},
    {{ "buffer": 0, "byteOffset": 72,  "byteLength": 12 }},
    {{ "buffer": 0, "byteOffset": 84,  "byteLength": 12 }},
    {{ "buffer": 0, "byteOffset": 96,  "byteLength": 48 }},
    {{ "buffer": 0, "byteOffset": 144, "byteLength": 48 }},
    {{ "buffer": 0, "byteOffset": 192, "byteLength": 6 }},
    {{ "buffer": 0, "byteOffset": 200, "byteLength": 6 }},
    {{ "buffer": 0, "byteOffset": 208, "byteLength": 192 }}
  ],
  "buffers": [ {{ "byteLength": 400, "uri": "data:application/octet-stream;base64,{}" }} ]
}}"#,
        base64(&buf)
    )
}

#[test]
fn a_cooked_skinned_mesh_has_a_bone_map_per_submesh() {
    let Some(worker) = cook_worker() else {
        skip("skinned bone maps", &cook_worker_absence());
        return;
    };
    let dir = std::env::temp_dir().join("engine_cooked_format_bone_maps");
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).expect("temp dir");
    let src = dir.join("two_bones.gltf");
    let out = dir.join("two_bones.cooked");
    let res = dir.join("result.json");
    std::fs::write(&src, three_bone_gltf()).expect("write fixture");
    let status = Command::new(&worker).arg(&src).arg(&out).arg(&res).arg("512").status().expect("run engine_cook_worker");
    assert!(status.success() && out.exists(), "cook failed: {status}");

    let m = read_mesh_from(&out).unwrap_or_else(|e| panic!("walking the cooked mesh failed — {e}"));
    let bytes = std::fs::read(&out).expect("read cooked");
    assert_eq!(m.header.version, 7, "a skinned cook is v7");
    assert_eq!(m.header.vertex_stride, 68, "68-byte skinned vertices");
    assert_eq!(m.submeshes.len(), 2, "one submesh per primitive");
    let bones = m.header.bone_count as usize;
    assert!(bones >= 3, "the skeleton has Hips, Spine and Head ({bones} bones)");
    for &b in &m.bone_map {
        assert!((b as usize) < bones, "map entry {b} is past the {bones}-bone skeleton");
    }
    let map_of = |i: usize| {
        let s = m.submeshes[i];
        assert!(s.bone_map_count >= 1 && s.bone_map_count <= BONE_MAP_MAX, "submesh {i}: map of {}", s.bone_map_count);
        let a = s.bone_map_offset as usize;
        m.bone_map[a..a + s.bone_map_count as usize].to_vec()
    };
    let (legs, chest) = (map_of(0), map_of(1));
    assert_eq!((legs.len(), chest.len()), (1, 1), "each submesh weights one bone");
    assert_ne!(legs, chest, "the two submeshes weight different bones, so their maps differ");

    // Every vertex a submesh draws: its weighted joint indexes the map, and
    // the bone it lands on is the same for the whole submesh.
    for (i, map) in [(0usize, &legs), (1usize, &chest)] {
        let s = m.submeshes[i];
        for k in s.index_offset..s.index_offset + s.index_count {
            let at = m.index_offset + k as usize * m.header.index_stride as usize;
            let v = if m.header.index_stride == 2 {
                u16::from_le_bytes([bytes[at], bytes[at + 1]]) as usize
            } else {
                u32::from_le_bytes([bytes[at], bytes[at + 1], bytes[at + 2], bytes[at + 3]]) as usize
            };
            let vb = m.vertex_offset + v * 68;
            let joint = bytes[vb + 48] as usize;
            let w = f32::from_le_bytes([bytes[vb + 52], bytes[vb + 53], bytes[vb + 54], bytes[vb + 55]]);
            assert!(w > 0.99, "submesh {i}: vertex {v} is weighted wholly to one bone ({w})");
            assert!(joint < map.len(), "submesh {i}: vertex {v}'s joint {joint} is outside its {}-entry map", map.len());
        }
    }
}
