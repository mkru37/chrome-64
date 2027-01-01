#pragma once

#include "level/movie_loader.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace chrome::level {

#pragma pack(push, 1)
struct DiskMapChunkHeader {
    uint16_t id;    // Chunk ID (0x0000=Root, 0x0001=Terrain, 0x0003=GameObject, etc.)
    uint32_t size;  // Payload size in bytes (excluding this 6-byte header)
};
static_assert(sizeof(DiskMapChunkHeader) == 6);

// Sub-chunk 0x000D (16 B) — CControlObject::LoadChunk (0x10059ad0)
struct DiskControlObjectFlags {
    uint32_t flags;       // +0x00: (flags & 0xFFFDF97F | 0x5040000) ^ 0x100000
    uint32_t param_1e8;   // +0x04: this+0x1E8
    float    param_1f0;   // +0x08: this+0x1F0 (typically 100.0f)
    uint32_t param_200;   // +0x0C: this+0x200 (typically 0x12)
};
static_assert(sizeof(DiskControlObjectFlags) == 16);

// Root chunk 0x0007 (0x1C B) — CModule fog parameters
struct DiskLevelFog {
    float    color_r;     // +0x00: R [0..1]
    float    color_g;     // +0x04: G [0..1]
    float    color_b;     // +0x08: B [0..1]
    float    color_a;     // +0x0C: A [0..1]
    float    fog_near;    // +0x10: world-space fog start
    float    fog_far;     // +0x14: world-space fog end
    uint32_t flags;       // +0x18: bit 0 = fog enabled
};
static_assert(sizeof(DiskLevelFog) == 0x1C);

// Root chunk 0x0009 -> sub-chunk 0x000B (0x390 B) — CSky (FUN_10035710)
struct DiskSkyData {
    char     mesh_path[256];    // +0x000: e.g. ".\Data\Meshes\SKY\NieboLevel00.3DA"
    float    sun_params[3];     // +0x100: sun direction / angles
    char     sun_texture[256];  // +0x10C: e.g. "ER_slonce_PS.png"
    char     flare_texture[256];// +0x20C: e.g. "ER_flary_PS.png"
    float    flare_uv_data[32]; // +0x30C: sun flare UV rects
    uint32_t flare_count;       // +0x38C: number of flare elements
};
static_assert(sizeof(DiskSkyData) == 0x390);

// Root chunk 0x0008 -> sub-chunk 0x000C — CTrees::LoadChunk (ChromeEngine2.c:49315)
struct DiskTreesGridHeader {
    float   min_x;          // +0x00
    float   min_z;          // +0x04
    float   cell_size_x;    // +0x08
    float   cell_size_z;    // +0x0C
    float   inv_cell_x;     // +0x10
    float   inv_cell_z;     // +0x14
    int32_t grid_x;         // +0x18
    int32_t grid_z;         // +0x1C
};
static_assert(sizeof(DiskTreesGridHeader) == 0x20);

// Single tree instance in 0x0008 -> 0x000C — FUN_1004bc50 (ChromeEngine2.c:49504)
struct DiskTreeInstance {
    float    world_matrix[16]; // +0x00: 4x4 world transform (translation in [12..14])
    uint32_t tree_type_index;  // +0x40: index into tree_types table
    float    param_60;         // +0x44: radius / LOD scale
    float    param_64;         // +0x48: typically 1.0f
    uint32_t flags;            // +0x4C: instance flags
};
static_assert(sizeof(DiskTreeInstance) == 0x50);

// Tree type descriptor in 0x0008 -> 0x000C (ChromeEngine2.c:49392-49394)
struct DiskTreeType {
    char     path[128];        // +0x00: .3da mesh path (kind==0) or grass sprite .png (kind==2)
    uint32_t kind;             // +0x80: 0 = 3D mesh (.3DA), 2 = grass/foliage sprite (.png)
    float    param_84;         // +0x84: density / scale parameter
};
static_assert(sizeof(DiskTreeType) == 0x88);

// CTrees visibility range sub-chunks inside 0x0008 (IChunkLoader subobject at CTrees+4)
// SRC: ChromeEngine2.c:45177-45180 (FUN_10044490 CTrees defaults), 49419-49425 (0x000F), 49456-49464 (0x004F)
struct DiskTreesVisibilityV1 {
    float vis_far;             // +0x00: CTrees+0x20d8 (this_loader+0x20d4)
    float param_20dc;          // +0x04: CTrees+0x20dc (this_loader+0x20d8)
    float lod_scale;           // +0x08: CTrees+0x20e0 (this_loader+0x20dc)
};
static_assert(sizeof(DiskTreesVisibilityV1) == 0x0C);

struct DiskTreesVisibilityV2 {
    float vis_far;             // +0x00: CTrees+0x20d8 (this_loader+0x20d4)
    float param_20dc;          // +0x04: CTrees+0x20dc (this_loader+0x20d8)
    float lod_scale;           // +0x08: CTrees+0x20e0 (this_loader+0x20dc)
    float vis_near;            // +0x0C: CTrees+0x20d4 (this_loader+0x20d0)
};
static_assert(sizeof(DiskTreesVisibilityV2) == 0x10);

// Root chunk 0x0011 -> sub-chunk 0x0060 — CGrass serialized quadtree header
// SRC: ChromeEngine2.c:18721 (ChunkSaveStart 0x11), 40873-40965 (FUN_1003d210), 41217 (this+0x44 visMultiplier)
struct DiskGrassHeader {
    float min_x;               // +0x00: quadtree origin X (this+0x2c)
    float min_z;               // +0x04: quadtree origin Z (this+0x30)
    float world_size;          // +0x08: quadtree total span (this+0x34)
    float cell_size;           // +0x0C: leaf cell size (this+0x38)
    float param_40;            // +0x10: quadtree param (this+0x40)
    float vis_multiplier;      // +0x14: global visibility multiplier (this+0x44, e.g. 50000.0f)
};
static_assert(sizeof(DiskGrassHeader) == 0x18);

// Single quadtree leaf header in 0x0011 -> 0x0060 (CGrass leaf node AABB + per-type counts)
// SRC: ChromeEngine2.c:41449-41457, 42783-42786 (10 uint16 type counts at leaf+0x1c)
struct DiskGrassLeafHeader {
    float    aabb_min[3];      // +0x00: leaf min XYZ
    float    aabb_max[3];      // +0x0C: leaf max XYZ
    uint16_t type_counts[10];  // +0x18: instance count for each of max 10 grass types
};
static_assert(sizeof(DiskGrassLeafHeader) == 0x2C);

// Single quantized grass clump instance in 0x0011 -> 0x0060 (10 B per instance)
// SRC: ChromeEngine2.c:41465 (pusher=0x400), 41580-41601 (qx/qy/qz/sizeIdx/brightness), 42077-42081, 42789-42791, 43069-43075
struct DiskGrassInstance {
    uint16_t qx;               // +0x00: quantized X in [aabb_min[0]..aabb_max[0]]
    uint16_t qy;               // +0x02: quantized Y in [aabb_min[1]..aabb_max[1]]
    uint16_t qz;               // +0x04: quantized Z in [aabb_min[2]..aabb_max[2]]
    uint8_t  size_index;       // +0x06: index into 256-entry (width, height) palette (this+0x87c)
    uint8_t  brightness;       // +0x07: precomputed terrain shadow/light brightness (0..255)
    uint16_t pusher_slot;      // +0x08: runtime pusher slot (0x0400 = idle)
};
static_assert(sizeof(DiskGrassInstance) == 0x0A);

// Portal sector AABB sub-chunk 0x003A (0x18 B) — CGroupObject::LoadChunk
// SRC: ChromeEngine2.c:58628-58632, 58752-58756, docs/re/RE-033-vehicles-ragdoll-portals-pathmap.md §3.1
struct DiskPortalBoundsChunk {
    float minX, minY, minZ;    // +0x00..+0x0B
    float maxX, maxY, maxZ;    // +0x0C..+0x17
};
static_assert(sizeof(DiskPortalBoundsChunk) == 0x18);

// Dynamic light sub-chunk 0x0061 header & tail — CLightObject::LoadChunk
// Layout: DiskLightObjectChunkHeader (0x18 B) + Stl2 spotmap string + DiskLightObjectChunkTail (0x0C B)
// SRC: ChromeEngine2.c:59356-59370 (ELightType), 284643-284656 (CLight +0x1F4..+0x214),
//      verified on Data/Films/Sterowka/Sterowka.map & Data/Levels/Level00/Level00.map
struct DiskLightObjectChunkHeader {
    float    color[4];         // +0x00: RGBA linear color (CLight +0x1F4..+0x200)
    int32_t  light_type;       // +0x10: ELightType (0=dir, 1=omni, 2=omni2, 3..5=spot)
    uint32_t enabled_flag;     // +0x14: non-zero when dynamic light is active
};
static_assert(sizeof(DiskLightObjectChunkHeader) == 0x18);

struct DiskLightObjectChunkTail {
    float min_distance;        // +0x00: CLight +0x20C (normalized by object scale)
    float max_distance;        // +0x04: CLight +0x210 (normalized by object scale)
    float attenuation_at_max;  // +0x08: CLight +0x214
};
static_assert(sizeof(DiskLightObjectChunkTail) == 0x0C);

// Water sub-chunk 0x0046 fixed header (0x2D B) followed by Stl2 material path — CWater::SaveChunk/LoadChunk (chunk 0x0019)
// SRC: ChromeEngine2.c:18725-18729 (ChunkSaveStart 0x19 -> CWater), 37690-37709 (FUN_10037390 CWater defaults +0x34..+0x48, +0x128..+0x13C)
struct DiskWaterChunk0046Header {
    uint8_t enabled;           // +0x00: CWater +0x13C
    float   pos[3];            // +0x01: CWater +0x34..+0x3C (pos[1] = water level Y)
    float   size[3];           // +0x0D: CWater +0x40..+0x48 (water quadtree XZ size)
    float   wave_params[5];    // +0x19: CWater +0x128..+0x138 (default 6, 10, 10, 4, 0.003)
};
static_assert(sizeof(DiskWaterChunk0046Header) == 0x2D);

// Water sub-chunk 0x0068 underwater parameters (0x34 B) — CWater::SaveChunk/LoadChunk (chunk 0x0019)
// SRC: ChromeEngine2.c:18725-18729, 37740-37758 (FUN_10037390 CWater +0x15C..+0x1CD)
struct DiskWaterChunk0068 {
    float   fov_wave_speed_lr;      // +0x00: CWater +0x170
    float   fov_wave_speed_tb;      // +0x04: CWater +0x174
    float   fov_wave_amplitude;     // +0x08: CWater +0x178
    uint8_t underwater_fog_enabled; // +0x0C: CWater +0x1CC
    float   underwater_fog_color[3];// +0x0D: CWater +0x1B8..+0x1C0
    float   underwater_fog_near;    // +0x19: CWater +0x1C4
    float   underwater_fog_far;     // +0x1D: CWater +0x1C8
    uint8_t underwater_sky_visible; // +0x21: CWater +0x16C
    float   underwater_color[4];    // +0x22: CWater +0x15C..+0x168
    uint8_t tail_flags[2];          // +0x32: CWater +0x1CD + pad
};
static_assert(sizeof(DiskWaterChunk0068) == 0x34);
#pragma pack(pop)

enum class MapBaseType : uint32_t {
    Unknown       = 0x0000,
    GameObject    = 0x0001,
    Module        = 0x1000,
    ControlObject = 0x4000,
    MeshObject    = 0x4001,
    LightObject   = 0x4002,
    GroupObject   = 0x4003,
};

struct RuntimeTerrainDescriptor {
    bool present = false;
    std::string height_path;
    std::string detail_tex;
    std::string color_tex;
    std::string shadow_tex;
    std::string horizon_mat;
    float size[3] = {0.0f, 0.0f, 0.0f};
    float detail_tile = 0.0f;
    uint8_t flags = 0;
    uint32_t horizon_flags = 0;
};

struct RuntimeLevelFog {
    float color[3] = {0.0f, 0.0f, 0.0f};
    float near_dist = 0.0f;
    float far_dist = 0.0f;
    uint32_t flags = 0;
    bool enabled = false;
    int fog_type = 0; // 0=none, 1=linear, 2=exp, 3=exp2
    float density = 0.0f;
};

struct RuntimeLevelSky {
    std::string mesh_path;
    float sun_params[3] = {0.0f, 1.0f, 0.0f};
    std::string sun_texture;
    std::string flare_texture;
    uint32_t flare_count = 0;
    bool valid = false;
};

struct RuntimeMapAction {
    std::string action_class;         // e.g. "act_OpenClose", "act_LockUnlock", "act_EnableDisable", "act_Appear"
    uint32_t target_object_id = 0;    // primary cObject / cTarget ref
    std::vector<uint32_t> target_ids; // all target object IDs (cObject, aObjects, cTargets)
    int32_t mode = 0;                 // enum / int mode (e.g. 0=Open/Unlock/Enable, 1=Close/Lock/Disable, 2=Toggle)
    bool has_bool_param = false;
    bool bool_param = false;
};

struct RuntimeInteractiveAttributes {
    // TriggerObject base
    bool has_active_trigger = false;
    bool active_trigger = true;
    std::string active_element;
    bool force_whole_object_collision = false;
    std::string tip;
    std::vector<RuntimeMapAction> on_execute;
    std::vector<RuntimeMapAction> on_open;
    std::vector<RuntimeMapAction> on_close;
    std::vector<RuntimeMapAction> terminal_actions;

    // Doors / Gates / Buttons
    float door_reaction_distance = 150.0f;
    bool has_lock = false;
    bool lock = false;
    bool opened = false;
    bool multiple_use = true;
    bool close_ignores_open_anim = true;
    bool open_after_unlock = false;
    int32_t open_start_frame = -1;
    int32_t open_end_frame = -1;
    uint32_t controlled_doors_id = 0;
    std::vector<uint32_t> indicator_ids;
    std::string required_card_name;
    std::string open_sound;
    std::string close_sound;
    std::string start_sound;
    std::string moving_sound;
    std::string stop_sound;

    // Lifts
    float move_speed = 300.0f;
    float moving_distance = 1000.0f;
    bool locked_for_player = false;
    std::vector<uint32_t> floor_ids;
    uint32_t floor_doors_id = 0;
    uint32_t controlled_lift_id = 0;
    uint32_t floor_ref_id = 0;
    uint32_t twin_button_id = 0;

    // AnimatedScreen / Terminals
    std::string materials_list;
    int32_t startup_screen_idx = 0;
    float blink_time = 0.5f;
    int32_t default_state_texture = 0;
    int32_t alarm_id = 0;
    uint32_t alarm_ref_id = 0;
    std::string hud_hack_title;
};

struct RuntimeMissionConditionData;
struct RuntimeMissionActionData;

struct RuntimeVehicleAttributes {
    bool has_can_drive = false;
    bool can_drive = true;
    float health = 2000.0f;
    float fuel = 100.0f;
    std::vector<RuntimeMapAction> on_got_in_driver;
    std::vector<RuntimeMapAction> on_get_out_driver;
    std::vector<RuntimeMapAction> on_got_in_passenger;
    std::vector<RuntimeMapAction> on_get_out_passenger;
    std::vector<RuntimeMapAction> on_cant_drive;
    std::vector<RuntimeMissionActionData> mission_on_got_in_driver;
    std::vector<RuntimeMissionActionData> mission_on_get_out_driver;
};

struct RuntimeInventoryAttributes {
    bool hidden = false;
    bool hidden_but_usable = false;
    bool mission_critical = false;
    bool locked = false;
    bool has_count = false;
    int32_t count = 0;
    bool has_capacity = false;
    int32_t capacity = 0;
    std::string item_name;
    std::string item_info;

    // SpecialInvObject overrides
    std::string texture_file;
    int32_t tex_coords_x = -1;
    int32_t tex_coords_y = -1;
    int32_t tex_size_x = -1;
    int32_t tex_size_y = -1;
    int32_t cell_x = -1;
    int32_t cell_y = -1;
    std::string special_object_name;
};

struct RuntimeNpcAttributes {
    bool has_health = false;
    float health = 100.0f;
    bool has_conflict_side = false;
    int32_t conflict_side = 3; // 1=ProPlayer, 2=Neutral, 3=CounterPlayer
    bool has_sight_range = false;
    float sight_range = 5500.0f;
    bool has_sight_angle = false;
    float sight_angle_deg = 140.0f;
    std::string ai_weapon;
    uint32_t waypoint_id = 0;
    std::vector<RuntimeMapAction> on_die;
    std::vector<RuntimeMissionActionData> mission_on_die;
    std::vector<RuntimeMissionActionData> mission_on_single_member_die;
};

struct RuntimeSoundEmitterAttributes {
    std::string sound_name;
    bool has_min_distance = false;
    float min_distance = 1000.0f;
    bool has_max_distance = false;
    float max_distance = 3000.0f;
};

struct RuntimeMovieObjectAttributes {
    std::string movie_name;     // e.g. "Film01" on Movie objects
    std::string music_name;     // e.g. "&MB13a-B00&" on Music objects
    std::string anim_script;    // e.g. "Logan.scr" / "Pointer.scr"
    float movie_fade_in = 0.5f;
    float movie_fade_out = 0.5f;
    float world_fade_in = 0.5f;
    float world_fade_out = 0.0f;
    bool no_subtitles = false;
    bool freeze_game = false;
    int32_t movie_index = -1;
};

// Mission condition tree parsed from 0x03E9 (RE-023)
struct RuntimeMissionConditionData {
    std::string class_name;
    bool negate = false;
    std::string expression;
    uint32_t target_id = 0;
    uint32_t target2_id = 0;
    std::vector<uint32_t> target_ids;
    std::vector<std::string> item_classes;
    int32_t enum_param = 0;
    float float_param = 0.0f;
    bool restart_timer = false;
    std::shared_ptr<RuntimeMissionConditionData> sub1;
    std::shared_ptr<RuntimeMissionConditionData> sub2;
    std::shared_ptr<RuntimeMissionConditionData> and_next;
};

// Sub-item for act_ChangeParams::aParams and act_InstantActions::aInstantActions (QA-009)
struct RuntimeParamChangeData {
    std::string class_name; // ParamDamageThreshold, ParamUsePathFinder, InstantActionVehicleForMovie, ...
    uint32_t target_id = 0;
    float float_val = 0.0f;
    bool bool_val = false;
    bool bool_val2 = false;
};

// Mission action parsed from 0x03E9 (RE-023 / QA-009)
struct RuntimeMissionActionData {
    std::string class_name;
    float delay = 0.0f;
    bool delay_waits = false;
    std::shared_ptr<RuntimeMissionConditionData> condition;
    uint32_t target_id = 0;
    uint32_t destination_id = 0; // cDestinationObject for act_Appear, cNewWaypoint for act_ChangeWaypoint
    std::vector<uint32_t> target_ids;
    int32_t enum_type = 0;
    bool bool_param1 = false;
    bool bool_param2 = false;
    std::string text_param;
    std::vector<RuntimeParamChangeData> param_changes;
};

// Waypoint node parsed from 0x03E9 (QA-009)
struct RuntimeWaypointAttributes {
    uint32_t next_waypoint_id = 0;
    std::shared_ptr<RuntimeMissionConditionData> enter_condition;
    std::string motion_class; // mt_Move, mt_Lead, mt_Use, mt_UseLift, mt_GetIn, mt_GetOut, mt_Appear, mt_Destroy
    int32_t motion_speed_enum = 0;
    float motion_radius = 0.0f;
    float motion_max_dist = 1500.0f;
    uint32_t motion_target_id = 0;
    bool motion_can_shoot = true;
    bool motion_appear = true;
    bool has_guard_behavior = false;
    float guard_time = 0.0f;
    uint32_t look_at_target_id = 0;
    std::string anim_name;
    bool has_go_by_lift = false;
    uint32_t lift_floor_button_id = 0;
    std::vector<RuntimeMissionActionData> actions;
};

struct RuntimeDialogLineData {
    std::string text_id;
    uint32_t character_id = 0;
};

struct RuntimeMissionObjectAttributes {
    bool is_non_spatial = false;

    // Objective / SubObjective
    int32_t objective_order_number = 0;
    uint32_t parent_object_id = 0;
    uint32_t location_object_id = 0;
    std::string text_id;
    bool enable_on_start = true;

    // Location
    std::string tip_id;
    int32_t picture_enum = 0;
    uint32_t tracked_object_id = 0;
    bool track_dynamic = false;

    // Sensor (sensor_Track / sensor_TrackCylinder)
    float check_interval = 0.1f;
    bool has_enabled = false;
    bool enabled = true;
    int32_t side = 1;
    uint32_t sensor_object_id = 0;
    uint32_t sensor_group_id = 0;
    int32_t on_enter_times = -1;
    int32_t on_leave_times = -1;
    float min_height = -1.0f;
    float max_height = -1.0f;
    std::vector<RuntimeMissionActionData> on_enter;
    std::vector<RuntimeMissionActionData> on_leave;

    // Trigger / TriggerCyclic
    int32_t times = 1;
    int32_t cyclic_times = -1;
    float min_cycle_time = 0.0f;
    float max_cycle_time = 0.0f;
    std::shared_ptr<RuntimeMissionConditionData> condition;
    std::shared_ptr<RuntimeMissionConditionData> end_condition;
    std::vector<RuntimeMissionActionData> actions;
    std::vector<RuntimeMissionActionData> end_actions;

    // ActionChain
    std::vector<RuntimeMissionActionData> chain;

    // Movie pre/post actions & AIGroup members (QA-008)
    std::vector<RuntimeMissionActionData> pre_actions;
    std::vector<RuntimeMissionActionData> post_actions;
    std::vector<uint32_t> group_members;

    // Dialog
    float wave_pause = 0.5f;
    bool queuing = true;
    std::vector<RuntimeDialogLineData> dialog_lines;
};

struct RuntimeLevelRootAttributes {
    std::string in_game_map;
    int32_t map_margin = 0;
    float vis_range_objects = 0.0f;
    float default_clip_far = 0.0f;
    uint32_t chest_object_id = 0;
    std::vector<uint32_t> objects_in_chest;
    uint32_t start_action_id = 0;
    std::vector<RuntimeMissionActionData> start_actions;
    uint32_t after_tutorial_action_id = 0;
    std::vector<RuntimeMissionActionData> after_tutorial_actions;
};

struct RuntimeMapObject {
    std::string class_name;
    std::string instance_name;
    std::string mesh_name;
    std::string skin_name;      // Sub-chunk 0x005F (CMeshObject skin variant)
    uint32_t base_type = 0;
    uint32_t object_id = 0;
    // SRC: Original/ChromeEngine2.dll:0x10080049 (CMeshObject::LoadChunk 0x0E -> +0x66C traceCollType),
    //      ChromeEngine2.c:63347 (FUN_10080a70 SaveChunk 0x0E)
    bool has_mesh_object_mode = false;
    uint32_t mesh_object_mode = 0; // Sub-chunk 0x000E (ECollTraceFlags 1..6)
    bool has_control_flags = false;
    uint32_t control_flags = 0;    // Sub-chunk 0x000D (DiskControlObjectFlags::flags)
    int32_t control_physics_type = 0; // Sub-chunk 0x000D (+0x04 physicsType, FUN_10059ad0:56146-56160)
    float control_mass = 100.0f;      // Sub-chunk 0x000D (+0x08 mass, FUN_10059ad0:56146-56160)
    uint32_t control_coll_flags = 0;  // Sub-chunk 0x000D (+0x0C collFlags, FUN_10059ad0:56146-56160)
    bool disappear_on_start = false; // Attribute bDisappearOnStart in 0x03E9
    bool enabled_on_start = true;    // Attribute bEnabledOnStart in 0x03E9 (Barrier default = true)
    bool block_all_by_default = false; // Attribute bBlockAllByDefault in 0x03E9 (Barrier default = false)
    bool has_world_matrix = false;
    // Sub-chunk 0x0004 raw matrix (parent-local for 0x0015 children); world_matrix is composed recursively as parent.world * local.
    // SRC: ChromeEngine2.c:56113 (FUN_10059ad0 -> FUN_100590d0:55519 loads 0x0004 into +0x94), 18388 (FUN_1000ea50 AttachChild(child, 0))
    bool has_parent_in_map = false;
    float local_matrix[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };
    float world_matrix[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };
    bool has_extents = false;
    float extents[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    RuntimeInteractiveAttributes interactive;
    RuntimeVehicleAttributes vehicle;
    RuntimeInventoryAttributes inventory;
    RuntimeNpcAttributes npc;
    RuntimeSoundEmitterAttributes sound_emitter;
    RuntimeMovieObjectAttributes movie;
    RuntimeMissionObjectAttributes mission;
    RuntimeWaypointAttributes waypoint;
    // Sub-chunk 0x0015 child object IDs (CControlObject::LoadChunk)
    // SRC: ChromeEngine2.c:56162-56210, 18375-18402 (FUN_1000ea50)
    std::vector<uint32_t> child_object_ids;
    // Sub-chunks 0x1644 / 0x1645 portal connections on CGroupObject (0x4003)
    // SRC: ChromeEngine2.c:58637-58730 (FUN_10078830), docs/re/RE-033-vehicles-ragdoll-portals-pathmap.md §3.1
    struct PortalEntry {
        int32_t element_id = -1;       // -1 in 0x1644, element index in 0x1645
        std::string name;              // e.g. "Portal01"
        int32_t dst_group_unique_id = -1; // -1 = outer world sector
    };
    std::vector<PortalEntry> portals;
    // Sub-chunk 0x0061 light parameters on CLightObject (0x4002)
    // SRC: ChromeEngine2.c:59356-59370, 284643-284656
    struct LightAttributes {
        bool has_light_chunk = false;
        float color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        int32_t light_type = 1; // ELightType::Omni default (ChromeEngine2.c:284656)
        bool enabled = true;
        std::string spot_map;
        float min_distance = 0.0f;
        float max_distance = 1.0f;
        float attenuation_at_max = 0.1f;
    };
    LightAttributes light;
    // Raw 0x03E9 attribute chunk payload for generic JVM field deserialization (FUN_100a15b0)
    // SRC: ChromeEngine2.c:79570-80333 (FUN_100a15b0)
    std::vector<uint8_t> raw_03e9_payload;
};

struct RuntimeTreeType {
    std::string path;
    uint32_t kind = 0; // 0 = 3D mesh (.3DA), 2 = grass sprite (.png)
    float param_84 = 1.0f;
};

struct RuntimeTreeInstance {
    float world_matrix[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };
    uint32_t tree_type_index = 0;
    float param_60 = 0.0f;
    float param_64 = 1.0f;
    uint32_t flags = 0;
};

struct RuntimeGrassMapType {
    std::string path;
    float vis_range_factor = 0.15f; // Multiplied by vis_multiplier (ChromeEngine2.c:41264)
};

struct RuntimeGrassMapCell {
    float aabb_min[3] = {0.0f, 0.0f, 0.0f};
    float aabb_max[3] = {0.0f, 0.0f, 0.0f};
    uint32_t first_instance = 0;
    uint32_t instance_count = 0;
};

struct RuntimeGrassMapInstance {
    float pos[3] = {0.0f, 0.0f, 0.0f};
    float width = 30.0f;
    float height = 50.0f;
    float brightness = 1.0f; // b7 / 255.0f (ChromeEngine2.c:41600-41601)
    uint8_t type_index = 0;
};

// Parsed CGrass quadtree data from root chunk 0x0011 -> sub-chunk 0x0060
// SRC: ChromeEngine2.c:18721, 40873-40965, 41217-41264, 41449-41605, 42783-42795, 43069-43095
struct RuntimeGrassMapData {
    bool loaded = false;
    float min_x = 0.0f;
    float min_z = 0.0f;
    float world_size = 0.0f;
    float cell_size = 2000.0f;
    float vis_multiplier = 50000.0f;
    std::vector<RuntimeGrassMapType> types;
    std::vector<RuntimeGrassMapCell> cells;
    std::vector<RuntimeGrassMapInstance> instances;
};

// Parsed CWater data from root chunk 0x0019 -> sub-chunks 0x0046 & 0x0068
// SRC: ChromeEngine2.c:18725-18729 (ChunkSaveStart 0x19), 37690-37758 (FUN_10037390 CWater ctor)
struct RuntimeLevelWater {
    bool present = false;
    bool enabled = false;
    float pos[3] = {0.0f, 1.0f, 0.0f};
    float size[3] = {10000.0f, 0.0f, 10000.0f};
    float wave_params[5] = {6.0f, 10.0f, 10.0f, 4.0f, 0.003f};
    std::string material_path;
    bool has_underwater_params = false;
    float fov_wave_speed_lr = 3.0f;
    float fov_wave_speed_tb = 3.3f;
    float fov_wave_amplitude = 0.01f;
    bool underwater_fog_enabled = true;
    float underwater_fog_color[3] = {0.234375f, 0.32421875f, 0.33984375f};
    float underwater_fog_near = 0.0f;
    float underwater_fog_far = 100.0f;
    bool underwater_sky_visible = false;
    float underwater_color[4] = {0.234375f, 0.32421875f, 0.33984375f, 1.0f};
};

struct RuntimeLevelMap {
    std::string level_name;
    std::string instance_name;
    std::string pfm_path;
    uint32_t base_type = 0;
    RuntimeTerrainDescriptor terrain;
    RuntimeLevelFog fog;
    RuntimeLevelSky sky;
    RuntimeLevelWater water;                           // Chunk 0x0019 (CWater — ChromeEngine2.c:18725-18729)
    std::vector<RuntimeMapObject> objects;
    std::vector<RuntimeMapObject> non_spatial_objects; // Chunk 0x03EC (Objective, Trigger, ActionChain, Dialog, Movie, Music — RE-023)
    RuntimeLevelRootAttributes root_attributes;        // Root chunk 0x03E9 (cStartAction, sInGameMap, etc. — RE-023)
    // Raw root 0x03E9 attribute chunk payload for Module JVM field deserialization (FUN_100a15b0)
    // SRC: ChromeEngine2.c:79570-80333 (FUN_100a15b0)
    std::vector<uint8_t> raw_root_03e9_payload;
    std::vector<RuntimeTreeType> tree_types;
    std::vector<RuntimeTreeInstance> trees;
    // CTrees visibility range from 0x0008 -> 0x000F / 0x004F (defaults match FUN_10044490)
    // SRC: ChromeEngine2.c:45177-45180 (FUN_10044490), 49419-49425 (0x000F), 49456-49464 (0x004F)
    bool has_trees_visibility = false;
    float trees_vis_near = 15000.0f;
    float trees_vis_far = 22000.0f;
    float trees_lod_scale = 0.3f;
    RuntimeGrassMapData grass;                         // Chunk 0x0011 (CGrass — ChromeEngine2.c:18721)
    std::vector<RuntimeMovie> movies; // Chunk 0x0020 (CMovieManager — RE-017)
    // Movie-owned virtual objects from chunk 0x167A inside 0x0020 (CMovieManager+0x370)
    // SRC: ChromeEngine2.c:227189-227193 (FUN_101bd940), 225546-225595 (FUN_101ba390 CMovieTrackObject::FindObject)
    std::vector<RuntimeMapObject> movie_objects;
    size_t skipped_chunks_count = 0;
    bool has_vegetation_chunk = false;
    bool has_terrain_cache_chunk = false;
    bool has_editor_selection_groups = false;          // Chunk 0x03EA (CHROME_STUB)
};

bool LoadLevelMapMemory(const uint8_t* data, size_t size, RuntimeLevelMap& outMap, std::string& outError);
bool LoadLevelMapFile(const std::filesystem::path& path, RuntimeLevelMap& outMap, std::string& outError);

const RuntimeMapObject* FindMapObjectByName(const RuntimeLevelMap& map, const std::string& instanceName);
const RuntimeMapObject* FindMapObjectById(const RuntimeLevelMap& map, uint32_t objectId);

// Filters out ChromEd helper meshes (Data\Interface\*, SoundEmitter*, Barrier, Flare) from rendering
bool IsEditorOnlyObject(const RuntimeMapObject& obj);

} // namespace chrome::level
