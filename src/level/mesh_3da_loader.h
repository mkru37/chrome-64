#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace chrome::level {

inline constexpr uint32_t k3daMagic = 0x5F414433u; // "3DA_"
inline constexpr uint32_t k3daVersion24 = 0x00000204u;

#pragma pack(push, 1)

struct Disk3daHeader {
    char     magic[4];              // +0x00: "3DA_" (0x5F414433)
    uint32_t version;               // +0x04: 0x00000204 (v2.4)
    uint32_t element_count;         // +0x08: number of elements (nodes) in tree
    uint32_t frame_count;           // +0x0C: animation frame count (min 1)
    uint32_t materials_offset;      // +0x10: file offset to Disk3daMaterial[material_count] (ptr32 in x86)
    uint32_t material_count;        // +0x14: material count
    uint32_t reserved_18[2];        // +0x18: 0
    uint32_t first_element_offset;  // +0x20: file offset to first Disk3daElement (ptr32 in x86)
    uint32_t reserved_24[6];        // +0x24: 0
    uint32_t has_collision;         // +0x3C: 1 if collision tree exists at end of file
    uint32_t collision_offset;      // +0x40: file offset to collision block
};
static_assert(sizeof(Disk3daHeader) == 0x44);

struct Disk3daElement {
    uint32_t type;                    // +0x00: 1=Mesh, 2=Skinned, 3=Dummy/Helper, 4=Bone
    char     name[32];                // +0x04: ASCII null-padded element name
    float    bbox_min[3];             // +0x24: AABB min (x, y, z)
    float    bbox_max[3];             // +0x30: AABB max (x, y, z)
    uint16_t parent_index;            // +0x3C: 0xFFFF = root; parent_index < current_index
    uint16_t flags_or_pad;            // +0x3E: alignment / flags
    uint32_t first_surface_offset;    // +0x40: file offset to first Disk3daSurface (ptr32 in x86)
    uint32_t surface_count;           // +0x44: surface count
    uint32_t pos_track_offset;        // +0x48: position track offset (0 = none)
    uint32_t rot_track_offset;        // +0x4C: rotation track offset (0 = none)
    uint32_t scale_track_offset;      // +0x50: scale track offset (0 = none)
    float    local_or_inv_matrix[16]; // +0x54: 4x4 matrix (64 B)
    uint32_t next_element_offset;     // +0x94: file offset to next Disk3daElement (0 = last)
};
static_assert(sizeof(Disk3daElement) == 0x98);

struct Disk3daSurface {
    uint32_t material_index;        // +0x00: index into Disk3daMaterial array
    uint32_t indices_offset;        // +0x04: file offset to uint16_t[index_count]
    uint32_t index_count;           // +0x08: index count (triangles = index_count / 3)
    uint32_t aux_offset;            // +0x0C: optional auxiliary data offset (0 in static meshes)
    uint32_t aux_count;             // +0x10: auxiliary element count
    uint32_t positions_offset;      // +0x14: file offset to float[vertex_count * 3]
    uint32_t tangents_offset;       // +0x18: optional file offset to float[vertex_count * 3]
    uint32_t colors_offset;         // +0x1C: optional file offset to uint32_t[vertex_count]
    uint32_t normals_offset;        // +0x20: file offset to float[vertex_count * 3]
    uint32_t uv_offsets[4];         // +0x24: up to 4 UV channels: float[vertex_count * 2] (0 = unused)
    uint32_t skin_weights_offset;   // +0x34: TODO(RE): Verify 0x34 (unused by 2-bone CPU skinning)
    uint32_t skin_bones_offset;     // +0x38: file offset to Disk3daSkinVertex[vertex_count] (RE-015)
    uint32_t vertex_count;          // +0x3C: vertex count
    uint32_t next_surface_offset;   // +0x40: file offset to next Disk3daSurface (0 = last)
};
static_assert(sizeof(Disk3daSurface) == 0x44);

// Stream 2 in CFile3DA::CreateSurfaces & CPU skinning (RE-015)
// Read from Disk3daSurface::skin_bones_offset (+0x38) for skinned elements (type == 2).
struct Disk3daSkinVertex {
    uint8_t  bone_indices[4]; // +0x00: [0..1] bone element indices in .3da; [2..3] unused (0xFF)
    uint16_t weights[4];      // +0x04: [0..1] fixed-point Q15 weights (0x8000 = 32768 = 1.0f); [2..3] = 0
};
static_assert(sizeof(Disk3daSkinVertex) == 0x0C);

struct Disk3daMaterial {
    char name[252];                 // +0x00: null-terminated material filename (e.g. "GlazLevel00 MT.mat")
};
static_assert(sizeof(Disk3daMaterial) == 0xFC);

// Keyframe track header referenced by pos_track_offset / rot_track_offset / scale_track_offset (FUN_10209970)
struct Disk3daTrackHeader {
    uint32_t vptr_or_id;            // +0x00: x86 vtable pointer patched on load
    uint8_t  flags;                 // +0x04
    uint32_t key_count;             // +0x05: number of keyframes
    uint32_t track_type;            // +0x09: 1=TCB, 2=Bezier, 3=Linear
    uint32_t data_offset;           // +0x0D: file offset to keyframe array
};
static_assert(sizeof(Disk3daTrackHeader) == 0x11);

// track_type == 4 (Euler XYZ rotation track) — FUN_1020a3b0
struct Disk3daEulerRotTrack {
    uint32_t vptr_or_id;            // +0x00
    uint8_t  flags;                 // +0x04
    uint32_t key_count;             // +0x05
    uint32_t track_type;            // +0x09 (4)
    uint8_t  pad[3];                // +0x0D
    uint32_t sub_track_offset[3];   // +0x10: 3x Disk3daTrackHeader for 1-component float angles (rad)
    uint32_t axis_order[3];         // +0x1C: e.g. {0, 1, 2} = X, Y, Z
    float    cached_quat[4];        // +0x28
};
static_assert(sizeof(Disk3daEulerRotTrack) == 0x38);

struct Disk3daKeyLinearFloat {
    int32_t frame;                  // +0x00
    float   value;                  // +0x04
};
static_assert(sizeof(Disk3daKeyLinearFloat) == 0x08);

struct Disk3daKeyBezierFloat {
    int32_t frame;                  // +0x00
    float   in_tan;                 // +0x04
    float   out_tan;                // +0x08
    float   value;                  // +0x0C
};
static_assert(sizeof(Disk3daKeyBezierFloat) == 0x10);

struct Disk3daKeyTcbFloat {
    int32_t frame;                  // +0x00
    float   tension;                // +0x04
    float   continuity;             // +0x08
    float   bias;                   // +0x0C
    float   ease_to;                // +0x10
    float   ease_from;              // +0x14
    float   value;                  // +0x18
    float   in_tan;                 // +0x1C
    float   out_tan;                // +0x20
};
static_assert(sizeof(Disk3daKeyTcbFloat) == 0x24);

// track_type == 3 (Linear), Vec3 (pos/scale) — FUN_1020c2a0 / FUN_1020c390 (RE-011)
struct Disk3daKeyLinearVec3 {
    int32_t frame;                  // +0x00: keyframe index
    float   value[3];               // +0x04: x, y, z
};
static_assert(sizeof(Disk3daKeyLinearVec3) == 0x10);

// track_type == 3 (Linear) or track_type == 2 (Bezier), Quat4 (rot) — FUN_1020c4b0 / FUN_10212b60 (RE-011)
struct Disk3daKeyQuat4 {
    int32_t frame;                  // +0x00: keyframe index
    float   quat[4];                // +0x04: x, y, z, w
};
static_assert(sizeof(Disk3daKeyQuat4) == 0x14);

// track_type == 2 (Bezier), Vec3 (pos/scale) — FUN_102129c0 (RE-011: value at +0x1C!)
struct Disk3daKeyBezierVec3 {
    int32_t frame;                  // +0x00: keyframe index
    float   in_tan[3];              // +0x04: incoming tangent
    float   out_tan[3];             // +0x10: outgoing tangent
    float   value[3];               // +0x1C: x, y, z
};
static_assert(sizeof(Disk3daKeyBezierVec3) == 0x28);

// track_type == 1 (TCB), Vec3 (pos/scale) — FUN_10211750 (RE-011)
struct Disk3daKeyTcbVec3 {
    int32_t frame;                  // +0x00: keyframe index
    float   tension;                // +0x04
    float   continuity;             // +0x08
    float   bias;                   // +0x0C
    float   ease_to;                // +0x10
    float   ease_from;              // +0x14
    float   value[3];               // +0x18: x, y, z
    float   in_tan[3];              // +0x24
    float   out_tan[3];             // +0x30
};
static_assert(sizeof(Disk3daKeyTcbVec3) == 0x3C);

// track_type == 1 (TCB), Quat4 (rot) — FUN_102120e0 (RE-011)
struct Disk3daKeyTcbQuat4 {
    int32_t frame;                  // +0x00: keyframe index
    float   tension;                // +0x04
    float   continuity;             // +0x08
    float   bias;                   // +0x0C
    float   ease_to;                // +0x10
    float   ease_from;              // +0x14
    float   quat[4];                // +0x18: x, y, z, w
    float   in_tan[4];              // +0x28
    float   out_tan[4];             // +0x38
};
static_assert(sizeof(Disk3daKeyTcbQuat4) == 0x48);

// Collision block header at Disk3daHeader::collision_offset (RE-010: FUN_10205820 / FUN_10207c60)
// All offsets inside the collision block are relative to Disk3daHeader::collision_offset.
struct Disk3daCollisionHeader {
    uint32_t octree_0_offset;       // +0x00: root Octree offset for full static LOD0 geometry (0 = none)
    uint32_t octree_1_offset;       // +0x04: root Octree offset for "CollisionHull_0" (0 = none)
    uint32_t meshes_offset;         // +0x08: offset to first Disk3daCollisionMesh (animated elements, 0 = none)
    uint32_t mesh_count;            // +0x0C: number of Disk3daCollisionMesh records
};
static_assert(sizeof(Disk3daCollisionHeader) == 0x10);

// Collision Octree node (RE-010: FUN_102057e0 / FUN_10207aa0)
struct Disk3daCollisionOctreeNode {
    float    center[3];             // +0x00: AABB center in local .3da space
    float    half_extents[3];       // +0x0C: AABB half-extents (with margin from FUN_10206db0)
    uint32_t triangles_offset;      // +0x18: offset to Disk3daCollisionTriangle[tri_count] (0 = none)
    uint32_t tri_count;             // +0x1C: triangle count in this node
    uint32_t children_offsets[8];   // +0x20: offsets to 8 child Octree nodes (0 = empty octant)
};
static_assert(sizeof(Disk3daCollisionOctreeNode) == 0x40);

// Single collision triangle inside an Octree node (RE-010: FUN_10205890 / FUN_102076c0)
struct Disk3daCollisionTriangle {
    float    edge1[3];              // +0x00: v1 - v0 (local .3da space)
    float    edge2[3];              // +0x0C: v2 - v0 (local .3da space)
    float    v0[3];                 // +0x18: first vertex (v1 = v0 + edge1, v2 = v0 + edge2)
    uint16_t material_flags;        // +0x24: 0 on disk; filled at runtime from material.surface_flags
    uint16_t material_index;        // +0x26: index into Disk3daMaterial[] (0xFFFF = none)
    float    uv0[2];                // +0x28: UV of v0
    float    uv_edge1[2];           // +0x30: uv1 - uv0
    float    uv_edge2[2];           // +0x38: uv2 - uv0
};
static_assert(sizeof(Disk3daCollisionTriangle) == 0x40);

// Collision mesh for a single animated element (RE-010: FUN_10205820 / FUN_10207c60)
struct Disk3daCollisionMesh {
    uint32_t element_index;         // +0x00: element index in .3da hierarchy
    uint32_t vertices_offset;       // +0x04: offset to float[vertex_count * 3]
    uint32_t mat_indices_offset;    // +0x08: offset to uint16_t[face_count]
    uint32_t mat_flags_offset;      // +0x0C: offset to uint16_t[face_count] (0 on disk)
    uint32_t indices_offset;        // +0x10: offset to uint16_t[face_count * 3]
    uint32_t face_uvs_offset;       // +0x14: offset to float[face_count * 6]
    uint32_t face_count;            // +0x18: triangle count
    uint32_t vertex_count;          // +0x1C: vertex count
    uint32_t next_mesh_offset;      // +0x20: offset to next Disk3daCollisionMesh (relative to collision_offset)
};
static_assert(sizeof(Disk3daCollisionMesh) == 0x24);

#pragma pack(pop)

struct Runtime3daSurface {
    uint32_t material_index = 0;
    std::vector<uint16_t> indices;
    std::vector<float> positions;          // 3 * vertex_count
    std::vector<float> normals;            // 3 * vertex_count (optional)
    std::vector<float> tangents;           // 3 * vertex_count (optional)
    std::vector<uint32_t> colors;          // vertex_count (optional)
    std::array<std::vector<float>, 4> uvs; // 2 * vertex_count each (optional)
    std::vector<Disk3daSkinVertex> skin_vertices; // vertex_count entries for type == 2 (RE-015)
    uint32_t vertex_count = 0;
};

struct Runtime3daKeyframeVec3 {
    float frame = 0.0f;
    float value[3] = {0.0f, 0.0f, 0.0f};
};

struct Runtime3daKeyframeQuat {
    float frame = 0.0f;
    float quat[4] = {0.0f, 0.0f, 0.0f, 1.0f};
};

struct Runtime3daAnimTracks {
    std::vector<Runtime3daKeyframeVec3> pos_keys;
    std::vector<Runtime3daKeyframeQuat> rot_keys;
    std::vector<Runtime3daKeyframeVec3> scale_keys;
};

struct Runtime3daElement {
    uint32_t type = 0;
    std::string name;
    float bbox_min[3] = {0.0f, 0.0f, 0.0f};
    float bbox_max[3] = {0.0f, 0.0f, 0.0f};
    int32_t parent_index = -1; // -1 for 0xFFFF
    float local_matrix[16] = {};
    float rest_matrix[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };
    bool has_rest_transform = false;
    bool has_animation_tracks = false;
    Runtime3daAnimTracks anim_tracks;
    std::vector<Runtime3daSurface> surfaces;
};

struct Runtime3daCollisionTriangle {
    float v0[3] = {0.0f, 0.0f, 0.0f};
    float edge1[3] = {0.0f, 0.0f, 0.0f};
    float edge2[3] = {0.0f, 0.0f, 0.0f};
    uint16_t material_flags = 0;
    uint16_t material_index = 0xFFFFu;
    // SRC: ChromeEngine2.c:293132 (material +0x152 SurfaceID), 83211-83238 (FUN_100a9f00)
    int16_t surface_id = 0;
};

struct Runtime3daCollisionOctreeNode {
    float center[3] = {0.0f, 0.0f, 0.0f};
    float half_extents[3] = {0.0f, 0.0f, 0.0f};
    uint32_t tri_offset = 0;
    uint32_t tri_count = 0;
    int32_t children[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
};

struct Runtime3daCollisionOctree {
    std::vector<Runtime3daCollisionOctreeNode> nodes; // node 0 = root
    std::vector<Runtime3daCollisionTriangle> triangles;
    bool Empty() const { return nodes.empty(); }
};

struct Runtime3daCollisionAnimMesh {
    uint32_t element_index = 0;
    std::vector<float> vertices;         // 3 * vertex_count
    std::vector<uint16_t> indices;       // 3 * face_count
    std::vector<uint16_t> mat_indices;   // face_count
    std::vector<uint16_t> mat_flags;     // face_count
    // SRC: ChromeEngine2.c:293132 (SurfaceID +0x152), 275113-275160 (FUN_10207960)
    std::vector<int16_t> mat_surface_ids; // face_count
};

struct Runtime3daCollisionData {
    Runtime3daCollisionOctree full_octree;                // octree_0 (full static geometry)
    Runtime3daCollisionOctree hull_octree;                // octree_1 ("CollisionHull_0")
    std::vector<Runtime3daCollisionAnimMesh> anim_meshes; // meshes[] (animated elements)
    // Conservative object-space AABB across all keyframes of anim_meshes (for broad-phase grid when static octree is empty/NaN)
    // SRC: ChromeEngine2.c:28178-28600 (FUN_10025d90), 275325 (FUN_10207c60)
    bool has_anim_bounds = false;
    float anim_bounds_min[3] = {0.0f, 0.0f, 0.0f};
    float anim_bounds_max[3] = {0.0f, 0.0f, 0.0f};

    // Matches FUN_10208fb0: prefer CollisionHull_0, fallback to full_octree
    const Runtime3daCollisionOctree* PreferredPhysicsOctree() const {
        if (!hull_octree.Empty()) return &hull_octree;
        if (!full_octree.Empty()) return &full_octree;
        return nullptr;
    }

    // Matches FUN_102083d0 (TraceObjects): raycasts always trace full_octree first
    const Runtime3daCollisionOctree* PreferredRayOctree() const {
        if (!full_octree.Empty()) return &full_octree;
        if (!hull_octree.Empty()) return &hull_octree;
        return nullptr;
    }

    bool Empty() const {
        return full_octree.Empty() && hull_octree.Empty() && anim_meshes.empty();
    }
};

struct Runtime3daMesh {
    uint32_t version = 0;
    uint32_t frame_count = 1;
    bool has_collision = false;
    uint32_t collision_offset = 0;
    std::vector<std::string> materials;
    // SRC: ChromeEngine2.c:293114-293140 (SurfaceFlag +0x150, SurfaceID +0x152), 275113-275210 (FUN_10207960/FUN_10207a10)
    std::vector<uint16_t> material_surface_flags;
    std::vector<int16_t> material_surface_ids;
    std::vector<Runtime3daElement> elements;
    Runtime3daCollisionData collision;
    // Cached whole-mesh local-space AABB across renderable elements (for FUN_10058e50 CControlObject::GetWorldAABB)
    // SRC: ChromeEngine2.c:55460-55515 (FUN_10058e50)
    bool has_local_aabb = false;
    float local_aabb_min[3] = {0.0f, 0.0f, 0.0f};
    float local_aabb_max[3] = {0.0f, 0.0f, 0.0f};
    // Cached coarse bounding box in root element[0] local space (CModelObject+0x2AC / CMeshObject+0x5D0)
    // and object-space extents box (CModelObject+0x270 / CMeshObject+0x594 = FUN_10024040(elem[0].rest_matrix, coarse_box)).
    // Used by ECollTraceFlags._COARSE_BOX (1), _COARSE_ELIPSOID (2), and _EXTENTS (6) in CMeshObject::Trace (0x1007AB60/ABA7/AD7E).
    // SRC: ChromeEngine2.c:26743-26873 (FUN_100237b0), 27014-27050 (FUN_10024040), Original/ChromeEngine2.dll:0x1007AB60-0x1007AD9B
    bool has_coarse_box = false;
    float coarse_box_min[3] = {0.0f, 0.0f, 0.0f};
    float coarse_box_max[3] = {0.0f, 0.0f, 0.0f};
    float extents_box_min[3] = {0.0f, 0.0f, 0.0f};
    float extents_box_max[3] = {0.0f, 0.0f, 0.0f};
    // Full 3D diagonal of extents_box (CMesh+0x264), copied to CControlObject::objectSize (+0x294) on LoadMesh
    // SRC: ChromeEngine2.c:26883-26886 (FUN_100237b0), Original/ChromeEngine2.dll:0x1007bf20-0x1007bf30
    float mesh_size = 0.0f;
};

// Propagates material SurfaceFlag (+0x150) and SurfaceID (+0x152) into octree & anim_meshes
// SRC: ChromeEngine2.c:275113-275210 (FUN_10207960/FUN_10207a10), 288040-288062
void PropagateMaterialSurfaceProps(Runtime3daCollisionData& collision,
                                   const std::vector<uint16_t>& materialSurfaceFlags,
                                   const std::vector<int16_t>& materialSurfaceIds);

bool Load3daMemory(const uint8_t* data, size_t size, Runtime3daMesh& outMesh, std::string& outError);
bool Load3daFile(const std::filesystem::path& path, Runtime3daMesh& outMesh, std::string& outError);

// Evaluates a single element's local TRS matrix at the given frame (SRC: ChromeEngine2.c:31245 FUN_1002a6b0, FUN_1002a970)
void EvaluateElementLocalMatrix(const Runtime3daElement& el,
                                float frame,
                                float outLocalMat[16]);

// Evaluates a single element's blended local TRS matrix between (elA, frameA) and (elB, frameB)
// using morph factor alpha in [0, 1] (SRC: ChromeEngine2.c:31245-31268 FUN_1002a6b0 / FUN_1002aa10)
void EvaluateElementLocalMatrixBlended(const Runtime3daElement* elA,
                                       float frameA,
                                       const Runtime3daElement& elB,
                                       float frameB,
                                       float alpha,
                                       float outLocalMat[16]);

// Evaluates hierarchical element world matrices (in mesh local space) at the given animation frame (RE-011)
void EvaluateElementMatrices(const Runtime3daMesh& mesh,
                             float frame,
                             std::vector<std::array<float, 16>>& outWorldMatrices);

// Evaluates blended hierarchical element world matrices between (meshA, frameA) and (meshB, frameB)
// using morph factor alpha in [0, 1] (SRC: ChromeEngine2.c:31245-31268 FUN_1002a6b0 / FUN_1002aa10)
void EvaluateElementMatricesBlended(const Runtime3daMesh& meshA,
                                    float frameA,
                                    const Runtime3daMesh& meshB,
                                    float frameB,
                                    float alpha,
                                    std::vector<std::array<float, 16>>& outWorldMatrices);

// Returns true if the mesh has frame_count > 1 and at least one multi-keyframe animation track
bool MeshHasKeyframedAnimation(const Runtime3daMesh& mesh);

// Builds a single-node fallback collision octree from static LOD0 elements when has_collision==0 or octrees are empty
bool BuildFallbackCollisionOctree(const Runtime3daMesh& mesh, Runtime3daCollisionOctree& outOctree);

size_t Compute3daTriangleCount(const Runtime3daMesh& mesh);
size_t Compute3daVertexCount(const Runtime3daMesh& mesh);

} // namespace chrome::level
