#include "level/level_map_loader.h"

#include "core/diagnostics.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <unordered_map>

namespace chrome::level {

namespace {

class SliceReader {
public:
    SliceReader(const uint8_t* data, size_t start, size_t end)
        : data_(data), pos_(start), end_(end) {}

    size_t Position() const { return pos_; }
    size_t Remaining() const { return end_ - pos_; }
    bool AtEnd() const { return pos_ >= end_; }

    template <typename T>
    bool Read(T& outVal) {
        if (Remaining() < sizeof(T)) return false;
        std::memcpy(&outVal, data_ + pos_, sizeof(T));
        pos_ += sizeof(T);
        return true;
    }

    bool ReadBytes(void* dst, size_t count) {
        if (Remaining() < count) return false;
        if (count > 0) {
            std::memcpy(dst, data_ + pos_, count);
            pos_ += count;
        }
        return true;
    }

    bool Skip(size_t count) {
        if (Remaining() < count) return false;
        pos_ += count;
        return true;
    }

    // freadstringstl (0x1001dee0): null-terminated ASCII string
    bool ReadCStr(std::string& outStr) {
        const size_t start = pos_;
        while (pos_ < end_ && data_[pos_] != 0) {
            ++pos_;
        }
        if (pos_ >= end_) return false;
        outStr.assign(reinterpret_cast<const char*>(data_ + start), pos_ - start);
        ++pos_; // consume '\0'
        return true;
    }

    // freadstringstl2 (0x1001dff0): uint16_t length + ASCII bytes (no '\0')
    bool ReadStl2(std::string& outStr) {
        uint16_t len = 0;
        if (!Read(len)) return false;
        if (Remaining() < len) return false;
        outStr.assign(reinterpret_cast<const char*>(data_ + pos_), len);
        pos_ += len;
        return true;
    }

    bool ReadChunkHeader(DiskMapChunkHeader& outHdr, size_t& outPayloadStart, size_t& outPayloadEnd) {
        if (!Read(outHdr)) return false;
        if (Remaining() < outHdr.size) return false;
        outPayloadStart = pos_;
        outPayloadEnd = pos_ + outHdr.size;
        pos_ = outPayloadEnd;
        return true;
    }

private:
    const uint8_t* data_;
    size_t pos_;
    size_t end_;
};

void ParseTerrainChunk(const uint8_t* data,
                       size_t start,
                       size_t end,
                       RuntimeTerrainDescriptor& outTerrain,
                       size_t& skippedChunks) {
    outTerrain.present = true;
    SliceReader reader(data, start, end);
    while (!reader.AtEnd()) {
        DiskMapChunkHeader hdr{};
        size_t payloadStart = 0;
        size_t payloadEnd = 0;
        if (!reader.ReadChunkHeader(hdr, payloadStart, payloadEnd)) {
            break;
        }

        SliceReader sub(data, payloadStart, payloadEnd);
        switch (hdr.id) {
        case 0x07D0: {
            sub.ReadCStr(outTerrain.height_path);
            sub.ReadCStr(outTerrain.detail_tex);
            sub.Read(outTerrain.size[0]);
            sub.Read(outTerrain.size[1]);
            sub.Read(outTerrain.size[2]);
            sub.Read(outTerrain.detail_tile);
            sub.Read(outTerrain.flags);
            sub.ReadCStr(outTerrain.color_tex);
            break;
        }
        case 0x07D1: {
            sub.ReadCStr(outTerrain.shadow_tex);
            break;
        }
        case 0x07D2: {
            sub.Read(outTerrain.horizon_flags);
            sub.ReadStl2(outTerrain.horizon_mat);
            break;
        }
        default:
            ++skippedChunks;
            break;
        }
    }
}

void ParseWaterChunk(const uint8_t* data,
                     size_t start,
                     size_t end,
                     RuntimeLevelWater& outWater,
                     size_t& skippedChunks) {
    // SRC: ChromeEngine2.c:18725-18729 (ChunkSaveStart(param_1, 0x19) -> CWater), 37690-37758 (FUN_10037390)
    outWater.present = true;
    SliceReader reader(data, start, end);
    while (!reader.AtEnd()) {
        DiskMapChunkHeader hdr{};
        size_t payloadStart = 0;
        size_t payloadEnd = 0;
        if (!reader.ReadChunkHeader(hdr, payloadStart, payloadEnd)) {
            break;
        }
        SliceReader sub(data, payloadStart, payloadEnd);
        switch (hdr.id) {
        case 0x003D:
        case 0x03ED:
            break;
        case 0x0046: {
            DiskWaterChunk0046Header wh{};
            if (sub.Read(wh)) {
                outWater.enabled = (wh.enabled != 0u);
                std::memcpy(outWater.pos, wh.pos, sizeof(outWater.pos));
                std::memcpy(outWater.size, wh.size, sizeof(outWater.size));
                std::memcpy(outWater.wave_params, wh.wave_params, sizeof(outWater.wave_params));
                sub.ReadStl2(outWater.material_path);
            }
            break;
        }
        case 0x0068: {
            DiskWaterChunk0068 uw{};
            if (sub.Read(uw)) {
                outWater.has_underwater_params = true;
                outWater.fov_wave_speed_lr = uw.fov_wave_speed_lr;
                outWater.fov_wave_speed_tb = uw.fov_wave_speed_tb;
                outWater.fov_wave_amplitude = uw.fov_wave_amplitude;
                outWater.underwater_fog_enabled = (uw.underwater_fog_enabled != 0u);
                std::memcpy(outWater.underwater_fog_color, uw.underwater_fog_color, sizeof(outWater.underwater_fog_color));
                outWater.underwater_fog_near = uw.underwater_fog_near;
                outWater.underwater_fog_far = uw.underwater_fog_far;
                outWater.underwater_sky_visible = (uw.underwater_sky_visible != 0u);
                std::memcpy(outWater.underwater_color, uw.underwater_color, sizeof(outWater.underwater_color));
            }
            break;
        }
        default:
            ++skippedChunks;
            break;
        }
    }
}

void ParseJavaAttributesV1(const uint8_t* data, size_t start, size_t end, RuntimeMapObject& obj) {
    SliceReader sub(data, start, end);
    while (!sub.AtEnd()) {
        uint8_t type = 0;
        if (!sub.Read(type) || type == 0xFF) break;

        std::string name;
        if (!sub.ReadCStr(name)) break;

        switch (type) {
        case 0:
        case 1:
            if (!sub.Skip(1)) return;
            break;
        case 2:
        case 3:
            if (!sub.Skip(4)) return;
            break;
        case 6: {
            std::string val;
            if (!sub.ReadCStr(val)) return;
            if (name == "MeshName") obj.mesh_name = val;
            break;
        }
        default:
            // TODO(RE): Verify 0x03E8 attribute types > 3
            return;
        }
    }
}

std::string ReadFixedCString(const char* buf, size_t maxLen) {
    size_t len = 0;
    while (len < maxLen && buf[len] != '\0') {
        ++len;
    }
    return std::string(buf, len);
}

std::string ToLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

void ParseSemicolonIdList(const std::string& raw, std::vector<uint32_t>& outIds) {
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t semi = raw.find(';', pos);
        const std::string token = (semi == std::string::npos) ? raw.substr(pos) : raw.substr(pos, semi - pos);
        if (!token.empty()) {
            char* endPtr = nullptr;
            const unsigned long val = std::strtoul(token.c_str(), &endPtr, 10);
            if (endPtr && endPtr != token.c_str() && val > 0 && val <= 0xFFFFFFFFul) {
                outIds.push_back(static_cast<uint32_t>(val));
            }
        }
        if (semi == std::string::npos) break;
        pos = semi + 1;
    }
}

struct AttrParseContext {
    RuntimeMapObject* topLevelObj = nullptr;
    RuntimeLevelRootAttributes* rootAttrs = nullptr;
    RuntimeMapAction* currentAction = nullptr;
    std::vector<RuntimeMapAction>* actionSink = nullptr;
    RuntimeMissionActionData* currentMissionAction = nullptr;
    std::vector<RuntimeMissionActionData>* missionActionSink = nullptr;
    RuntimeMissionConditionData* currentCondition = nullptr;
    std::shared_ptr<RuntimeMissionConditionData>* conditionSink = nullptr;
    RuntimeDialogLineData* currentDialogLine = nullptr;
    std::vector<RuntimeDialogLineData>* dialogLineSink = nullptr;
    std::vector<uint32_t>* idListSink = nullptr;
    std::vector<std::string>* stringListSink = nullptr;
    RuntimeParamChangeData* currentParamChange = nullptr;
    std::vector<RuntimeParamChangeData>* paramChangeSink = nullptr;
    RuntimeWaypointAttributes* currentWaypointMotion = nullptr;
    RuntimeWaypointAttributes* currentWaypointBehavior = nullptr;
};

bool ParseJavaAttributesV2List(SliceReader& sub, AttrParseContext ctx, int depth);

bool ParseJavaAttributeValueV2(SliceReader& sub,
                               uint8_t type,
                               const std::string& name,
                               AttrParseContext ctx,
                               int depth) {
    if (depth > 32) return false;
    switch (type) {
    case 0x00:
    case 0x01:
        return sub.Skip(1);
    case 0x02: // int32
    case 0x12: { // Enum (int32)
        int32_t ival = 0;
        if (!sub.Read(ival)) return false;
        if (ctx.currentMissionAction) {
            if (name == "cType" || name == "nType" || name == "cAction" || name == "nAction" ||
                name == "cEnableDisable" || name == "cAccomplish" || name == "cAppear" ||
                name == "cLockUnlock" || name == "cOpenClose" || name == "nValue") {
                ctx.currentMissionAction->enum_type = ival;
            } else if (ctx.currentMissionAction->enum_type == 0) {
                ctx.currentMissionAction->enum_type = ival;
            }
        } else if (ctx.currentCondition) {
            ctx.currentCondition->enum_param = ival;
        } else if (ctx.currentAction) {
            ctx.currentAction->mode = ival;
        } else if (ctx.currentWaypointMotion) {
            if (name == "cSpeed") ctx.currentWaypointMotion->motion_speed_enum = ival;
        } else if (ctx.rootAttrs) {
            if (name == "nMapMargin") ctx.rootAttrs->map_margin = ival;
        } else if (ctx.topLevelObj) {
            auto& ia = ctx.topLevelObj->interactive;
            auto& inv = ctx.topLevelObj->inventory;
            auto& npc = ctx.topLevelObj->npc;
            auto& mis = ctx.topLevelObj->mission;
            if (name == "nStartupScreenIdx") ia.startup_screen_idx = ival;
            else if (name == "nDefaultStateTexture") ia.default_state_texture = ival;
            else if (name == "m_iAlarmID") ia.alarm_id = ival;
            else if (name == "nOpenStartFrame") ia.open_start_frame = ival;
            else if (name == "nOpenEndFrame") ia.open_end_frame = ival;
            else if (name == "nCount") { inv.has_count = true; inv.count = ival; }
            else if (name == "nCapacity") { inv.has_capacity = true; inv.capacity = ival; }
            else if (name == "nTextureCoordsX") inv.tex_coords_x = ival;
            else if (name == "nTextureCoordsY") inv.tex_coords_y = ival;
            else if (name == "nTextureSizeX") inv.tex_size_x = ival;
            else if (name == "nTextureSizeY") inv.tex_size_y = ival;
            else if (name == "nCellX") inv.cell_x = ival;
            else if (name == "nCellY") inv.cell_y = ival;
            else if (name == "cConflictSide" || name == "nConflictSide" || name == "iConflictSide") {
                npc.has_conflict_side = true;
                npc.conflict_side = ival;
            }
            else if (name == "iObjectiveOrderNumber") mis.objective_order_number = ival;
            else if (name == "cPicture") mis.picture_enum = ival;
            else if (name == "cSide") mis.side = ival;
            else if (name == "nOnEnterTimes") mis.on_enter_times = ival;
            else if (name == "nOnLeaveTimes") mis.on_leave_times = ival;
            else if (name == "nTimes") mis.times = ival;
            else if (name == "nCyclicTimes") mis.cyclic_times = ival;
            else if (name == "nMovieIndex") ctx.topLevelObj->movie.movie_index = ival;
        }
        return true;
    }
    case 0x03: { // float
        float fval = 0.0f;
        if (!sub.Read(fval)) return false;
        if (ctx.currentParamChange) {
            ctx.currentParamChange->float_val = fval;
        } else if (ctx.currentMissionAction) {
            if (name == "fDelay" || name == "fTime" || name == "fWaitTime") {
                ctx.currentMissionAction->delay = fval;
            }
        } else if (ctx.currentCondition) {
            ctx.currentCondition->float_param = fval;
        } else if (ctx.currentWaypointMotion) {
            if (name == "fRadius") ctx.currentWaypointMotion->motion_radius = fval;
            else if (name == "fMaxDistance") ctx.currentWaypointMotion->motion_max_dist = fval;
        } else if (ctx.currentWaypointBehavior) {
            if (name == "fTime") ctx.currentWaypointBehavior->guard_time = fval;
        } else if (ctx.rootAttrs) {
            if (name == "fVisRangeObjects") ctx.rootAttrs->vis_range_objects = fval;
            else if (name == "fDefaultClipFar") ctx.rootAttrs->default_clip_far = fval;
        } else if (ctx.topLevelObj && !ctx.currentAction) {
            auto& ia = ctx.topLevelObj->interactive;
            auto& va = ctx.topLevelObj->vehicle;
            auto& npc = ctx.topLevelObj->npc;
            auto& mis = ctx.topLevelObj->mission;
            if (name == "fDoorReactionDistance") ia.door_reaction_distance = fval;
            else if (name == "fMoveSpeed") ia.move_speed = fval;
            else if (name == "fMovingDistance") ia.moving_distance = fval;
            else if (name == "fBlinkTime") ia.blink_time = fval;
            else if (name == "fHealth") { va.health = fval; npc.has_health = true; npc.health = fval; }
            else if (name == "fFuel") va.fuel = fval;
            else if (name == "fSightRange") { npc.has_sight_range = true; npc.sight_range = fval; }
            else if (name == "fSightAngle") { npc.has_sight_angle = true; npc.sight_angle_deg = fval; }
            else if (name == "fMinDistance") {
                ctx.topLevelObj->sound_emitter.has_min_distance = true;
                ctx.topLevelObj->sound_emitter.min_distance = fval;
            } else if (name == "fMaxDistance") {
                ctx.topLevelObj->sound_emitter.has_max_distance = true;
                ctx.topLevelObj->sound_emitter.max_distance = fval;
            } else if (name == "fMovieFadeIn") {
                ctx.topLevelObj->movie.movie_fade_in = fval;
            } else if (name == "fMovieFadeOut") {
                ctx.topLevelObj->movie.movie_fade_out = fval;
            } else if (name == "fWorldFadeIn") {
                ctx.topLevelObj->movie.world_fade_in = fval;
            } else if (name == "fWorldFadeOut") {
                ctx.topLevelObj->movie.world_fade_out = fval;
            } else if (name == "fCheckInterval") {
                mis.check_interval = fval;
            } else if (name == "fMinHeight") {
                mis.min_height = fval;
            } else if (name == "fMaxHeight") {
                mis.max_height = fval;
            } else if (name == "fMinCycleTime") {
                mis.min_cycle_time = fval;
            } else if (name == "fMaxCycleTime") {
                mis.max_cycle_time = fval;
            } else if (name == "fWavePause") {
                mis.wave_pause = fval;
            }
        }
        return true;
    }
    case 0x0C: { // ObjectRef (object_id)
        uint32_t refId = 0;
        if (!sub.Read(refId)) return false;
        if (ctx.idListSink && refId != 0) {
            ctx.idListSink->push_back(refId);
        } else if (ctx.currentParamChange && refId != 0) {
            if (name == "cTarget" || ctx.currentParamChange->target_id == 0) {
                ctx.currentParamChange->target_id = refId;
            }
        } else if (ctx.currentDialogLine) {
            if (name == "cCharacter") ctx.currentDialogLine->character_id = refId;
        } else if (ctx.currentMissionAction && refId != 0) {
            if (name == "cDestinationObject" || name == "cNewWaypoint") {
                ctx.currentMissionAction->destination_id = refId;
            } else {
                if (ctx.currentMissionAction->target_id == 0) {
                    ctx.currentMissionAction->target_id = refId;
                }
                ctx.currentMissionAction->target_ids.push_back(refId);
            }
        } else if (ctx.currentCondition && refId != 0) {
            if (name == "cObject2" || name == "cFloor") {
                ctx.currentCondition->target2_id = refId;
            } else if (ctx.currentCondition->target_id == 0) {
                ctx.currentCondition->target_id = refId;
            }
            ctx.currentCondition->target_ids.push_back(refId);
        } else if (ctx.currentWaypointMotion && refId != 0) {
            if (name == "cObject" || name == "cButton" || name == "cObjectToGetIn") {
                ctx.currentWaypointMotion->motion_target_id = refId;
            }
        } else if (ctx.currentWaypointBehavior && refId != 0) {
            if (name == "cTarget") ctx.currentWaypointBehavior->look_at_target_id = refId;
            else if (name == "cFloorButton") ctx.currentWaypointBehavior->lift_floor_button_id = refId;
        } else if (ctx.currentAction && refId != 0) {
            if (ctx.currentAction->target_object_id == 0) {
                ctx.currentAction->target_object_id = refId;
            }
            ctx.currentAction->target_ids.push_back(refId);
        } else if (ctx.rootAttrs && refId != 0) {
            if (name == "cChest") ctx.rootAttrs->chest_object_id = refId;
            else if (name == "cStartAction") ctx.rootAttrs->start_action_id = refId;
            else if (name == "cAfterTutorialAction") ctx.rootAttrs->after_tutorial_action_id = refId;
        } else if (ctx.topLevelObj && refId != 0) {
            auto& ia = ctx.topLevelObj->interactive;
            auto& mis = ctx.topLevelObj->mission;
            if (name == "cControlledDoors") ia.controlled_doors_id = refId;
            else if (name == "cDoors") ia.floor_doors_id = refId;
            else if (name == "cControlledLift") ia.controlled_lift_id = refId;
            else if (name == "cFloorRef") ia.floor_ref_id = refId;
            else if (name == "cTwinButtonForTeleport") ia.twin_button_id = refId;
            else if (name == "cAlarm") ia.alarm_ref_id = refId;
            else if (name == "cWaypoint" || name == "cStartWaypoint") ctx.topLevelObj->npc.waypoint_id = refId;
            else if (name == "cNext") ctx.topLevelObj->waypoint.next_waypoint_id = refId;
            else if (name == "cParent") mis.parent_object_id = refId;
            else if (name == "cLocation") mis.location_object_id = refId;
            else if (name == "cTrackedObject") mis.tracked_object_id = refId;
            else if (name == "cObject") mis.sensor_object_id = refId;
            else if (name == "cGroup") mis.sensor_group_id = refId;
        }
        return true;
    }
    case 0x04: // double / int64
        return sub.Skip(8);
    case 0x05: // int16
        return sub.Skip(2);
    case 0x06: { // String (including MeshName)
        std::string val;
        if (!sub.ReadStl2(val)) return false;
        if (ctx.stringListSink) {
            ctx.stringListSink->push_back(std::move(val));
        } else if (ctx.currentDialogLine) {
            if (name == "sTextID") ctx.currentDialogLine->text_id = std::move(val);
        } else if (ctx.currentMissionAction) {
            if (name == "sScript" || name == "sComment" || name == "sText" ||
                name == "cFileName" || name == "sSound" || name == "sWaveName" ||
                name == "sTextID" || name == "sMessage" || name == "sMethod" ||
                ctx.currentMissionAction->text_param.empty()) {
                ctx.currentMissionAction->text_param = std::move(val);
            }
        } else if (ctx.currentCondition) {
            if (name == "sExpression" || name == "sScript" || ctx.currentCondition->expression.empty()) {
                ctx.currentCondition->expression = std::move(val);
            }
        } else if (ctx.currentWaypointBehavior) {
            if (name == "sAnimName") ctx.currentWaypointBehavior->anim_name = std::move(val);
        } else if (ctx.rootAttrs) {
            if (name == "sInGameMap") ctx.rootAttrs->in_game_map = std::move(val);
        } else if (ctx.topLevelObj && !ctx.currentAction) {
            auto& ia = ctx.topLevelObj->interactive;
            auto& inv = ctx.topLevelObj->inventory;
            auto& mis = ctx.topLevelObj->mission;
            if (name == "MeshName") ctx.topLevelObj->mesh_name = std::move(val);
            else if (name == "ActiveElement") ia.active_element = std::move(val);
            else if (name == "sTip") ia.tip = std::move(val);
            else if (name == "sMaterialsList") ia.materials_list = std::move(val);
            else if (name == "sRequiredCardName") ia.required_card_name = std::move(val);
            else if (name == "m_sHUDHackTitle") ia.hud_hack_title = std::move(val);
            else if (name == "sName") inv.item_name = std::move(val);
            else if (name == "sInfo") inv.item_info = std::move(val);
            else if (name == "sTextureFile") inv.texture_file = std::move(val);
            else if (name == "sObjectName") inv.special_object_name = std::move(val);
            else if (name == "sAIWeapon") ctx.topLevelObj->npc.ai_weapon = std::move(val);
            else if (name == "sOpenSound") ia.open_sound = std::move(val);
            else if (name == "sCloseSound") ia.close_sound = std::move(val);
            else if (name == "sStartSound") ia.start_sound = std::move(val);
            else if (name == "sMovingSound") ia.moving_sound = std::move(val);
            else if (name == "sStopSound") ia.stop_sound = std::move(val);
            else if (name == "sSoundName" || name == "sWaveName" || name == "sSound") {
                ctx.topLevelObj->sound_emitter.sound_name = std::move(val);
            } else if (name == "sMovieName" || name == "m_sMovieName" || name == "MovieName") {
                ctx.topLevelObj->movie.movie_name = std::move(val);
            } else if (name == "sMusicName" || name == "m_sMusicName" || name == "MusicName" || name == "sMusic") {
                ctx.topLevelObj->movie.music_name = std::move(val);
            } else if (name == "sAnimationScript" || name == "sAnimScript") {
                ctx.topLevelObj->movie.anim_script = std::move(val);
            } else if (name == "sTextID") {
                mis.text_id = std::move(val);
            } else if (name == "sTipID") {
                mis.tip_id = std::move(val);
            }
        }
        return true;
    }
    case 0x08: // Vector float[3]
        return sub.Skip(12);
    case 0x09: { // boolean (32-bit)
        uint32_t bval = 0;
        if (!sub.Read(bval)) return false;
        const bool b = (bval != 0);
        if (ctx.currentParamChange) {
            if (name == "bPlayEngineStartStopSound") ctx.currentParamChange->bool_val2 = b;
            else ctx.currentParamChange->bool_val = b;
        } else if (ctx.currentMissionAction) {
            if (name == "bDelayWaits") ctx.currentMissionAction->delay_waits = b;
            else if (name == "bSuccess") ctx.currentMissionAction->bool_param1 = b;
            else if (name == "bToBeContinue") ctx.currentMissionAction->bool_param2 = b;
            else ctx.currentMissionAction->bool_param1 = b;
        } else if (ctx.currentCondition) {
            if (name == "bNegate") ctx.currentCondition->negate = b;
            else if (name == "bRestartAfterTimePassed") ctx.currentCondition->restart_timer = b;
        } else if (ctx.currentWaypointMotion) {
            if (name == "bCanShoot") ctx.currentWaypointMotion->motion_can_shoot = b;
            else if (name == "bAppear") ctx.currentWaypointMotion->motion_appear = b;
        } else if (ctx.currentAction) {
            ctx.currentAction->has_bool_param = true;
            ctx.currentAction->bool_param = b;
        } else if (ctx.topLevelObj) {
            auto& ia = ctx.topLevelObj->interactive;
            auto& inv = ctx.topLevelObj->inventory;
            auto& mis = ctx.topLevelObj->mission;
            if (name == "bDisappearOnStart") ctx.topLevelObj->disappear_on_start = b;
            else if (name == "bEnabledOnStart") { ctx.topLevelObj->enabled_on_start = b; mis.enable_on_start = b; }
            else if (name == "bEnableOnStart") { mis.enable_on_start = b; }
            else if (name == "bBlockAllByDefault") ctx.topLevelObj->block_all_by_default = b;
            else if (name == "bActiveTrigger") { ia.has_active_trigger = true; ia.active_trigger = b; }
            else if (name == "bForceWholeObjectCollision") ia.force_whole_object_collision = b;
            else if (name == "bLock" || name == "bLocked" || name == "bIsLocked") {
                ia.has_lock = true;
                ia.lock = b;
                inv.locked = b;
            }
            else if (name == "bOpened") ia.opened = b;
            else if (name == "bMultipleUse") ia.multiple_use = b;
            else if (name == "bCloseIgnoresOpenAnim") ia.close_ignores_open_anim = b;
            else if (name == "bOpenAfterUnlock") ia.open_after_unlock = b;
            else if (name == "bLockedForPlayer") ia.locked_for_player = b;
            else if (name == "bHidden") inv.hidden = b;
            else if (name == "bHiddenButUsable") inv.hidden_but_usable = b;
            else if (name == "bMissionCritical") inv.mission_critical = b;
            else if (name == "m_bCanDrive") {
                ctx.topLevelObj->vehicle.has_can_drive = true;
                ctx.topLevelObj->vehicle.can_drive = b;
            } else if (name == "bNoSubtitles") {
                ctx.topLevelObj->movie.no_subtitles = b;
            } else if (name == "bFreezeGame") {
                ctx.topLevelObj->movie.freeze_game = b;
            } else if (name == "bTrackDynamic") {
                mis.track_dynamic = b;
            } else if (name == "bEnabled") {
                mis.has_enabled = true;
                mis.enabled = b;
            } else if (name == "bQueuing") {
                mis.queuing = b;
            }
        }
        return true;
    }
    case 0x0D: { // Sound/Script/FileRef
        std::string val;
        if (!sub.ReadStl2(val)) return false;
        if (ctx.currentMissionAction) {
            if (name == "cFileName" || name == "sSound" || name == "sWaveName" || ctx.currentMissionAction->text_param.empty()) {
                ctx.currentMissionAction->text_param = std::move(val);
            }
        } else if (ctx.rootAttrs) {
            if (name == "sInGameMap") ctx.rootAttrs->in_game_map = std::move(val);
        } else if (ctx.topLevelObj && !ctx.currentAction) {
            if (name == "sOpenSound") ctx.topLevelObj->interactive.open_sound = std::move(val);
            else if (name == "sCloseSound") ctx.topLevelObj->interactive.close_sound = std::move(val);
            else if (name == "sStartSound") ctx.topLevelObj->interactive.start_sound = std::move(val);
            else if (name == "sMovingSound") ctx.topLevelObj->interactive.moving_sound = std::move(val);
            else if (name == "sStopSound") ctx.topLevelObj->interactive.stop_sound = std::move(val);
            else if (name == "sSoundName" || name == "sWaveName" || name == "sSound") {
                ctx.topLevelObj->sound_emitter.sound_name = std::move(val);
            } else if (name == "sMovieName" || name == "m_sMovieName" || name == "MovieName") {
                ctx.topLevelObj->movie.movie_name = std::move(val);
            } else if (name == "sMusicName" || name == "m_sMusicName" || name == "MusicName" || name == "sMusic") {
                ctx.topLevelObj->movie.music_name = std::move(val);
            } else if (name == "sAnimationScript" || name == "sAnimScript") {
                ctx.topLevelObj->movie.anim_script = std::move(val);
            }
        }
        return true;
    }
    case 0x11: { // Object ID list ("41797;41795;")
        std::string val;
        if (!sub.ReadStl2(val)) return false;
        if (ctx.currentMissionAction) {
            ParseSemicolonIdList(val, ctx.currentMissionAction->target_ids);
            if (ctx.currentMissionAction->target_id == 0 && !ctx.currentMissionAction->target_ids.empty()) {
                ctx.currentMissionAction->target_id = ctx.currentMissionAction->target_ids.front();
            }
        } else if (ctx.currentCondition) {
            ParseSemicolonIdList(val, ctx.currentCondition->target_ids);
            if (ctx.currentCondition->target_id == 0 && !ctx.currentCondition->target_ids.empty()) {
                ctx.currentCondition->target_id = ctx.currentCondition->target_ids.front();
            }
        } else if (ctx.currentAction) {
            ParseSemicolonIdList(val, ctx.currentAction->target_ids);
            if (ctx.currentAction->target_object_id == 0 && !ctx.currentAction->target_ids.empty()) {
                ctx.currentAction->target_object_id = ctx.currentAction->target_ids.front();
            }
        } else if (ctx.rootAttrs) {
            if (name == "aObjectsInChest") ParseSemicolonIdList(val, ctx.rootAttrs->objects_in_chest);
        } else if (ctx.topLevelObj) {
            auto& ia = ctx.topLevelObj->interactive;
            if (name == "cIndicators") ParseSemicolonIdList(val, ia.indicator_ids);
            else if (name == "cFloors") ParseSemicolonIdList(val, ia.floor_ids);
            else if (name == "aMembers") ParseSemicolonIdList(val, ctx.topLevelObj->mission.group_members);
        }
        return true;
    }
    case 0x0E: // Class/ResourceRef
    case 0x13: // Text ref
    case 0x14: // Text ref
    case 0x15: { // Text ref
        std::string val;
        if (!sub.ReadStl2(val)) return false;
        if (ctx.stringListSink) {
            ctx.stringListSink->push_back(std::move(val));
        } else if (ctx.currentDialogLine) {
            if (name == "sTextID") ctx.currentDialogLine->text_id = std::move(val);
        } else if (ctx.currentMissionAction) {
            if (name == "sScript" || name == "sComment" || name == "sText" || name == "sTextID" ||
                name == "cFileName" || ctx.currentMissionAction->text_param.empty()) {
                ctx.currentMissionAction->text_param = std::move(val);
            }
        } else if (ctx.currentCondition) {
            if (name == "sExpression" || ctx.currentCondition->expression.empty()) {
                ctx.currentCondition->expression = std::move(val);
            }
        } else if (ctx.rootAttrs) {
            if (name == "sInGameMap") ctx.rootAttrs->in_game_map = std::move(val);
        } else if (ctx.topLevelObj && !ctx.currentAction) {
            if (name == "sMovieName" || name == "m_sMovieName" || name == "MovieName") {
                ctx.topLevelObj->movie.movie_name = std::move(val);
            } else if (name == "sMusicName" || name == "m_sMusicName" || name == "MusicName" || name == "sMusic") {
                ctx.topLevelObj->movie.music_name = std::move(val);
            } else if (name == "sAnimationScript" || name == "sAnimScript") {
                ctx.topLevelObj->movie.anim_script = std::move(val);
            } else if (name == "sTextID") {
                ctx.topLevelObj->mission.text_id = std::move(val);
            } else if (name == "sTipID") {
                ctx.topLevelObj->mission.tip_id = std::move(val);
            }
        }
        return true;
    }
    case 0x0F: { // Nested MetaObject (FUN_100a1380)
        std::string nestedClass;
        if (!sub.ReadStl2(nestedClass)) return false;
        if (!nestedClass.empty()) {
            const std::string lowerClass = ToLowerAscii(nestedClass);

            // Param / InstantAction inside act_ChangeParams::aParams or act_InstantActions::aInstantActions (QA-009)
            if (ctx.paramChangeSink) {
                RuntimeParamChangeData pc{};
                pc.class_name = nestedClass;
                AttrParseContext pcCtx{};
                pcCtx.currentParamChange = &pc;
                if (!ParseJavaAttributesV2List(sub, pcCtx, depth + 1)) return false;
                ctx.paramChangeSink->push_back(std::move(pc));
                return true;
            }

            // Waypoint.cMotion (mt_Move, mt_Lead, mt_Use, mt_UseLift, mt_GetIn, mt_Appear, ...)
            if (ctx.topLevelObj && name == "cMotion") {
                ctx.topLevelObj->waypoint.motion_class = nestedClass;
                AttrParseContext motCtx{};
                motCtx.currentWaypointMotion = &ctx.topLevelObj->waypoint;
                return ParseJavaAttributesV2List(sub, motCtx, depth + 1);
            }

            // Waypoint.aBehaviors element (bhv_Guard, bhv_InvokeActions, bhv_LookAt, bhv_PlayAnimation, bhv_GoByLift)
            if (ctx.currentWaypointBehavior) {
                if (lowerClass == "bhv_guard") {
                    ctx.currentWaypointBehavior->has_guard_behavior = true;
                } else if (lowerClass == "bhv_gobylift") {
                    ctx.currentWaypointBehavior->has_go_by_lift = true;
                }
                AttrParseContext behCtx{};
                behCtx.currentWaypointBehavior = ctx.currentWaypointBehavior;
                if (lowerClass == "bhv_invokeactions") {
                    behCtx.missionActionSink = &ctx.currentWaypointBehavior->actions;
                }
                return ParseJavaAttributesV2List(sub, behCtx, depth + 1);
            }

            // NewAIHuman.cAIWeapon nested Weapon object (QA-008)
            if (ctx.topLevelObj && name == "cAIWeapon") {
                ctx.topLevelObj->npc.ai_weapon = nestedClass;
                AttrParseContext skipCtx{};
                return ParseJavaAttributesV2List(sub, skipCtx, depth + 1);
            }

            // Condition target (on Trigger, Waypoint, Action, or nested cnd_AND/cnd_OR/and)
            std::shared_ptr<RuntimeMissionConditionData>* condOut = ctx.conditionSink;
            if (!condOut && ctx.topLevelObj) {
                if (name == "cCondition") condOut = &ctx.topLevelObj->mission.condition;
                else if (name == "cEndCondition") condOut = &ctx.topLevelObj->mission.end_condition;
                else if (name == "cEnterCondition") condOut = &ctx.topLevelObj->waypoint.enter_condition;
            }
            if (!condOut && ctx.currentMissionAction && name == "cCondition") {
                condOut = &ctx.currentMissionAction->condition;
            }
            if (!condOut && ctx.currentCondition) {
                if (name == "condition1") condOut = &ctx.currentCondition->sub1;
                else if (name == "condition2") condOut = &ctx.currentCondition->sub2;
                else if (name == "and") condOut = &ctx.currentCondition->and_next;
            }
            if (condOut) {
                auto cond = std::make_shared<RuntimeMissionConditionData>();
                cond->class_name = nestedClass;
                AttrParseContext condCtx{};
                condCtx.currentCondition = cond.get();
                if (!ParseJavaAttributesV2List(sub, condCtx, depth + 1)) return false;
                *condOut = std::move(cond);
                return true;
            }

            // DialogLine inside Dialog.aLines
            if (ctx.dialogLineSink && (lowerClass.find("dialogline") != std::string::npos || lowerClass.find("line") != std::string::npos)) {
                RuntimeDialogLineData line{};
                AttrParseContext lineCtx{};
                lineCtx.currentDialogLine = &line;
                if (!ParseJavaAttributesV2List(sub, lineCtx, depth + 1)) return false;
                ctx.dialogLineSink->push_back(std::move(line));
                return true;
            }

            // Mission Action (either via explicit sink, root cStartAction/cAfterTutorialAction, or cNext)
            std::vector<RuntimeMissionActionData>* misActSink = ctx.missionActionSink;
            if (!misActSink && ctx.rootAttrs) {
                if (name == "cStartAction") misActSink = &ctx.rootAttrs->start_actions;
                else if (name == "cAfterTutorialAction") misActSink = &ctx.rootAttrs->after_tutorial_actions;
            }
            if (!misActSink && ctx.topLevelObj) {
                if (name == "cOnEnter") misActSink = &ctx.topLevelObj->mission.on_enter;
                else if (name == "cOnLeave") misActSink = &ctx.topLevelObj->mission.on_leave;
            }
            if (misActSink && (lowerClass.rfind("act_", 0) == 0 || lowerClass.find("action") != std::string::npos)) {
                const size_t insertIdx = misActSink->size();
                misActSink->push_back(RuntimeMissionActionData{});
                (*misActSink)[insertIdx].class_name = nestedClass;
                // Parse into a local copy so reallocation from cNext cannot invalidate pointer
                RuntimeMissionActionData act{};
                act.class_name = nestedClass;
                std::vector<RuntimeMissionActionData> nextActions;
                AttrParseContext actCtx{};
                actCtx.currentMissionAction = &act;
                actCtx.missionActionSink = &nextActions;
                if (!ParseJavaAttributesV2List(sub, actCtx, depth + 1)) return false;
                if (act.target_id == 0 && !act.target_ids.empty()) {
                    act.target_id = act.target_ids.front();
                }
                (*misActSink)[insertIdx] = std::move(act);
                for (auto& na : nextActions) {
                    misActSink->push_back(std::move(na));
                }
                return true;
            }

            // Legacy interactive/vehicle/npc action sink
            if (ctx.actionSink && (lowerClass.rfind("act_", 0) == 0 || lowerClass.find("action") != std::string::npos)) {
                RuntimeMapAction act{};
                act.action_class = nestedClass;
                AttrParseContext actCtx{};
                actCtx.currentAction = &act;
                if (!ParseJavaAttributesV2List(sub, actCtx, depth + 1)) return false;
                if (act.target_object_id == 0 && !act.target_ids.empty()) {
                    act.target_object_id = act.target_ids.front();
                }
                ctx.actionSink->push_back(std::move(act));
                return true;
            }
            // For menu sub-objects (mnu_Submenu / mnu_Action), keep actionSink alive to collect aOnCommand
            AttrParseContext childCtx{};
            childCtx.actionSink = ctx.actionSink;
            childCtx.currentAction = ctx.currentAction;
            childCtx.missionActionSink = ctx.missionActionSink;
            return ParseJavaAttributesV2List(sub, childCtx, depth + 1);
        }
        return true;
    }
    case 0x10: { // MetaObjectRefList (array of actions/objects)
        int32_t count = 0;
        if (!sub.Read(count) || count < 0 || count > 65536) return false;

        AttrParseContext elemCtx{};
        if (ctx.currentMissionAction) {
            elemCtx.currentMissionAction = ctx.currentMissionAction;
            if (name == "aParams" || name == "aInstantActions") {
                elemCtx.paramChangeSink = &ctx.currentMissionAction->param_changes;
            } else {
                elemCtx.idListSink = &ctx.currentMissionAction->target_ids;
            }
        } else if (ctx.currentWaypointBehavior) {
            if (name == "aActions") {
                elemCtx.missionActionSink = &ctx.currentWaypointBehavior->actions;
            }
        } else if (ctx.currentCondition) {
            elemCtx.currentCondition = ctx.currentCondition;
            if (name == "aItemTypes" || name == "aItems") {
                elemCtx.stringListSink = &ctx.currentCondition->item_classes;
            } else {
                elemCtx.idListSink = &ctx.currentCondition->target_ids;
            }
        } else if (ctx.currentAction) {
            elemCtx.currentAction = ctx.currentAction;
            elemCtx.idListSink = &ctx.currentAction->target_ids;
        } else if (ctx.rootAttrs) {
            if (name == "cStartAction") elemCtx.missionActionSink = &ctx.rootAttrs->start_actions;
            else if (name == "cAfterTutorialAction") elemCtx.missionActionSink = &ctx.rootAttrs->after_tutorial_actions;
            else if (name == "aObjectsInChest") elemCtx.idListSink = &ctx.rootAttrs->objects_in_chest;
        } else if (ctx.topLevelObj) {
            auto& ia = ctx.topLevelObj->interactive;
            auto& va = ctx.topLevelObj->vehicle;
            auto& mis = ctx.topLevelObj->mission;
            if (name == "aOnExecute") elemCtx.actionSink = &ia.on_execute;
            else if (name == "aOnOpen") elemCtx.actionSink = &ia.on_open;
            else if (name == "aOnClose") elemCtx.actionSink = &ia.on_close;
            else if (name == "aMenuGuest" || name == "aMenuAdmin") elemCtx.actionSink = &ia.terminal_actions;
            else if (name == "cIndicators") elemCtx.idListSink = &ia.indicator_ids;
            else if (name == "aFloors") elemCtx.idListSink = &ia.floor_ids;
            else if (name == "aOnGotInDriver") elemCtx.missionActionSink = &va.mission_on_got_in_driver;
            else if (name == "aOnGetOutDriver") elemCtx.missionActionSink = &va.mission_on_get_out_driver;
            else if (name == "aOnGotInPassenger") elemCtx.actionSink = &va.on_got_in_passenger;
            else if (name == "aOnGetOutPassenger") elemCtx.actionSink = &va.on_get_out_passenger;
            else if (name == "aOnCantDrive") elemCtx.actionSink = &va.on_cant_drive;
            else if (name == "aOnDie") elemCtx.missionActionSink = &ctx.topLevelObj->npc.mission_on_die;
            else if (name == "aOnSingleMemberDie") elemCtx.missionActionSink = &ctx.topLevelObj->npc.mission_on_single_member_die;
            else if (name == "cOnEnter") elemCtx.missionActionSink = &mis.on_enter;
            else if (name == "cOnLeave") elemCtx.missionActionSink = &mis.on_leave;
            else if (name == "aActions" || name == "aCyclicActions") {
                if (ToLowerAscii(ctx.topLevelObj->class_name) == "waypoint") {
                    elemCtx.missionActionSink = &ctx.topLevelObj->waypoint.actions;
                } else {
                    elemCtx.missionActionSink = &mis.actions;
                }
            }
            else if (name == "aBehaviors" && ToLowerAscii(ctx.topLevelObj->class_name) == "waypoint") {
                elemCtx.currentWaypointBehavior = &ctx.topLevelObj->waypoint;
            }
            else if (name == "aEndActions") elemCtx.missionActionSink = &mis.end_actions;
            else if (name == "aChain") elemCtx.missionActionSink = &mis.chain;
            else if (name == "aPreActions") elemCtx.missionActionSink = &mis.pre_actions;
            else if (name == "aPostActions") elemCtx.missionActionSink = &mis.post_actions;
            else if (name == "aMembers") elemCtx.idListSink = &mis.group_members;
            else if (name == "aLines") elemCtx.dialogLineSink = &mis.dialog_lines;
        } else if (ctx.actionSink) {
            // Inside mnu_Submenu / mnu_Action -> aOnCommand / aElements
            elemCtx.actionSink = ctx.actionSink;
        }

        for (int32_t i = 0; i < count; ++i) {
            uint8_t elemType = 0;
            if (!sub.Read(elemType)) return false;
            std::string elemName;
            if (!sub.ReadStl2(elemName)) return false;
            uint8_t isNull = 0;
            if (!sub.Read(isNull)) return false;
            if (isNull == 0) {
                if (!ParseJavaAttributeValueV2(sub, elemType, elemName, elemCtx, depth + 1)) {
                    return false;
                }
            }
        }
        if (ctx.currentAction && ctx.currentAction->target_object_id == 0 && !ctx.currentAction->target_ids.empty()) {
            ctx.currentAction->target_object_id = ctx.currentAction->target_ids.front();
        }
        if (ctx.currentMissionAction && ctx.currentMissionAction->target_id == 0 && !ctx.currentMissionAction->target_ids.empty()) {
            ctx.currentMissionAction->target_id = ctx.currentMissionAction->target_ids.front();
        }
        return true;
    }
    default:
        return false;
    }
}

bool ParseJavaAttributesV2List(SliceReader& sub, AttrParseContext ctx, int depth) {
    if (depth > 32) return false;
    while (!sub.AtEnd()) {
        uint8_t type = 0;
        if (!sub.Read(type)) return false;
        if (type == 0xFF) return true;

        std::string name;
        if (!sub.ReadStl2(name)) return false;

        if (!ParseJavaAttributeValueV2(sub, type, name, ctx, depth)) {
            return false;
        }
    }
    return true;
}

void ParseJavaAttributesV2(const uint8_t* data, size_t start, size_t end, RuntimeMapObject& obj) {
    SliceReader sub(data, start, end);
    AttrParseContext ctx{};
    ctx.topLevelObj = &obj;
    ParseJavaAttributesV2List(sub, ctx, 0);
}

void ParseRootAttributesV2(const uint8_t* data, size_t start, size_t end, RuntimeLevelRootAttributes& outRoot) {
    SliceReader sub(data, start, end);
    AttrParseContext ctx{};
    ctx.rootAttrs = &outRoot;
    ParseJavaAttributesV2List(sub, ctx, 0);
}

void ParseVegetationChunk(const uint8_t* data,
                          size_t start,
                          size_t end,
                          RuntimeLevelMap& outMap) {
    SliceReader reader(data, start, end);
    while (!reader.AtEnd()) {
        DiskMapChunkHeader hdr{};
        size_t payloadStart = 0;
        size_t payloadEnd = 0;
        if (!reader.ReadChunkHeader(hdr, payloadStart, payloadEnd)) {
            break;
        }

        // SRC: ChromeEngine2.c:49419-49425 (CTrees::LoadChunk sub-chunk 0x000F: vis_far, param_20dc, lod_scale; vis_near = vis_far)
        if (hdr.id == 0x000F) {
            SliceReader sub(data, payloadStart, payloadEnd);
            DiskTreesVisibilityV1 vis{};
            if (sub.Read(vis)) {
                outMap.has_trees_visibility = true;
                outMap.trees_vis_far = vis.vis_far;
                outMap.trees_vis_near = vis.vis_far;
                outMap.trees_lod_scale = vis.lod_scale;
            }
            continue;
        }

        // SRC: ChromeEngine2.c:49456-49464 (CTrees::LoadChunk sub-chunk 0x004F: vis_far, param_20dc, lod_scale, vis_near)
        if (hdr.id == 0x004F) {
            SliceReader sub(data, payloadStart, payloadEnd);
            DiskTreesVisibilityV2 vis{};
            if (sub.Read(vis)) {
                outMap.has_trees_visibility = true;
                outMap.trees_vis_far = vis.vis_far;
                outMap.trees_vis_near = vis.vis_near;
                outMap.trees_lod_scale = vis.lod_scale;
            }
            continue;
        }

        if (hdr.id != 0x000C) {
            ++outMap.skipped_chunks_count;
            continue;
        }

        SliceReader sub(data, payloadStart, payloadEnd);
        DiskTreesGridHeader gridHdr{};
        if (!sub.Read(gridHdr)) {
            break;
        }
        if (gridHdr.grid_x <= 0 || gridHdr.grid_z <= 0 ||
            gridHdr.grid_x > 1024 || gridHdr.grid_z > 1024) {
            break;
        }

        const int64_t totalCells = static_cast<int64_t>(gridHdr.grid_x) * static_cast<int64_t>(gridHdr.grid_z);
        bool ok = true;
        for (int64_t cell = 0; cell < totalCells; ++cell) {
            int32_t count = 0;
            if (!sub.Read(count) || count < 0 || count > 100000) {
                ok = false;
                break;
            }
            for (int32_t i = 0; i < count; ++i) {
                DiskTreeInstance dinst{};
                if (!sub.Read(dinst)) {
                    ok = false;
                    break;
                }
                RuntimeTreeInstance rinst{};
                std::memcpy(rinst.world_matrix, dinst.world_matrix, sizeof(rinst.world_matrix));
                rinst.tree_type_index = dinst.tree_type_index;
                rinst.param_60 = dinst.param_60;
                rinst.param_64 = dinst.param_64;
                rinst.flags = dinst.flags;
                outMap.trees.push_back(rinst);
            }
            if (!ok) break;
        }
        if (!ok) {
            break;
        }

        int32_t typeCount = 0;
        if (!sub.Read(typeCount) || typeCount < 0 || typeCount > 4096) {
            break;
        }
        outMap.tree_types.reserve(outMap.tree_types.size() + static_cast<size_t>(typeCount));
        for (int32_t t = 0; t < typeCount; ++t) {
            DiskTreeType dtype{};
            if (!sub.Read(dtype)) {
                break;
            }
            RuntimeTreeType rtype{};
            size_t len = 0;
            while (len < sizeof(dtype.path) && dtype.path[len] != '\0') {
                ++len;
            }
            rtype.path.assign(dtype.path, len);
            rtype.kind = dtype.kind;
            rtype.param_84 = dtype.param_84;
            outMap.tree_types.push_back(std::move(rtype));
        }
    }
}

// Parse root chunk 0x0011 (CGrass serialized quadtree & quantized grass instances)
// SRC: ChromeEngine2.c:18721 (ChunkSaveStart 0x11), 40873-40965 (FUN_1003d210), 41025/41544 (256-entry size palette),
//      41217-41264 (type_count<=10, visRange=factor*visMult), 41449-41605, 42077-42081, 42783-42795, 43069-43095
void ParseGrassChunk(const uint8_t* data,
                     size_t start,
                     size_t end,
                     RuntimeGrassMapData& outGrass,
                     size_t& skippedChunks) {
    SliceReader reader(data, start, end);
    while (!reader.AtEnd()) {
        DiskMapChunkHeader hdr{};
        size_t payloadStart = 0;
        size_t payloadEnd = 0;
        if (!reader.ReadChunkHeader(hdr, payloadStart, payloadEnd)) {
            break;
        }
        if (hdr.id == 0x003D || hdr.id == 0x03ED || hdr.id == 0x001D) {
            continue;
        }
        if (hdr.id != 0x0060) {
            ++skippedChunks;
            continue;
        }

        SliceReader sub(data, payloadStart, payloadEnd);
        DiskGrassHeader ghdr{};
        if (!sub.Read(ghdr)) {
            break;
        }
        if (ghdr.cell_size <= 0.0f || ghdr.world_size <= 0.0f || ghdr.world_size > 1e7f) {
            break;
        }

        float sizePalette[256][2]{};
        if (!sub.ReadBytes(sizePalette, sizeof(sizePalette))) {
            break;
        }

        int32_t typeCount = 0;
        if (!sub.Read(typeCount) || typeCount < 0 || typeCount > 10) {
            break;
        }

        outGrass = RuntimeGrassMapData{};
        outGrass.min_x = ghdr.min_x;
        outGrass.min_z = ghdr.min_z;
        outGrass.world_size = ghdr.world_size;
        outGrass.cell_size = ghdr.cell_size;
        outGrass.vis_multiplier = (ghdr.vis_multiplier > 1.0f) ? ghdr.vis_multiplier : 50000.0f;
        outGrass.types.reserve(static_cast<size_t>(typeCount));

        bool typesOk = true;
        for (int32_t t = 0; t < typeCount; ++t) {
            float visFactor = 0.15f;
            if (!sub.Read(visFactor)) {
                typesOk = false;
                break;
            }
            std::string path;
            while (!sub.AtEnd()) {
                uint8_t ch = 0;
                if (!sub.Read(ch)) {
                    typesOk = false;
                    break;
                }
                if (ch == 0) {
                    break;
                }
                path.push_back(static_cast<char>(ch));
            }
            if (!typesOk) break;
            RuntimeGrassMapType gt{};
            gt.path = std::move(path);
            gt.vis_range_factor = visFactor;
            outGrass.types.push_back(std::move(gt));
        }
        if (!typesOk || outGrass.types.empty()) {
            break;
        }

        // Compute quadtree leaf grid dimension (FUN_1003d210, ChromeEngine2.c:40892-40898)
        int32_t gridDim = 1;
        while (static_cast<float>(gridDim) * ghdr.cell_size < ghdr.world_size && gridDim < 1024) {
            gridDim *= 2;
        }
        const int64_t leafCount = static_cast<int64_t>(gridDim) * static_cast<int64_t>(gridDim);
        constexpr float kInv65535 = 1.0f / 65535.0f; // SRC: ChromeEngine2.c:42077 (1.5259022e-05)

        outGrass.cells.reserve(static_cast<size_t>(leafCount));
        for (int64_t leaf = 0; leaf < leafCount; ++leaf) {
            DiskGrassLeafHeader lhdr{};
            if (!sub.Read(lhdr)) {
                break;
            }
            uint32_t totalInLeaf = 0;
            for (int t = 0; t < 10; ++t) {
                totalInLeaf += lhdr.type_counts[t];
            }
            if (totalInLeaf == 0u) {
                continue;
            }

            RuntimeGrassMapCell cell{};
            std::memcpy(cell.aabb_min, lhdr.aabb_min, sizeof(cell.aabb_min));
            std::memcpy(cell.aabb_max, lhdr.aabb_max, sizeof(cell.aabb_max));
            cell.first_instance = static_cast<uint32_t>(outGrass.instances.size());
            cell.instance_count = totalInLeaf;

            const float sx = (lhdr.aabb_max[0] - lhdr.aabb_min[0]) * kInv65535;
            const float sy = (lhdr.aabb_max[1] - lhdr.aabb_min[1]) * kInv65535;
            const float sz = (lhdr.aabb_max[2] - lhdr.aabb_min[2]) * kInv65535;

            outGrass.instances.reserve(outGrass.instances.size() + totalInLeaf);
            bool leafOk = true;
            for (int t = 0; t < 10 && leafOk; ++t) {
                const uint16_t cnt = lhdr.type_counts[t];
                for (uint16_t k = 0; k < cnt; ++k) {
                    DiskGrassInstance di{};
                    if (!sub.Read(di)) {
                        leafOk = false;
                        break;
                    }
                    RuntimeGrassMapInstance gi{};
                    gi.pos[0] = lhdr.aabb_min[0] + static_cast<float>(di.qx) * sx;
                    gi.pos[1] = lhdr.aabb_min[1] + static_cast<float>(di.qy) * sy;
                    gi.pos[2] = lhdr.aabb_min[2] + static_cast<float>(di.qz) * sz;
                    gi.width = sizePalette[di.size_index][0];
                    gi.height = sizePalette[di.size_index][1];
                    if (gi.width <= 1e-3f) gi.width = 30.0f;
                    if (gi.height <= 1e-3f) gi.height = 50.0f;
                    gi.brightness = static_cast<float>(di.brightness) * (1.0f / 255.0f);
                    gi.type_index = static_cast<uint8_t>(std::min<int>(t, static_cast<int>(outGrass.types.size()) - 1));
                    outGrass.instances.push_back(gi);
                }
            }
            if (!leafOk) {
                break;
            }
            outGrass.cells.push_back(cell);
        }
        outGrass.loaded = !outGrass.instances.empty();
    }
}

void ParseSkyChunk(const uint8_t* data,
                   size_t start,
                   size_t end,
                   RuntimeLevelSky& outSky,
                   size_t& skippedChunks) {
    SliceReader reader(data, start, end);
    while (!reader.AtEnd()) {
        DiskMapChunkHeader hdr{};
        size_t payloadStart = 0;
        size_t payloadEnd = 0;
        if (!reader.ReadChunkHeader(hdr, payloadStart, payloadEnd)) {
            break;
        }
        if (hdr.id == 0x000B && hdr.size == sizeof(DiskSkyData)) {
            SliceReader sub(data, payloadStart, payloadEnd);
            DiskSkyData diskSky{};
            if (sub.Read(diskSky)) {
                outSky.mesh_path = ReadFixedCString(diskSky.mesh_path, sizeof(diskSky.mesh_path));
                outSky.sun_params[0] = diskSky.sun_params[0];
                outSky.sun_params[1] = diskSky.sun_params[1];
                outSky.sun_params[2] = diskSky.sun_params[2];
                outSky.sun_texture = ReadFixedCString(diskSky.sun_texture, sizeof(diskSky.sun_texture));
                outSky.flare_texture = ReadFixedCString(diskSky.flare_texture, sizeof(diskSky.flare_texture));
                outSky.flare_count = diskSky.flare_count;
                outSky.valid = !outSky.mesh_path.empty();
            }
        } else {
            ++skippedChunks;
        }
    }
}

bool ParseObjectChunk(const uint8_t* data,
                      size_t start,
                      size_t end,
                      RuntimeMapObject& outObj,
                      size_t& skippedChunks) {
    SliceReader reader(data, start, end);
    while (!reader.AtEnd()) {
        DiskMapChunkHeader hdr{};
        size_t payloadStart = 0;
        size_t payloadEnd = 0;
        if (!reader.ReadChunkHeader(hdr, payloadStart, payloadEnd)) {
            return false;
        }

        SliceReader sub(data, payloadStart, payloadEnd);
        switch (hdr.id) {
        case 0x0006:
            sub.ReadCStr(outObj.class_name);
            break;
        case 0x0017:
            sub.ReadStl2(outObj.class_name);
            break;
        case 0x0005:
            sub.ReadCStr(outObj.instance_name);
            break;
        case 0x0016:
            sub.ReadStl2(outObj.instance_name);
            break;
        case 0x003D:
            sub.Read(outObj.base_type);
            break;
        case 0x0014:
            sub.Read(outObj.object_id);
            break;
        case 0x0004:
            if (hdr.size == sizeof(outObj.world_matrix)) {
                sub.ReadBytes(outObj.local_matrix, sizeof(outObj.local_matrix));
                std::memcpy(outObj.world_matrix, outObj.local_matrix, sizeof(outObj.world_matrix));
                outObj.has_world_matrix = true;
            }
            break;
        case 0x003A:
            // SRC: ChromeEngine2.c:58628-58632, 58752-58756 (DiskPortalBoundsChunk 0x18 B)
            if (hdr.size == sizeof(DiskPortalBoundsChunk)) {
                DiskPortalBoundsChunk bounds{};
                if (sub.Read(bounds)) {
                    outObj.extents[0] = bounds.minX;
                    outObj.extents[1] = bounds.minY;
                    outObj.extents[2] = bounds.minZ;
                    outObj.extents[3] = bounds.maxX;
                    outObj.extents[4] = bounds.maxY;
                    outObj.extents[5] = bounds.maxZ;
                    outObj.has_extents = true;
                }
            }
            break;
        case 0x1644: {
            // SRC: ChromeEngine2.c:58637-58680 (FUN_10078830: int32 count, { ReadStl2(name), int32 dstGroupUniqueId })
            int32_t count = 0;
            if (sub.Read(count) && count > 0) {
                outObj.portals.reserve(outObj.portals.size() + static_cast<size_t>(count));
                for (int32_t pi = 0; pi < count; ++pi) {
                    RuntimeMapObject::PortalEntry pe{};
                    pe.element_id = -1;
                    if (!sub.ReadStl2(pe.name) || !sub.Read(pe.dst_group_unique_id)) {
                        break;
                    }
                    outObj.portals.push_back(std::move(pe));
                }
            }
            break;
        }
        case 0x1645: {
            // SRC: ChromeEngine2.c:58685-58730 (FUN_10078830: int32 count, { int32 elementId, ReadStl2(name), int32 dstGroupUniqueId })
            int32_t count = 0;
            if (sub.Read(count) && count > 0) {
                outObj.portals.reserve(outObj.portals.size() + static_cast<size_t>(count));
                for (int32_t pi = 0; pi < count; ++pi) {
                    RuntimeMapObject::PortalEntry pe{};
                    if (!sub.Read(pe.element_id) || !sub.ReadStl2(pe.name) || !sub.Read(pe.dst_group_unique_id)) {
                        break;
                    }
                    outObj.portals.push_back(std::move(pe));
                }
            }
            break;
        }
        case 0x000D:
            if (hdr.size == sizeof(DiskControlObjectFlags)) {
                DiskControlObjectFlags cf{};
                if (sub.Read(cf)) {
                    outObj.has_control_flags = true;
                    // Post-load flag normalization from CControlObject::LoadChunk (ChromeEngine2.c:56149-56153)
                    uint32_t normFlags = ((cf.flags & 0xFFFDF97Fu) | 0x05040000u) ^ 0x00100000u;
                    if ((normFlags & 0x0800u) != 0u) {
                        normFlags |= 0x00800000u;
                    }
                    outObj.control_flags = normFlags;
                    // SRC: ChromeEngine2.c:56146-56160 (FUN_10059ad0: +0x1e8 physicsType, +0x1f0 mass, +0x200 collFlags)
                    outObj.control_physics_type = static_cast<int32_t>(cf.param_1e8);
                    outObj.control_mass = cf.param_1f0;
                    outObj.control_coll_flags = cf.param_200;
                }
            }
            break;
        case 0x000E:
            // SRC: Original/ChromeEngine2.dll:0x10080049 (CMeshObject::LoadChunk 0x0E -> +0x66C traceCollType),
            //      ChromeEngine2.c:63347 (FUN_10080a70 SaveChunk 0x0E)
            if (sub.Read(outObj.mesh_object_mode)) {
                outObj.has_mesh_object_mode = true;
            }
            break;
        case 0x0015: {
            // SRC: ChromeEngine2.c:56162-56210 (CControlObject::LoadChunk reads child object_id list at +0x2d4)
            const size_t count = hdr.size / sizeof(uint32_t);
            outObj.child_object_ids.reserve(outObj.child_object_ids.size() + count);
            for (size_t ci = 0; ci < count; ++ci) {
                uint32_t childId = 0;
                if (sub.Read(childId)) {
                    outObj.child_object_ids.push_back(childId);
                }
            }
            break;
        }
        case 0x005F:
            sub.ReadStl2(outObj.skin_name);
            break;
        case 0x0061: {
            // SRC: ChromeEngine2.c:59356-59370, 284643-284656 (CLightObject 0x0061: Header + Stl2 spotmap + Tail)
            DiskLightObjectChunkHeader lh{};
            if (sub.Read(lh)) {
                outObj.light.has_light_chunk = true;
                outObj.light.color[0] = lh.color[0];
                outObj.light.color[1] = lh.color[1];
                outObj.light.color[2] = lh.color[2];
                outObj.light.color[3] = lh.color[3];
                outObj.light.light_type = lh.light_type;
                outObj.light.enabled = (lh.enabled_flag != 0u);
                sub.ReadStl2(outObj.light.spot_map);
                DiskLightObjectChunkTail lt{};
                if (sub.Read(lt)) {
                    outObj.light.min_distance = lt.min_distance;
                    outObj.light.max_distance = lt.max_distance;
                    outObj.light.attenuation_at_max = lt.attenuation_at_max;
                }
            }
            break;
        }
        case 0x03E8:
            ParseJavaAttributesV1(data, payloadStart, payloadEnd, outObj);
            break;
        case 0x03E9:
            // SRC: ChromeEngine2.c:79570-80333 (FUN_100a15b0)
            outObj.raw_03e9_payload.assign(data + payloadStart, data + payloadEnd);
            ParseJavaAttributesV2(data, payloadStart, payloadEnd, outObj);
            break;
        default:
            ++skippedChunks;
            break;
        }
    }
    return true;
}

} // namespace

bool LoadLevelMapMemory(const uint8_t* data, size_t size, RuntimeLevelMap& outMap, std::string& outError) {
    outMap = {};
    if (!data || size < sizeof(DiskMapChunkHeader)) {
        outError = "Map buffer too small for root DiskMapChunkHeader";
        return false;
    }

    SliceReader rootReader(data, 0, size);
    DiskMapChunkHeader rootHdr{};
    size_t rootStart = 0;
    size_t rootEnd = 0;
    if (!rootReader.ReadChunkHeader(rootHdr, rootStart, rootEnd)) {
        outError = "Failed to read root chunk header or root chunk size exceeds file size";
        return false;
    }

    if (rootHdr.id != 0x0000) {
        outError = "Expected root chunk ID 0x0000, got " + std::to_string(rootHdr.id);
        return false;
    }

    SliceReader reader(data, rootStart, rootEnd);
    while (!reader.AtEnd()) {
        DiskMapChunkHeader hdr{};
        size_t payloadStart = 0;
        size_t payloadEnd = 0;
        if (!reader.ReadChunkHeader(hdr, payloadStart, payloadEnd)) {
            outError = "Truncated chunk inside root 0x0000 container";
            return false;
        }

        SliceReader sub(data, payloadStart, payloadEnd);
        switch (hdr.id) {
        case 0x0006:
            sub.ReadCStr(outMap.level_name);
            break;
        case 0x0017:
            sub.ReadStl2(outMap.level_name);
            break;
        case 0x0005:
            sub.ReadCStr(outMap.instance_name);
            break;
        case 0x0016:
            sub.ReadStl2(outMap.instance_name);
            break;
        case 0x003D:
            sub.Read(outMap.base_type);
            break;
        case 0x2724:
            sub.ReadCStr(outMap.pfm_path);
            break;
        case 0x0001:
            ParseTerrainChunk(data, payloadStart, payloadEnd, outMap.terrain, outMap.skipped_chunks_count);
            break;
        case 0x0003: {
            RuntimeMapObject obj{};
            if (!ParseObjectChunk(data, payloadStart, payloadEnd, obj, outMap.skipped_chunks_count)) {
                outError = "Malformed GameObject chunk 0x0003";
                return false;
            }
            outMap.objects.push_back(std::move(obj));
            break;
        }
        case 0x0007:
            if (hdr.size == sizeof(DiskLevelFog)) {
                DiskLevelFog df{};
                if (sub.Read(df)) {
                    outMap.fog.color[0] = df.color_r;
                    outMap.fog.color[1] = df.color_g;
                    outMap.fog.color[2] = df.color_b;
                    outMap.fog.near_dist = df.fog_near;
                    outMap.fog.far_dist = df.fog_far;
                    outMap.fog.flags = df.flags;
                    // TODO(RE): Verify 0x0007 flags bitmask (bit 0 = linear fog enabled)
                    outMap.fog.enabled = (df.flags & 1u) != 0u;
                    outMap.fog.fog_type = outMap.fog.enabled ? 1 : 0;
                    outMap.fog.density = 0.0f;
                }
            }
            break;
        case 0x0008:
            outMap.has_vegetation_chunk = true;
            ParseVegetationChunk(data, payloadStart, payloadEnd, outMap);
            break;
        case 0x0009:
            ParseSkyChunk(data, payloadStart, payloadEnd, outMap.sky, outMap.skipped_chunks_count);
            break;
        case 0x0011:
            // SRC: ChromeEngine2.c:18721 (ChunkSaveStart(param_1, 0x11) -> CGrass::SaveChunk)
            outMap.has_terrain_cache_chunk = true;
            ParseGrassChunk(data, payloadStart, payloadEnd, outMap.grass, outMap.skipped_chunks_count);
            break;
        case 0x0019:
            // SRC: ChromeEngine2.c:18725-18729 (ChunkSaveStart(param_1, 0x19) -> CWater::SaveChunk)
            ParseWaterChunk(data, payloadStart, payloadEnd, outMap.water, outMap.skipped_chunks_count);
            break;
        case 0x0020:
            // SRC: ChromeEngine2.c:227189-227193 (CMovieManager+0x370), 225546-225595 (FUN_101ba390 FindObject)
            ParseMovieManagerChunk(
                data,
                payloadStart,
                payloadEnd,
                outMap.movies,
                outMap.skipped_chunks_count,
                [&](size_t objStart, size_t objEnd) {
                    RuntimeMapObject vobj{};
                    if (ParseObjectChunk(data, objStart, objEnd, vobj, outMap.skipped_chunks_count)) {
                        outMap.movie_objects.push_back(std::move(vobj));
                    }
                });
            break;
        case 0x03E9:
            // SRC: ChromeEngine2.c:79570-80333 (FUN_100a15b0)
            outMap.raw_root_03e9_payload.assign(data + payloadStart, data + payloadEnd);
            ParseRootAttributesV2(data, payloadStart, payloadEnd, outMap.root_attributes);
            break;
        case 0x03EA:
            outMap.has_editor_selection_groups = true;
            CHROME_STUB("LevelMap::LoadEditorSelectionGroups");
            break;
        case 0x03EC: {
            RuntimeMapObject obj{};
            obj.mission.is_non_spatial = true;
            if (!ParseObjectChunk(data, payloadStart, payloadEnd, obj, outMap.skipped_chunks_count)) {
                outError = "Malformed non-spatial GameObject chunk 0x03EC";
                return false;
            }
            outMap.non_spatial_objects.push_back(std::move(obj));
            break;
        }
        default:
            ++outMap.skipped_chunks_count;
            break;
        }
    }

    if (outMap.level_name.empty() && !outMap.instance_name.empty()) {
        outMap.level_name = outMap.instance_name;
    }

    // Propagate AIGroup.bDisappearOnStart and AIGroup.cWaypoint to its member objects (AIGroup.java:53-57)
    std::vector<uint32_t> hiddenGroupMemberIds;
    std::unordered_map<uint32_t, uint32_t> groupWaypointByMember;
    auto collectGroupProps = [&](const std::vector<RuntimeMapObject>& list) {
        for (const auto& obj : list) {
            if (!obj.mission.group_members.empty()) {
                for (uint32_t mid : obj.mission.group_members) {
                    if (obj.disappear_on_start) {
                        hiddenGroupMemberIds.push_back(mid);
                    }
                    if (obj.npc.waypoint_id != 0u) {
                        groupWaypointByMember[mid] = obj.npc.waypoint_id;
                    }
                }
            }
        }
    };
    collectGroupProps(outMap.objects);
    collectGroupProps(outMap.non_spatial_objects);
    if (!hiddenGroupMemberIds.empty() || !groupWaypointByMember.empty()) {
        for (auto& obj : outMap.objects) {
            for (uint32_t mid : hiddenGroupMemberIds) {
                if (obj.object_id == mid) {
                    obj.disappear_on_start = true;
                    break;
                }
            }
            if (auto wIt = groupWaypointByMember.find(obj.object_id); wIt != groupWaypointByMember.end()) {
                obj.npc.waypoint_id = wIt->second;
            }
        }
    }

    // Compose world_matrix for 0x0015 parent -> child hierarchies (AttachChild(child, keepWorldPos=false)).
    // Sub-chunk 0x0004 stores the child's parent-local matrix (FUN_10059ad0:56113 -> FUN_100590d0:55519, FUN_1000ea50:18388 vtable+0x78(child, 0)).
    // SRC: ChromeEngine2.c:55519 (FUN_100590d0), 56113 (FUN_10059ad0), 56162-56210 (0x0015), 18375-18402 (FUN_1000ea50)
    {
        std::unordered_map<uint32_t, RuntimeMapObject*> byId;
        byId.reserve(outMap.objects.size() + outMap.non_spatial_objects.size());
        for (auto& obj : outMap.objects) {
            if (obj.object_id != 0u) byId[obj.object_id] = &obj;
        }
        for (auto& obj : outMap.non_spatial_objects) {
            if (obj.object_id != 0u) byId[obj.object_id] = &obj;
        }
        for (const auto& [pid, pObj] : byId) {
            for (uint32_t cid : pObj->child_object_ids) {
                if (cid == 0u || cid == pid) continue;
                if (auto it = byId.find(cid); it != byId.end()) {
                    it->second->has_parent_in_map = true;
                }
            }
        }
        auto mulColMajor4x4 = [](const float a[16], const float b[16], float out[16]) {
            float tmp[16];
            for (int col = 0; col < 4; ++col) {
                for (int row = 0; row < 4; ++row) {
                    tmp[col * 4 + row] =
                        a[0 * 4 + row] * b[col * 4 + 0] +
                        a[1 * 4 + row] * b[col * 4 + 1] +
                        a[2 * 4 + row] * b[col * 4 + 2] +
                        a[3 * 4 + row] * b[col * 4 + 3];
                }
            }
            std::memcpy(out, tmp, sizeof(tmp));
        };
        std::function<void(RuntimeMapObject&, int)> composeChildren = [&](RuntimeMapObject& parent, int depth) {
            if (depth > 64) return;
            for (uint32_t cid : parent.child_object_ids) {
                if (cid == 0u || cid == parent.object_id) continue;
                auto it = byId.find(cid);
                if (it == byId.end()) continue;
                RuntimeMapObject& child = *it->second;
                mulColMajor4x4(parent.world_matrix, child.local_matrix, child.world_matrix);
                if (parent.has_world_matrix) {
                    child.has_world_matrix = true;
                }
                composeChildren(child, depth + 1);
            }
        };
        for (auto& obj : outMap.objects) {
            if (!obj.has_parent_in_map && !obj.child_object_ids.empty()) {
                composeChildren(obj, 0);
            }
        }
        for (auto& obj : outMap.non_spatial_objects) {
            if (!obj.has_parent_in_map && !obj.child_object_ids.empty()) {
                composeChildren(obj, 0);
            }
        }
    }

    return true;
}

bool LoadLevelMapFile(const std::filesystem::path& path, RuntimeLevelMap& outMap, std::string& outError) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        outError = "Failed to open level map file: " + path.string();
        return false;
    }
    const std::streamsize fileSize = file.tellg();
    if (fileSize < 0) {
        outError = "Failed to query level map file size: " + path.string();
        return false;
    }
    file.seekg(0, std::ios::beg);

    std::vector<uint8_t> buffer(static_cast<size_t>(fileSize));
    if (fileSize > 0 && !file.read(reinterpret_cast<char*>(buffer.data()), fileSize)) {
        outError = "Failed to read level map file: " + path.string();
        return false;
    }

    return LoadLevelMapMemory(buffer.data(), buffer.size(), outMap, outError);
}

const RuntimeMapObject* FindMapObjectByName(const RuntimeLevelMap& map, const std::string& instanceName) {
    for (const auto& obj : map.objects) {
        if (obj.instance_name == instanceName) {
            return &obj;
        }
    }
    for (const auto& obj : map.non_spatial_objects) {
        if (obj.instance_name == instanceName) {
            return &obj;
        }
    }
    return nullptr;
}

const RuntimeMapObject* FindMapObjectById(const RuntimeLevelMap& map, uint32_t objectId) {
    for (const auto& obj : map.objects) {
        if (obj.object_id == objectId) {
            return &obj;
        }
    }
    for (const auto& obj : map.non_spatial_objects) {
        if (obj.object_id == objectId) {
            return &obj;
        }
    }
    return nullptr;
}

bool IsEditorOnlyObject(const RuntimeMapObject& obj) {
    // TODO(RE): Verify 0x000D visibility bit; until then filter ChromEd helpers by path & class
    if (!obj.mesh_name.empty()) {
        std::string lowerMesh = ToLowerAscii(obj.mesh_name);
        std::replace(lowerMesh.begin(), lowerMesh.end(), '\\', '/');
        if (lowerMesh.find("data/interface/") != std::string::npos ||
            lowerMesh.rfind("interface/", 0) == 0) {
            return true;
        }
    }
    if (!obj.class_name.empty()) {
        const std::string lowerCls = ToLowerAscii(obj.class_name);
        if (lowerCls.rfind("soundemitter", 0) == 0 ||
            lowerCls == "barrier" ||
            lowerCls == "flare") {
            return true;
        }
    }
    return false;
}

} // namespace chrome::level
