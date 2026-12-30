#include "renderer/material_loader.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace chrome::renderer {

namespace {

std::string ToLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

std::string Trim(std::string_view s) {
    size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return std::string(s.substr(b, e - b));
}

std::string StripQuotes(std::string_view s) {
    std::string t = Trim(s);
    if (t.size() >= 2 && t.front() == '"' && t.back() == '"') {
        return t.substr(1, t.size() - 2);
    }
    return t;
}

std::string StripComments(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    bool inStr = false;
    for (size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (c == '"' && (i == 0 || raw[i - 1] != '\\')) {
            inStr = !inStr;
            out.push_back(c);
            continue;
        }
        if (!inStr && c == '/' && i + 1 < raw.size()) {
            if (raw[i + 1] == '/') {
                while (i < raw.size() && raw[i] != '\n') ++i;
                out.push_back('\n');
                continue;
            }
            if (raw[i + 1] == '*') {
                i += 2;
                while (i + 1 < raw.size() && !(raw[i] == '*' && raw[i + 1] == '/')) ++i;
                if (i + 1 < raw.size()) ++i;
                continue;
            }
        }
        out.push_back(c);
    }
    return out;
}

std::vector<std::string> SplitArgs(const std::string& argList) {
    std::vector<std::string> args;
    std::string cur;
    bool inStr = false;
    for (size_t i = 0; i < argList.size(); ++i) {
        char c = argList[i];
        if (c == '"') {
            inStr = !inStr;
            cur.push_back(c);
        } else if (c == ',' && !inStr) {
            args.push_back(Trim(cur));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!Trim(cur).empty()) {
        args.push_back(Trim(cur));
    }
    return args;
}

std::string ResolveConstOrLiteral(const std::string& token,
                                  const std::unordered_map<std::string, std::string>& consts) {
    std::string t = Trim(token);
    if (t.empty()) return {};
    if (t.size() >= 2 && t.front() == '"' && t.back() == '"') {
        return t.substr(1, t.size() - 2);
    }
    const bool hasDollar = (t[0] == '$');
    const std::string key = ToLowerAscii(hasDollar ? t.substr(1) : t);
    if (auto it = consts.find(key); it != consts.end()) {
        return it->second;
    }
    return hasDollar ? std::string{} : t;
}

enum class BlockKind : uint8_t {
    Other = 0,
    FirstShader,
    FirstPass,
    FirstPassTmu,
    ExtraPass,
    ExtraPassTmu,
    Light
};

// Per-pass parse scratchpad for secondary passes #2..#4 inside the first Shader()
// SRC: ChromeEngine2.c:323909-324007 (FUN_102486a0 RD3DSurface::DrawMultiPass: mat+0x10c[0..3])
struct ExtraPassParseState {
    RuntimeMaterialPass pass{};
    int tmu_count = 0;
    int diffuse_tmu_index = 0;
    int detail_tmu_index = 0;
    bool tmu_planar_texgen[8] = {};
    RuntimeTexModDesc tmu_tex_mod[8] = {};
    bool tmu0_unlit_color_op = false;
    DetailColorOp tmu1_detail_op = DetailColorOp::Multiply;
    bool later_tmu_uses_diffuse = false;
    bool has_reflection_tmu = false;
    bool tmu0_env_texgen = false;
    std::string tmu0_cubemap_tex;
    std::string tmu1_cubemap_tex;
    bool has_lighting = false;
    bool has_stream_diffuse = false;
    bool has_pixel_shader = false;
    bool psh_mul_t0_t1 = false;
};

struct MaterialParseContext {
    std::unordered_map<std::string, std::string> consts;
    std::unordered_set<std::string> visited_files;
    std::vector<BlockKind> block_stack;
    int shader_count = 0;
    bool in_first_shader = false;
    int pass_count_in_first_shader = 0;
    bool in_first_pass = false;
    int tmu_count_in_first_pass = 0;
    bool in_first_pass_tmu = false;
    int diffuse_tmu_index = 0;
    int detail_tmu_index = 0;
    bool tmu_planar_texgen[8] = {};
    RuntimeTexModDesc tmu_tex_mod[8] = {};
    bool tmu0_unlit_color_op = false;
    DetailColorOp tmu1_detail_op = DetailColorOp::Multiply;
    bool later_tmu_uses_diffuse = false;
    bool has_reflection_tmu = false;
    bool tmu0_env_texgen = false;
    std::string tmu0_cubemap_tex;
    std::string tmu1_cubemap_tex;
    bool has_lighting = false;
    bool has_stream_diffuse = false;
    bool has_pixel_shader = false;
    bool psh_mul_t0_t1 = false;
    uint8_t shader_light_type_mask = 0u;
    int active_extra_pass_idx = -1;
    bool in_extra_pass_tmu = false;
    std::vector<ExtraPassParseState> extra_passes;
    int light_depth = 0;
};

TexModWaveFunc ParseTexModWaveFunc(const std::string& s) {
    // SRC: ChromeEngine2.c:295429 (TexMod), Data/materials/common/Ciecz A 2S.mat:19, Dym II MT SI.mat:15
    if (s == "const") return TexModWaveFunc::Const;
    if (s == "lin" || s == "linear") return TexModWaveFunc::Linear;
    if (s == "sin" || s == "sine") return TexModWaveFunc::Sin;
    return TexModWaveFunc::None;
}

float ParseFloatSafe(const std::string& s, float fallback = 0.0f) {
    if (s.empty()) return fallback;
    try {
        return std::stof(s);
    } catch (...) {
        return fallback;
    }
}

AlphaCompareOp ParseAlphaCompareOp(const std::string& s) {
    if (s == "greater" || s == "g") return AlphaCompareOp::Greater;
    if (s == "gequal" || s == "ge" || s == "greaterequal") return AlphaCompareOp::GreaterEqual;
    if (s == "less" || s == "l") return AlphaCompareOp::Less;
    if (s == "lequal" || s == "le" || s == "lessequal") return AlphaCompareOp::LessEqual;
    if (s == "equal" || s == "e") return AlphaCompareOp::Equal;
    if (s == "notequal" || s == "ne") return AlphaCompareOp::NotEqual;
    return AlphaCompareOp::None;
}

BlendMode ParseBlendMode(const std::string& src, const std::string& dst) {
    if (src == "one" && dst == "zero") {
        return BlendMode::Opaque;
    }
    if (src == "src_alpha" && dst == "inv_src_alpha") {
        return BlendMode::AlphaBlend;
    }
    if (src == "one" && dst == "one") {
        return BlendMode::AdditiveOneOne;
    }
    if (src == "src_alpha" && dst == "one") {
        return BlendMode::Additive;
    }
    if (src == "src_color" && dst == "one") {
        return BlendMode::AdditiveSrcColor;
    }
    if (src == "src_color" && dst == "inv_src_color") {
        return BlendMode::ScreenGlass;
    }
    if (src == "src_color" && dst == "inv_src_alpha") {
        return BlendMode::SrcColorInvSrcAlpha;
    }
    if (src == "zero" && dst == "inv_src_color") {
        return BlendMode::InvMultiply;
    }
    if ((src == "zero" && dst == "src_color") ||
        ((src == "dest_color" || src == "dst_color") && dst == "zero")) {
        return BlendMode::Multiply;
    }
    return BlendMode::AlphaBlend;
}

SortBucket ParseSortBucket(const std::string& sw) {
    // SRC: ChromeEngine2.c:293191 (FUN_10225c20 SortWeight), Data/materials/Movies/Systems.mat:23,
    //      Data/Materials/Templates/_Grass.mtt:6 (sortweight("blended_alphatest"))
    if (sw == "background") return SortBucket::Background;
    if (sw == "preopaque") return SortBucket::PreOpaque;
    if (sw == "decal") return SortBucket::Decal;
    if (sw == "blended_alphatest") return SortBucket::BlendedAlphaTest;
    if (sw == "preblended" ||
        sw == "translucent0" || sw == "translucent1" || sw == "foreground") {
        return SortBucket::Translucent;
    }
    return SortBucket::Opaque;
}

bool ParseBoolFlag(const std::string& v, bool defaultVal) {
    if (v == "0" || v == "false" || v == "off") return false;
    if (v == "1" || v == "true" || v == "on") return true;
    return defaultVal;
}

bool ParseMaterialRecursive(const std::filesystem::path& filePath,
                            const std::filesystem::path& materialsDir,
                            MaterialParseContext& ctx,
                            RuntimeMaterialDesc& outMat,
                            int depth,
                            std::string& outError) {
    if (depth > 16) {
        outError = "Material !include recursion limit exceeded";
        return false;
    }

    const std::string canonKey = ToLowerAscii(filePath.lexically_normal().string());
    if (ctx.visited_files.count(canonKey)) {
        return true;
    }
    ctx.visited_files.insert(canonKey);

    std::ifstream ifs(filePath, std::ios::binary);
    if (!ifs) {
        if (depth == 0) {
            outError = "Failed to open material file: " + filePath.string();
            return false;
        }
        // Missing optional .mtt include should not crash parsing of the root .mat
        return true;
    }

    std::ostringstream ss;
    ss << ifs.rdbuf();
    const std::string text = StripComments(ss.str());

    size_t pos = 0;
    while (pos < text.size()) {
        while (pos < text.size() && (std::isspace(static_cast<unsigned char>(text[pos])) || text[pos] == ';')) {
            ++pos;
        }
        if (pos >= text.size()) break;

        if (text[pos] == '{') {
            ctx.block_stack.push_back(BlockKind::Other);
            ++pos;
            continue;
        }
        if (text[pos] == '}') {
            if (!ctx.block_stack.empty()) {
                const BlockKind popped = ctx.block_stack.back();
                ctx.block_stack.pop_back();
                if (popped == BlockKind::FirstShader) ctx.in_first_shader = false;
                else if (popped == BlockKind::FirstPass) ctx.in_first_pass = false;
                else if (popped == BlockKind::FirstPassTmu) ctx.in_first_pass_tmu = false;
                else if (popped == BlockKind::ExtraPass) {
                    ctx.active_extra_pass_idx = -1;
                    ctx.in_extra_pass_tmu = false;
                } else if (popped == BlockKind::ExtraPassTmu) {
                    ctx.in_extra_pass_tmu = false;
                } else if (popped == BlockKind::Light && ctx.light_depth > 0) --ctx.light_depth;
            }
            ++pos;
            continue;
        }

        const size_t start = pos;
        while (pos < text.size() && text[pos] != '(' && text[pos] != '\n' && text[pos] != '{' && text[pos] != '}') {
            ++pos;
        }
        const std::string head = Trim(text.substr(start, pos - start));
        if (pos >= text.size() || text[pos] != '(') {
            if (pos < text.size() && text[pos] != '{' && text[pos] != '}') ++pos;
            continue;
        }

        // Extract balanced (...) arguments
        ++pos; // skip '('
        const size_t argStart = pos;
        int parenDepth = 1;
        bool inStr = false;
        while (pos < text.size() && parenDepth > 0) {
            char c = text[pos];
            if (c == '"') inStr = !inStr;
            else if (!inStr && c == '(') ++parenDepth;
            else if (!inStr && c == ')') --parenDepth;
            if (parenDepth > 0) ++pos;
        }
        const std::string argStr = text.substr(argStart, pos - argStart);
        if (pos < text.size() && text[pos] == ')') ++pos;

        // Check if this directive opens a '{' block
        size_t look = pos;
        while (look < text.size() && std::isspace(static_cast<unsigned char>(text[look]))) {
            ++look;
        }
        const bool opensBlock = (look < text.size() && text[look] == '{');

        if (head.empty()) continue;
        const std::string lowerHead = ToLowerAscii(head);
        const auto args = SplitArgs(argStr);

        if (opensBlock) {
            pos = look + 1; // consume '{'
            if (lowerHead == "shader") {
                ++ctx.shader_count;
                if (ctx.shader_count == 1) {
                    ctx.in_first_shader = true;
                    ctx.block_stack.push_back(BlockKind::FirstShader);
                } else {
                    ctx.block_stack.push_back(BlockKind::Other);
                }
            } else if (lowerHead == "light" || lowerHead == "lightpass") {
                // SRC: ChromeEngine2.c:293306-293409 (Light("directional"|"omni"|"omni2"|"spot_*") sets bit 16+type in mat+0x154)
                if (lowerHead == "light" && ctx.in_first_shader && ctx.light_depth == 0 && !args.empty()) {
                    const std::string lt = ToLowerAscii(ResolveConstOrLiteral(args[0], ctx.consts));
                    if (lt == "directional") ctx.shader_light_type_mask |= (1u << 0u);
                    else if (lt == "omni") ctx.shader_light_type_mask |= (1u << 1u);
                    else if (lt == "omni2") ctx.shader_light_type_mask |= (1u << 2u);
                    else if (lt == "spot_shadowmap") ctx.shader_light_type_mask |= (1u << 3u);
                    else if (lt == "spot_spotmap") ctx.shader_light_type_mask |= (1u << 4u);
                    else if (lt == "spot_spotmap_shadowmap") ctx.shader_light_type_mask |= (1u << 5u);
                }
                ++ctx.light_depth;
                ctx.block_stack.push_back(BlockKind::Light);
            } else if (lowerHead == "pass") {
                if (ctx.in_first_shader && ctx.light_depth == 0) {
                    ++ctx.pass_count_in_first_shader;
                    if (ctx.pass_count_in_first_shader == 1) {
                        ctx.in_first_pass = true;
                        ctx.block_stack.push_back(BlockKind::FirstPass);
                    } else if (ctx.pass_count_in_first_shader <= static_cast<int>(kMaxMaterialPasses)) {
                        // SRC: ChromeEngine2.c:323909-324007 (FUN_102486a0 RD3DSurface::DrawMultiPass: up to 4 passes)
                        ctx.extra_passes.emplace_back();
                        ctx.active_extra_pass_idx = static_cast<int>(ctx.extra_passes.size()) - 1;
                        ctx.block_stack.push_back(BlockKind::ExtraPass);
                    } else {
                        ctx.block_stack.push_back(BlockKind::Other);
                    }
                } else {
                    ctx.block_stack.push_back(BlockKind::Other);
                }
            } else if (lowerHead == "tmu") {
                if (ctx.in_first_pass && ctx.light_depth == 0) {
                    ++ctx.tmu_count_in_first_pass;
                    ctx.in_first_pass_tmu = true;
                    ctx.block_stack.push_back(BlockKind::FirstPassTmu);
                } else if (ctx.active_extra_pass_idx >= 0 && ctx.light_depth == 0) {
                    auto& ep = ctx.extra_passes[static_cast<size_t>(ctx.active_extra_pass_idx)];
                    ++ep.tmu_count;
                    ep.pass.has_tmu = true;
                    ctx.in_extra_pass_tmu = true;
                    ctx.block_stack.push_back(BlockKind::ExtraPassTmu);
                } else {
                    ctx.block_stack.push_back(BlockKind::Other);
                }
            } else {
                ctx.block_stack.push_back(BlockKind::Other);
            }
            continue;
        }

        const bool allowShaderState = (ctx.in_first_shader && ctx.light_depth == 0) || (ctx.shader_count == 0);
        const bool inExtraPass = (ctx.active_extra_pass_idx >= 0 && ctx.light_depth == 0);
        const bool allowPassState = (ctx.in_first_pass && ctx.light_depth == 0) || inExtraPass || (ctx.shader_count == 0);
        const bool inAnyPassTmu = (ctx.in_first_pass_tmu || (inExtraPass && ctx.in_extra_pass_tmu)) && (ctx.light_depth == 0);
        ExtraPassParseState* curExtra = inExtraPass ? &ctx.extra_passes[static_cast<size_t>(ctx.active_extra_pass_idx)] : nullptr;
        RuntimeMaterialState& activePassState = curExtra ? curExtra->pass.state : outMat.state;
        const int activeTmuIndex = curExtra ? curExtra->tmu_count : ctx.tmu_count_in_first_pass;

        if (lowerHead[0] == '$') {
            // Constant definition: $NAME(type, value)
            if (args.size() >= 2) {
                const std::string cname = lowerHead.substr(1);
                const std::string cval = ResolveConstOrLiteral(args[1], ctx.consts);
                // Keep first definition (root .mat overrides defaults in included .mtt)
                if (ctx.consts.find(cname) == ctx.consts.end() && !cval.empty()) {
                    ctx.consts[cname] = cval;
                }
            }
        } else if (lowerHead == "!include") {
            if (!args.empty()) {
                const std::string incName = StripQuotes(args[0]);
                const std::string lowerInc = ToLowerAscii(incName);
                if (lowerInc.find("lightmap") != std::string::npos) {
                    outMat.uses_lightmap = true;
                }
                std::filesystem::path incPath = filePath.parent_path() / incName;
                if (!std::filesystem::exists(incPath) && !materialsDir.empty()) {
                    incPath = materialsDir / incName;
                }
                if (!std::filesystem::exists(incPath) && !materialsDir.empty()) {
                    incPath = ResolveChromeMaterialPath(incName, materialsDir.parent_path());
                }
                if (!incPath.empty() && std::filesystem::exists(incPath)) {
                    ParseMaterialRecursive(incPath, materialsDir, ctx, outMat, depth + 1, outError);
                }
            }
        } else if (lowerHead == "lightmap") {
            if (curExtra) {
                curExtra->pass.uses_lightmap = true;
            } else {
                outMat.uses_lightmap = true;
            }
        } else if (lowerHead == "cull" && allowShaderState) {
            if (!args.empty()) {
                const std::string mode = ToLowerAscii(ResolveConstOrLiteral(args[0], ctx.consts));
                if (mode == "none") outMat.state.cull = CullMode::None;
                else if (mode == "ccw") outMat.state.cull = CullMode::Front;
                else if (mode == "cw") outMat.state.cull = CullMode::Back;
            }
        } else if (lowerHead == "sortweight" && allowShaderState) {
            if (!args.empty()) {
                const std::string sw = ToLowerAscii(ResolveConstOrLiteral(args[0], ctx.consts));
                outMat.state.bucket = ParseSortBucket(sw);
            }
        } else if (lowerHead == "alphafunc" && allowPassState) {
            if (args.size() >= 2) {
                const std::string opStr = ToLowerAscii(ResolveConstOrLiteral(args[0], ctx.consts));
                const std::string refStr = ResolveConstOrLiteral(args[1], ctx.consts);
                activePassState.alpha_op = ParseAlphaCompareOp(opStr);
                try {
                    const float refVal = std::stof(refStr);
                    activePassState.alpha_ref = std::clamp(refVal / 255.0f, 0.0f, 1.0f);
                } catch (...) {
                    activePassState.alpha_ref = 0.5f;
                }
            }
        } else if (lowerHead == "blendfunc" && allowPassState) {
            if (args.size() >= 2) {
                const std::string src = ToLowerAscii(ResolveConstOrLiteral(args[0], ctx.consts));
                const std::string dst = ToLowerAscii(ResolveConstOrLiteral(args[1], ctx.consts));
                activePassState.blend = ParseBlendMode(src, dst);
            }
        } else if (lowerHead == "blendfuncfade" && allowPassState) {
            // SRC: ChromeEngine2.c:294479 (BlendFuncFade), 322375 (FUN_10244ff0)
            if (args.size() >= 2) {
                const std::string src = ToLowerAscii(ResolveConstOrLiteral(args[0], ctx.consts));
                const std::string dst = ToLowerAscii(ResolveConstOrLiteral(args[1], ctx.consts));
                activePassState.has_blend_func_fade = true;
                activePassState.blend_func_fade = ParseBlendMode(src, dst);
            }
        } else if (lowerHead == "texgen" && inAnyPassTmu && !args.empty()) {
            // SRC: ChromeEngine2.c:295053-295092 (TexGen), 321318-321341 (FUN_10243340 case 1: planar),
            //      Data/materials/Templates/@Glass1_CUBE.mtt:30, @Glass1_CUBEENV.mtt:30,
            //      Data/materials/Templates/_PowierzchniaPozioma.mtt:18,28, _ColorMap.mtt:24,
            //      Data/materials/common/Szyba A.mat:20, Szklo A 2S.mat:19
            const std::string mode = ToLowerAscii(ResolveConstOrLiteral(args[0], ctx.consts));
            if (mode == "reflection" || mode == "envmap") {
                if (activeTmuIndex == 1) {
                    if (curExtra) curExtra->tmu0_env_texgen = true;
                    else ctx.tmu0_env_texgen = true;
                } else {
                    if (curExtra) curExtra->has_reflection_tmu = true;
                    else ctx.has_reflection_tmu = true;
                }
            } else if (mode == "planar" && activeTmuIndex >= 1 && activeTmuIndex <= 8) {
                if (curExtra) curExtra->tmu_planar_texgen[activeTmuIndex - 1] = true;
                else ctx.tmu_planar_texgen[activeTmuIndex - 1] = true;
            }
        } else if (lowerHead == "cubemap" && inAnyPassTmu && !args.empty()) {
            // SRC: ChromeEngine2.c:296120-296185 (CubeMap(left,right,bottom,top,front,back)),
            //      Data/materials/Templates/@Glass1_CUBEENV.mtt:33, Data/materials/common/Szyba A.mat:23
            std::string cmTex;
            if (args.size() >= 5) {
                cmTex = ResolveConstOrLiteral(args[4], ctx.consts); // front face
            }
            if (cmTex.empty()) {
                cmTex = ResolveConstOrLiteral(args[0], ctx.consts); // fallback: left face
            }
            if (activeTmuIndex == 1) {
                if (!cmTex.empty()) {
                    std::string& dstCm = curExtra ? curExtra->tmu0_cubemap_tex : ctx.tmu0_cubemap_tex;
                    if (dstCm.empty()) dstCm = cmTex;
                }
            } else {
                if (curExtra) curExtra->has_reflection_tmu = true;
                else ctx.has_reflection_tmu = true;
                if (!cmTex.empty()) {
                    std::string& dstCm = curExtra ? curExtra->tmu1_cubemap_tex : ctx.tmu1_cubemap_tex;
                    if (dstCm.empty()) dstCm = cmTex;
                }
            }
        } else if (lowerHead == "colorop" && inAnyPassTmu && !args.empty()) {
            // SRC: ChromeEngine2.c:295499-295545 (ColorOp), Data/materials/Templates/@Glass1_CUBE.mtt:25,
            //      @Glass1.mtt:23, Data/materials/common/Szyba A.mat:25
            // D3DTSS_COLOROP = SELECTARG1 (arg1) with D3DTA_TEXTURE outputs raw texture RGB without diffuse N.L modulation.
            const std::string op = ToLowerAscii(ResolveConstOrLiteral(args[0], ctx.consts));
            const std::string arg1 = (args.size() >= 2) ? ToLowerAscii(ResolveConstOrLiteral(args[1], ctx.consts)) : std::string{};
            const std::string arg2 = (args.size() >= 3) ? ToLowerAscii(ResolveConstOrLiteral(args[2], ctx.consts)) : std::string{};
            const std::string arg3 = (args.size() >= 4) ? ToLowerAscii(ResolveConstOrLiteral(args[3], ctx.consts)) : std::string{};
            bool& unlitFlag = curExtra ? curExtra->tmu0_unlit_color_op : ctx.tmu0_unlit_color_op;
            DetailColorOp& detailOp = curExtra ? curExtra->tmu1_detail_op : ctx.tmu1_detail_op;
            bool& laterDiffuse = curExtra ? curExtra->later_tmu_uses_diffuse : ctx.later_tmu_uses_diffuse;
            bool& usesTfColor = curExtra ? curExtra->pass.uses_tfactor_color : outMat.uses_tfactor_color;
            if ((op == "mul" || op == "mul2" || op == "mul2x" || op == "arg1" || op == "arg2") &&
                (arg1 == "tfactor" || arg2 == "tfactor")) {
                usesTfColor = true;
            }
            if (activeTmuIndex == 1) {
                if (op == "arg1" && arg1 == "texture") {
                    unlitFlag = true;
                }
            } else {
                if (op == "mul_add" && arg1 == "texture" &&
                    (arg2 == "tfactor" || arg2 == "tfactor_a") && arg3 == "current") {
                    // SRC: ChromeEngine2.c:295499-295545 (ColorOp), 322330-322460 (FUN_10244ff0/FUN_102452f0),
                    //      Data/Materials/Templates/_Pulsowanie.mtt:43-46
                    detailOp = DetailColorOp::PostLightmapMulAdd;
                } else if (activeTmuIndex == 2) {
                    if (op == "add") {
                        // SRC: ChromeEngine2.c:295499-295545 (ColorOp), Data/materials/Templates/_Tex3_Rotate_NoLightmaps.mtt:37
                        detailOp = DetailColorOp::Add;
                    } else if (op == "mul2" || op == "mul2x") {
                        // SRC: ChromeEngine2.c:295499-295545 (ColorOp D3DTOP_MODULATE2X), Data/materials/common/Dym IV MT SI.mat:31
                        detailOp = DetailColorOp::Multiply2x;
                    }
                }
                if ((arg1 == "diffuse" || arg2 == "diffuse") && op != "blend_diffuse_alpha") {
                    laterDiffuse = true;
                }
            }
        } else if (lowerHead == "alphaop" && inAnyPassTmu && !args.empty()) {
            // SRC: ChromeEngine2.c:295549-295600 (AlphaOp), Data/materials/common/Szyba A.mat:26
            const std::string op = ToLowerAscii(ResolveConstOrLiteral(args[0], ctx.consts));
            const std::string arg1 = (args.size() >= 2) ? ToLowerAscii(ResolveConstOrLiteral(args[1], ctx.consts)) : std::string{};
            const std::string arg2 = (args.size() >= 3) ? ToLowerAscii(ResolveConstOrLiteral(args[2], ctx.consts)) : std::string{};
            bool& usesTfAlpha = curExtra ? curExtra->pass.uses_tfactor_alpha : outMat.uses_tfactor_alpha;
            if ((op == "mul" || op == "arg1" || op == "arg2") &&
                (arg1 == "tfactor" || arg2 == "tfactor")) {
                usesTfAlpha = true;
            }
        } else if (lowerHead == "tfactor" && allowPassState && args.size() >= 4) {
            // SRC: ChromeEngine2.c:294243-294262 (TFactor(r,g,b,a) clamped to [0, 1] at pass+0xa90),
            //      322346-322361 (FUN_10244ff0 D3DRS_TEXTUREFACTOR 0x3c)
            float* targetTf = curExtra ? curExtra->pass.tfactor : outMat.tfactor;
            targetTf[0] = std::clamp(ParseFloatSafe(ResolveConstOrLiteral(args[0], ctx.consts), 1.0f), 0.0f, 1.0f);
            targetTf[1] = std::clamp(ParseFloatSafe(ResolveConstOrLiteral(args[1], ctx.consts), 1.0f), 0.0f, 1.0f);
            targetTf[2] = std::clamp(ParseFloatSafe(ResolveConstOrLiteral(args[2], ctx.consts), 1.0f), 0.0f, 1.0f);
            targetTf[3] = std::clamp(ParseFloatSafe(ResolveConstOrLiteral(args[3], ctx.consts), 1.0f), 0.0f, 1.0f);
        } else if (lowerHead == "colorgen" && allowPassState && args.size() >= 5) {
            // SRC: ChromeEngine2.c:294264-294303 (ColorGen "tfactor" -> pass+0xb20), 322405-322460 (FUN_102452f0),
            //      Data/Materials/Templates/_Pulsowanie.mtt:46 (colorgen("tfactor", "sin", 0.75, 1, 0.25, "user", 0, 0, 0))
            const std::string target = ToLowerAscii(ResolveConstOrLiteral(args[0], ctx.consts));
            if (target == "tfactor") {
                RuntimeTexModAxis& dstCg = curExtra ? curExtra->pass.tfactor_colorgen_rgb : outMat.tfactor_colorgen_rgb;
                dstCg.func = ParseTexModWaveFunc(ToLowerAscii(ResolveConstOrLiteral(args[1], ctx.consts)));
                dstCg.p0 = ParseFloatSafe(ResolveConstOrLiteral(args[2], ctx.consts));
                dstCg.p1 = ParseFloatSafe(ResolveConstOrLiteral(args[3], ctx.consts));
                dstCg.p2 = ParseFloatSafe(ResolveConstOrLiteral(args[4], ctx.consts));
            }
        } else if (lowerHead == "addressfunc" && inAnyPassTmu && !args.empty()) {
            // SRC: ChromeEngine2.c:296287 (AddressFunc), 321220 (FUN_10242f80 SetTexture)
            const std::string u = ToLowerAscii(ResolveConstOrLiteral(args[0], ctx.consts));
            const std::string v = (args.size() >= 2) ? ToLowerAscii(ResolveConstOrLiteral(args[1], ctx.consts)) : u;
            const bool repeat = (u != "clamp" && v != "clamp");
            if (activeTmuIndex == 1) {
                if (curExtra) curExtra->pass.diffuse_repeat_wrap = repeat;
                else outMat.diffuse_repeat_wrap = repeat;
            } else if (activeTmuIndex >= 2) {
                if (curExtra) curExtra->pass.detail_repeat_wrap = repeat;
                else outMat.detail_repeat_wrap = repeat;
            }
        } else if (lowerHead == "texmod" && inAnyPassTmu && activeTmuIndex >= 1 && activeTmuIndex <= 8 && !args.empty()) {
            // SRC: ChromeEngine2.c:295429 (TexMod), 322460-322732 (FUN_102454d0 / FUN_102457c0 SetTexMod per TMU 0..7),
            //      Data/materials/common/Ciecz A 2S.mat:19, Dym II MT SI.mat:15-16,
            //      Data/Materials/Templates/_Pulsowanie.mtt:32-33, _PowierzchniaPozioma.mtt:19,29
            RuntimeTexModDesc& targetTexMod = curExtra
                                                  ? curExtra->tmu_tex_mod[activeTmuIndex - 1]
                                                  : ctx.tmu_tex_mod[activeTmuIndex - 1];
            const std::string op = ToLowerAscii(ResolveConstOrLiteral(args[0], ctx.consts));
            auto parseAxis = [&](size_t baseIdx) -> RuntimeTexModAxis {
                RuntimeTexModAxis ax{};
                if (baseIdx < args.size()) {
                    ax.func = ParseTexModWaveFunc(ToLowerAscii(ResolveConstOrLiteral(args[baseIdx], ctx.consts)));
                }
                if (baseIdx + 1 < args.size()) ax.p0 = ParseFloatSafe(ResolveConstOrLiteral(args[baseIdx + 1], ctx.consts));
                if (baseIdx + 2 < args.size()) ax.p1 = ParseFloatSafe(ResolveConstOrLiteral(args[baseIdx + 2], ctx.consts));
                if (baseIdx + 3 < args.size()) ax.p2 = ParseFloatSafe(ResolveConstOrLiteral(args[baseIdx + 3], ctx.consts));
                return ax;
            };
            if (op == "translate" || op == "scroll") {
                targetTexMod.has_translate = true;
                targetTexMod.trans_u = parseAxis(1);
                targetTexMod.trans_v = parseAxis(5);
            } else if (op == "scale") {
                if (targetTexMod.has_translate && !targetTexMod.has_scale) {
                    // SRC: ChromeEngine2.c:322592-322732 (FUN_102457c0 multiplies slots in reverse order)
                    targetTexMod.translate_before_scale = true;
                }
                targetTexMod.has_scale = true;
                targetTexMod.scale_u = parseAxis(1);
                targetTexMod.scale_v = parseAxis(5);
            } else if (op == "rotate") {
                targetTexMod.has_rotate = true;
                const RuntimeTexModAxis r0 = parseAxis(1);
                const RuntimeTexModAxis r1 = parseAxis(5);
                targetTexMod.rotate = (r0.func != TexModWaveFunc::None) ? r0 : r1;
            }
        } else if (lowerHead == "lighting" && allowPassState) {
            // SRC: ChromeEngine2.c:294306-294309 (Lighting() sets pass+0xb40 |= 1 and mat+0x154 |= 0x70000),
            //      322255-322265 (FUN_10244b60 D3DRS_LIGHTING), 322368-322372 (FUN_10244ff0 SetMaterial)
            if (curExtra) curExtra->has_lighting = true;
            else ctx.has_lighting = true;
            ctx.shader_light_type_mask |= 0x07u;
        } else if (lowerHead == "vertexshader" && allowPassState && !args.empty()) {
            // SRC: Data/Materials/Templates/_DrzewoPien.mtt:11, Data/Materials/Templates/TreeInstLit.vsh:4 (lighting()),
            //      ChromeEngine2.c:294306-294309 (Lighting() sets pass+0xb40 |= 1 and mat+0x154 |= 0x70000)
            const std::string vshRaw = ResolveConstOrLiteral(args[0], ctx.consts);
            std::filesystem::path vshPath = filePath.parent_path() / vshRaw;
            if (!std::filesystem::exists(vshPath) && !materialsDir.empty()) {
                vshPath = materialsDir / "Templates" / vshRaw;
            }
            if (!std::filesystem::exists(vshPath) && !materialsDir.empty()) {
                vshPath = materialsDir / vshRaw;
            }
            if (!vshPath.empty() && std::filesystem::exists(vshPath)) {
                std::ifstream vshIn(vshPath);
                if (vshIn) {
                    std::string vshLine;
                    while (std::getline(vshIn, vshLine)) {
                        const std::string lv = ToLowerAscii(Trim(vshLine));
                        if (lv == "lighting()" || lv.rfind("lighting(", 0) == 0) {
                            if (curExtra) curExtra->has_lighting = true;
                            else ctx.has_lighting = true;
                            ctx.shader_light_type_mask |= 0x07u;
                            break;
                        }
                    }
                }
            }
        } else if (lowerHead == "diffuse" && allowPassState) {
            // SRC: Data/materials/grass/grass.mat:12 (Stream() { Diffuse("color", "SS_DIFFUSE") })
            if (curExtra) curExtra->has_stream_diffuse = true;
            else ctx.has_stream_diffuse = true;
        } else if (lowerHead == "pixelshader" && allowPassState && !args.empty()) {
            // SRC: ChromeEngine2.c:294845 (s_PixelShader), Data/materials/Templates/Tex_Lightmap_AlphaSINoise.psh:9-13,
            //      LightmapMask.psh:15-17, Tex2_Lightmap_AlphaSI.psh:8-12 (generic DX8 ps.1.1 SI alpha-mask detection)
            if (curExtra) curExtra->has_pixel_shader = true;
            else ctx.has_pixel_shader = true;
            const std::string pshRaw = ResolveConstOrLiteral(args[0], ctx.consts);
            std::filesystem::path pshPath = filePath.parent_path() / pshRaw;
            if (!std::filesystem::exists(pshPath) && !materialsDir.empty()) {
                pshPath = materialsDir / "Templates" / pshRaw;
            }
            if (!std::filesystem::exists(pshPath) && !materialsDir.empty()) {
                pshPath = materialsDir / pshRaw;
            }
            if (!pshPath.empty() && std::filesystem::exists(pshPath)) {
                std::ifstream pshIn(pshPath);
                if (pshIn) {
                    std::ostringstream pshBuf;
                    pshBuf << pshIn.rdbuf();
                    std::string pshLower = ToLowerAscii(pshBuf.str());
                    // Strip ';' comments line-by-line so only ps.1.1 instructions are inspected.
                    // Distinguishes SI-noise (mul r1, t{0|1}.a, t2 + add r0/r1 + mul r0, t1/t0, r0/r1),
                    // pure/sin SI-alpha (add/mad with .a + mul r0 with t1/r1), and DX8 signed _bx2 SI
                    // (t0_bx2.a = saturate((a - 0.5) * 2) in Tex_Lightmap_AlphaEnv&SI.psh / AlphaEnv&SISin.psh)
                    // from env-only shaders (Tex_Lightmap_AlphaEnv.psh).
                    // SRC: Data/materials/Templates/Tex_Lightmap_AlphaSINoise.psh:9-13, LightmapMask.psh:12-17,
                    //      LightmapMask&Noise.psh:12-18, Tex2_Lightmap_AlphaSI.psh:8-12, Tex_Lightmap_AlphaEnv.psh:11-15,
                    //      Tex_Lightmap_AlphaSISin.psh:6-9, Tex_Lightmap_AlphaEnv&SI.psh:10-16,
                    //      Tex_Lightmap_AlphaEnv&SISin.psh:9-15, AlphaEnv.psh:11-18, Tex2_Lightmap_AlphaEnv&SI.psh:11-17
                    std::istringstream pshLines(pshLower);
                    std::string pline;
                    bool hasTexT2 = false;
                    bool hasMulAlphaThenT2 = false;
                    bool hasAddR1ToLmap = false;
                    bool hasAddAlphaMask = false;
                    bool hasMadAlphaToLmap = false;
                    bool hasBx2Alpha = false;
                    bool hasBx2NoiseMul = false;
                    bool hasAddBx2ToLmap = false;
                    bool hasFinalMulColorByLmap = false;
                    bool hasMulT0T1 = false;
                    bool hasSpecularMaskPsh = false;
                    while (std::getline(pshLines, pline)) {
                        const size_t sc = pline.find(';');
                        if (sc != std::string::npos) pline.resize(sc);
                        pline = Trim(pline);
                        if (pline.empty()) continue;
                        if (pline[0] == '+') {
                            pline = Trim(pline.substr(1));
                            if (pline.empty()) continue;
                        }
                        if (pline.find("tex ") == 0 && pline.find("t2") != std::string::npos) {
                            hasTexT2 = true;
                        }
                        if (pline.find("t0_bx2") != std::string::npos &&
                            pline.find("-t0_bx2") == std::string::npos) {
                            hasBx2Alpha = true;
                            if (pline.find("mul") == 0 && pline.find("t1") != std::string::npos) {
                                hasBx2NoiseMul = true;
                            }
                        }
                        if (pline.find("mul") == 0) {
                            // SRC: Data/materials/Templates/Tex2_Lightmap_AlphaEnv&SI.psh:11, Tex2_Lightmap_AlphaSI.psh:9,
                            //      Tex2_Lightmap_AlphaSINoise.psh:10 (mul r0, t0, t1 ;kolor x zabrudzenia),
                            //      Data/materials/Templates/KomputerJarzeniowa.psh:10-12 (mul_x4 r0, t1, 1-t1; mul_x4 r0.rgb, t0, r0)
                            if (pline.find("r0") != std::string::npos &&
                                (pline.find("t0, t1") != std::string::npos ||
                                 pline.find("t1, 1-t1") != std::string::npos)) {
                                hasMulT0T1 = true;
                            }
                            const size_t posA = pline.find(".a");
                            const size_t posT2 = pline.find("t2");
                            if (posA != std::string::npos && posT2 != std::string::npos && posA < posT2) {
                                hasMulAlphaThenT2 = true;
                            }
                            if (pline.find("r0") != std::string::npos &&
                                (pline.find("t1, r0") != std::string::npos ||
                                 pline.find("t0, r1") != std::string::npos ||
                                 pline.find("r0, r1") != std::string::npos)) {
                                hasFinalMulColorByLmap = true;
                            }
                        }
                        if (pline.find("add") == 0) {
                            if (pline.find("r1") != std::string::npos &&
                                (pline.find("t0, r1") != std::string::npos ||
                                 pline.find("r1, t1") != std::string::npos ||
                                 pline.find("t1, r1") != std::string::npos)) {
                                hasAddR1ToLmap = true;
                            }
                            if (pline.find(".a") != std::string::npos) {
                                hasAddAlphaMask = true;
                                if (pline.find("t1") != std::string::npos ||
                                    pline.find("t2") != std::string::npos) {
                                    hasAddBx2ToLmap = true;
                                }
                            }
                        }
                        if (pline.find("mad") == 0) {
                            // SpecularMask.psh:14: mad r0.rgb, r0.a, v1, r0 (albedo.a modulates specular v1)
                            // SRC: Data/materials/Templates/SpecularMask.psh:14
                            if (pline.find("v1") != std::string::npos &&
                                pline.find(".a") != std::string::npos) {
                                hasSpecularMaskPsh = true;
                            }
                            // Tex_Lightmap_AlphaSISin.psh: mad r1, t0.a, c0, t1
                            // Tex2_Lightmap_AlphaEnv&SI.psh: mad r1, c0, r1.a, t2
                            if (pline.find("r1") != std::string::npos &&
                                pline.find(".a") != std::string::npos &&
                                (pline.find("t1") != std::string::npos ||
                                 pline.find("t2") != std::string::npos)) {
                                hasMadAlphaToLmap = true;
                                hasAddBx2ToLmap = true;
                            }
                        }
                    }
                    DetailColorOp& detailOp = curExtra ? curExtra->tmu1_detail_op : ctx.tmu1_detail_op;
                    bool& pshMulT0T1 = curExtra ? curExtra->psh_mul_t0_t1 : ctx.psh_mul_t0_t1;
                    bool& usesLmap = curExtra ? curExtra->pass.uses_lightmap : outMat.uses_lightmap;
                    bool& targetHasSpecMask = curExtra ? curExtra->pass.has_specular_mask : outMat.has_specular_mask;
                    if (hasSpecularMaskPsh) {
                        targetHasSpecMask = true;
                    }
                    if (hasMulT0T1) {
                        pshMulT0T1 = true;
                    }
                    if (hasBx2Alpha && hasAddBx2ToLmap && hasFinalMulColorByLmap) {
                        detailOp = hasBx2NoiseMul ? DetailColorOp::AlphaSiBx2Noise : DetailColorOp::AlphaSiBx2;
                        usesLmap = true;
                    } else if (hasTexT2 && hasMulAlphaThenT2 && hasAddR1ToLmap && hasFinalMulColorByLmap) {
                        detailOp = DetailColorOp::AlphaSiNoise;
                        usesLmap = true;
                    } else if ((hasAddAlphaMask || hasMadAlphaToLmap) && hasFinalMulColorByLmap) {
                        detailOp = DetailColorOp::AlphaSi;
                        usesLmap = true;
                    }
                }
            }
        } else if (lowerHead == "depthbias" && allowPassState && !args.empty()) {
            // SRC: ChromeEngine2.c:294312 (DepthBias), 322253 (FUN_10244b60 D3DRS_ZBIAS 0x2f)
            const std::string v = ResolveConstOrLiteral(args[0], ctx.consts);
            try {
                activePassState.depth_bias = std::stoi(v);
            } catch (...) {
            }
        } else if (lowerHead == "emissivecolor" && allowPassState && args.size() >= 3) {
            // SRC: ChromeEngine2.c:294228 (EmissiveColor), 322330-322455 (FUN_10244ff0 SetColorGen)
            float* targetEmissive = curExtra ? curExtra->pass.emissive_color : outMat.emissive_color;
            bool& targetHasEmissive = curExtra ? curExtra->pass.has_emissive : outMat.has_emissive;
            targetEmissive[0] = std::clamp(ParseFloatSafe(ResolveConstOrLiteral(args[0], ctx.consts)), 0.0f, 1.0f);
            targetEmissive[1] = std::clamp(ParseFloatSafe(ResolveConstOrLiteral(args[1], ctx.consts)), 0.0f, 1.0f);
            targetEmissive[2] = std::clamp(ParseFloatSafe(ResolveConstOrLiteral(args[2], ctx.consts)), 0.0f, 1.0f);
            targetEmissive[3] = (args.size() >= 4)
                                    ? std::clamp(ParseFloatSafe(ResolveConstOrLiteral(args[3], ctx.consts), 1.0f), 0.0f, 1.0f)
                                    : 1.0f;
            targetHasEmissive = (targetEmissive[0] > 0.001f ||
                                 targetEmissive[1] > 0.001f ||
                                 targetEmissive[2] > 0.001f);
        } else if (lowerHead == "specularcolor" && allowPassState && args.size() >= 3) {
            // SRC: ChromeEngine2.c:294222-294225 (SpecularColor -> pass+0x29b), Data/materials/Templates/@SpecularMask.mtt:33
            float* targetSpec = curExtra ? curExtra->pass.specular_color : outMat.specular_color;
            bool& targetHasSpec = curExtra ? curExtra->pass.has_specular : outMat.has_specular;
            targetSpec[0] = std::clamp(ParseFloatSafe(ResolveConstOrLiteral(args[0], ctx.consts)), 0.0f, 1.0f);
            targetSpec[1] = std::clamp(ParseFloatSafe(ResolveConstOrLiteral(args[1], ctx.consts)), 0.0f, 1.0f);
            targetSpec[2] = std::clamp(ParseFloatSafe(ResolveConstOrLiteral(args[2], ctx.consts)), 0.0f, 1.0f);
            targetSpec[3] = (args.size() >= 4)
                                ? std::clamp(ParseFloatSafe(ResolveConstOrLiteral(args[3], ctx.consts), 1.0f), 0.0f, 1.0f)
                                : 1.0f;
            targetHasSpec = (targetSpec[0] > 0.001f || targetSpec[1] > 0.001f || targetSpec[2] > 0.001f);
        } else if (lowerHead == "specularpow" && allowPassState && !args.empty()) {
            // SRC: ChromeEngine2.c:294233-294241 (SpecularPow -> pass+0x2a3), Data/materials/Templates/@SpecularMask.mtt:35
            float& targetSpecPow = curExtra ? curExtra->pass.specular_power : outMat.specular_power;
            targetSpecPow = std::clamp(ParseFloatSafe(ResolveConstOrLiteral(args[0], ctx.consts), 40.0f), 0.0f, 254.0f);
        } else if (lowerHead == "depthfunc" && allowPassState) {
            if (!args.empty()) {
                const std::string fn = ToLowerAscii(ResolveConstOrLiteral(args[0], ctx.consts));
                if (fn == "always") {
                    activePassState.depth_test = false;
                }
                if (args.size() >= 2) {
                    const std::string w = ToLowerAscii(ResolveConstOrLiteral(args[1], ctx.consts));
                    activePassState.depth_write = ParseBoolFlag(w, activePassState.depth_write);
                }
            }
        } else if (lowerHead == "depthwrite" && allowPassState) {
            if (!args.empty()) {
                const std::string v = ToLowerAscii(ResolveConstOrLiteral(args[0], ctx.consts));
                activePassState.depth_write = ParseBoolFlag(v, activePassState.depth_write);
            }
        } else if (lowerHead == "nofog" && allowPassState) {
            activePassState.fog = FogMode::NoFog;
        } else if (lowerHead == "blackfog" && allowPassState) {
            activePassState.fog = FogMode::BlackFog;
        } else if (lowerHead == "surfaceflag" && !args.empty()) {
            const std::string v = ResolveConstOrLiteral(args[0], ctx.consts);
            const std::string lv = ToLowerAscii(v);
            // EFaceFlags.java / surface.def (ChromeEngine2.c:293118 ORs into +0x150)
            if (lv == "srf_flag_no_block_ray") {
                outMat.surface_flags |= 0x0001u;
            } else if (lv == "srf_flag_no_block_move") {
                outMat.surface_flags |= 0x0002u;
            } else if (lv == "srf_flag_see_through") {
                outMat.surface_flags |= 0x0004u;
            } else if (lv == "srf_flag_shoot_through") {
                outMat.surface_flags |= 0x0008u;
            } else {
                try {
                    outMat.surface_flags |= static_cast<uint16_t>(std::stoul(v, nullptr, 0));
                } catch (...) {
                }
            }
        } else if (lowerHead == "surfaceid" && !args.empty()) {
            const std::string v = ResolveConstOrLiteral(args[0], ctx.consts);
            try {
                outMat.surface_id = static_cast<uint16_t>(std::stoul(v, nullptr, 0));
            } catch (...) {
            }
        } else if (lowerHead == "image" && !args.empty() && (inAnyPassTmu || ctx.shader_count == 0)) {
            const std::string rawArgLower = ToLowerAscii(Trim(args[0]));
            const std::string tex = ResolveConstOrLiteral(args[0], ctx.consts);
            const bool isNonDetailAux =
                rawArgLower == "envmap" || rawArgLower == "noisetexture" ||
                rawArgLower == "bumpmap" || rawArgLower == "normalmap" ||
                rawArgLower == "masktexture" || rawArgLower == "specularmap" ||
                rawArgLower == "glowmap";
            if (!tex.empty()) {
                if (curExtra) {
                    if (curExtra->pass.diffuse_tex.empty()) {
                        curExtra->pass.diffuse_tex = tex;
                        curExtra->diffuse_tmu_index = activeTmuIndex;
                    } else if (curExtra->pass.detail_tex.empty() &&
                               ToLowerAscii(tex) != ToLowerAscii(curExtra->pass.diffuse_tex)) {
                        curExtra->pass.detail_tex = tex;
                        curExtra->detail_tmu_index = activeTmuIndex;
                    }
                } else if (!isNonDetailAux) {
                    if (outMat.diffuse_tex.empty()) {
                        outMat.diffuse_tex = tex;
                        ctx.diffuse_tmu_index = activeTmuIndex;
                    } else if (outMat.detail_tex.empty() && ToLowerAscii(tex) != ToLowerAscii(outMat.diffuse_tex)) {
                        outMat.detail_tex = tex;
                        ctx.detail_tmu_index = activeTmuIndex;
                    }
                }
            }
        } else if (lowerHead == "texture" && args.size() >= 2 && ctx.light_depth == 0) {
            const std::string stage = Trim(args[0]);
            const std::string tex = ResolveConstOrLiteral(args[1], ctx.consts);
            if (!tex.empty()) {
                std::string& dstDiffuse = curExtra ? curExtra->pass.diffuse_tex : outMat.diffuse_tex;
                std::string& dstDetail = curExtra ? curExtra->pass.detail_tex : outMat.detail_tex;
                if (stage == "0" && dstDiffuse.empty()) {
                    dstDiffuse = tex;
                } else if (stage == "1" && dstDetail.empty()) {
                    dstDetail = tex;
                }
            }
        }
    }

    return true;
}

} // namespace

bool LoadMaterialFile(const std::filesystem::path& matPath,
                      const std::filesystem::path& materialsDir,
                      RuntimeMaterialDesc& outMat,
                      std::string& outError) {
    outMat = RuntimeMaterialDesc{};
    outMat.name = matPath.filename().string();

    MaterialParseContext ctx{};
    if (!ParseMaterialRecursive(matPath, materialsDir, ctx, outMat, 0, outError)) {
        return false;
    }

    auto getConst = [&](const char* key) -> std::string {
        auto it = ctx.consts.find(key);
        return (it != ctx.consts.end()) ? it->second : std::string{};
    };

    const std::string tex1 = getConst("texture1");
    const std::string cmap = getConst("colormap");
    const std::string det = getConst("detailtexture");
    const std::string tex2 = getConst("texture2");
    const std::string envmap = getConst("envmap");

    if (!cmap.empty()) {
        outMat.colormap_tex = cmap;
    }
    // Only fall back to $TEXTURE1/$COLORMAP/$DETAILTEXTURE/$TEXTURE2 when explicit TMU Image(...) directives
    // did not already bind diffuse_tex/detail_tex (e.g. _Pulsowanie.mtt binds CH_T_Ekranik.png on TMU0 and $TEXTURE1 on TMU2).
    // SRC: ChromeEngine2.c:295915-296030 (Image per TMU), Data/Materials/Templates/_Pulsowanie.mtt:16-38
    if (outMat.diffuse_tex.empty()) {
        if (!tex1.empty()) {
            outMat.diffuse_tex = tex1;
        } else if (!cmap.empty()) {
            outMat.diffuse_tex = cmap;
        }
    }
    if (outMat.detail_tex.empty()) {
        if (!det.empty()) {
            outMat.detail_tex = det;
        } else if (!tex2.empty()) {
            outMat.detail_tex = tex2;
        }
    } else if (!envmap.empty() && ToLowerAscii(outMat.detail_tex) == ToLowerAscii(envmap)) {
        outMat.detail_tex.clear();
    }
    if (outMat.diffuse_tex.empty() && !ctx.tmu0_cubemap_tex.empty()) {
        // SRC: ChromeEngine2.c:296120-296185 (CubeMap on TMU0), Data/materials/common/Szyba A.mat:23
        outMat.diffuse_tex = ctx.tmu0_cubemap_tex;
    }
    if (outMat.diffuse_tex.empty() && !outMat.detail_tex.empty()) {
        outMat.diffuse_tex = outMat.detail_tex;
        outMat.detail_tex.clear();
    }

    const std::string cullConst = ToLowerAscii(getConst("culling"));
    if (cullConst == "none") outMat.state.cull = CullMode::None;
    else if (cullConst == "ccw") outMat.state.cull = CullMode::Front;
    else if (cullConst == "cw") outMat.state.cull = CullMode::Back;

    // Promote blended materials without explicit SortWeight into Translucent bucket
    if (outMat.state.blend != BlendMode::Opaque && outMat.state.bucket == SortBucket::Opaque) {
        outMat.state.bucket = SortBucket::Translucent;
    }
    if (outMat.state.bucket == SortBucket::Background) {
        outMat.state.depth_write = false;
    }

    // Sync legacy fields for backward compatibility
    if (outMat.state.cull == CullMode::None) outMat.cull_mode = MaterialCullMode::None;
    else if (outMat.state.cull == CullMode::Front) outMat.cull_mode = MaterialCullMode::CCW;
    else outMat.cull_mode = MaterialCullMode::CW;
    outMat.depth_write = outMat.state.depth_write;
    outMat.is_sky = (outMat.state.bucket == SortBucket::Background);
    // SRC: ChromeEngine2.c:294306-294309 (Lighting() |= 0x70000), 293306-293409 (Light(...) |= 1<<(t+16)),
    //      322255-322265 (D3DRS_LIGHTING == 0 -> unlit when no lightmap/vertex diffuse),
    //      295499-295545, Data/materials/Templates/@Glass1_CUBE.mtt:25, @Glass1.mtt:23
    outMat.has_lighting = ctx.has_lighting;
    outMat.has_pixel_shader = ctx.has_pixel_shader;
    outMat.light_type_mask = (ctx.shader_count > 0) ? ctx.shader_light_type_mask : 0x07u;
    const bool dx8UnlitNoLighting = (ctx.shader_count > 0) && !ctx.has_lighting && !outMat.uses_lightmap &&
                                    !ctx.has_stream_diffuse && !ctx.later_tmu_uses_diffuse;
    outMat.unlit = (ctx.tmu0_unlit_color_op && !ctx.later_tmu_uses_diffuse && !outMat.uses_lightmap) || dx8UnlitNoLighting;
    // SRC: ChromeEngine2.c:295499-295545 (ColorOp), 294845 (s_PixelShader),
    //      Data/materials/Templates/_Tex3_Rotate_NoLightmaps.mtt:37, Tex2_Lightmap_AlphaEnv&SI.psh:11
    outMat.detail_op = ctx.tmu1_detail_op;
    outMat.detail_additive = (ctx.tmu1_detail_op == DetailColorOp::Add);
    outMat.detail_mul_with_si = ctx.psh_mul_t0_t1;

    // Resolve per-TMU TexGen("planar") and TexMod for diffuse & detail TMUs (FUN_10243340 case 1, FUN_102454d0)
    // SRC: ChromeEngine2.c:295053-295092 (TexGen), 321318-321341 (FUN_10243340 case 1), 322469-322590 (FUN_102454d0),
    //      Data/materials/Templates/_PowierzchniaPozioma.mtt:18-29, _ColorMap.mtt:24, _Pulsowanie.mtt:32-33
    auto resolvePerTmuTexGenAndMod = [](int diffTmu, int detTmu, bool hasDetailTex,
                                        const bool planarArr[8], const RuntimeTexModDesc modArr[8],
                                        bool& outTmu0Planar, bool& outDetailPlanar,
                                        RuntimeTexModDesc& outTexMod, bool& outTexModOnDetail,
                                        RuntimeTexModDesc& outDetailTexMod) {
        const int d0 = (diffTmu >= 1 && diffTmu <= 8) ? diffTmu : 1;
        outTmu0Planar = planarArr[d0 - 1];
        const RuntimeTexModDesc tm0 = modArr[d0 - 1];

        outDetailPlanar = false;
        RuntimeTexModDesc tmDet{};
        if (hasDetailTex && detTmu >= 1 && detTmu <= 8) {
            outDetailPlanar = planarArr[detTmu - 1];
            tmDet = modArr[detTmu - 1];
        }

        if (tm0.AnyActive() && tmDet.AnyActive()) {
            outTexMod = tm0;
            outTexModOnDetail = false;
            outDetailTexMod = tmDet;
        } else if (tm0.AnyActive()) {
            outTexMod = tm0;
            outTexModOnDetail = false;
            outDetailTexMod = RuntimeTexModDesc{};
        } else if (tmDet.AnyActive()) {
            outTexMod = tmDet;
            outTexModOnDetail = true;
            outDetailTexMod = tmDet;
        } else {
            outTexMod = RuntimeTexModDesc{};
            outTexModOnDetail = false;
            outDetailTexMod = RuntimeTexModDesc{};
        }
    };

    resolvePerTmuTexGenAndMod(ctx.diffuse_tmu_index, ctx.detail_tmu_index, !outMat.detail_tex.empty(),
                              ctx.tmu_planar_texgen, ctx.tmu_tex_mod,
                              outMat.tmu0_planar_texgen, outMat.detail_planar_texgen,
                              outMat.tex_mod, outMat.tex_mod_on_detail, outMat.detail_tex_mod);

    // Reflection environment map + strength (TMU0 TexGen or TMU1 TexGen("reflection") + CubeMap + DiffuseColor.a = REF_STRENGTH)
    // SRC: ChromeEngine2.c:295053 (TexGen), 296120 (CubeMap), Data/materials/Templates/@Glass1_CUBEENV.mtt:30-40,
    //      Data/materials/vehicles/HueyGlass.mat:6-13, Data/materials/common/Szyba A.mat:20-26
    outMat.tmu0_env_texgen = ctx.tmu0_env_texgen;
    if (ctx.has_reflection_tmu) {
        std::string env = getConst("cubemap_front");
        if (env.empty()) env = getConst("cubemap_left");
        if (env.empty()) env = envmap;
        if (env.empty()) env = ctx.tmu1_cubemap_tex;
        if (!env.empty()) {
            outMat.env_tex = env;
            const std::string refStr = getConst("ref_strength");
            if (!refStr.empty()) {
                try {
                    outMat.ref_strength = std::clamp(std::stof(refStr), 0.0f, 1.0f);
                } catch (...) {
                    outMat.ref_strength = 0.0f;
                }
            }
        }
    }

    const std::string terrSize = getConst("terrainsize");
    if (!terrSize.empty()) {
        try {
            outMat.terrain_scale = std::stof(terrSize);
        } catch (...) {
            outMat.terrain_scale = 0.0f;
        }
    }

    // Finalize secondary passes #2..#4 (RE-039D, FUN_102486a0 RD3DSurface::DrawMultiPass: mat+0x10c[0..3])
    // SRC: ChromeEngine2.c:323909-324007 (FUN_102486a0), 322168-322326 (FUN_10244b60 SetPass)
    outMat.extra_passes.clear();
    outMat.extra_passes.reserve(ctx.extra_passes.size());
    for (auto& ep : ctx.extra_passes) {
        RuntimeMaterialPass p = std::move(ep.pass);
        p.state.cull = outMat.state.cull;
        p.state.bucket = outMat.state.bucket;
        if (p.state.blend != BlendMode::Opaque && p.state.bucket == SortBucket::Opaque) {
            p.state.bucket = SortBucket::Translucent;
        }
        if (p.state.bucket == SortBucket::Background) {
            p.state.depth_write = false;
        }
        p.cull_mode = outMat.cull_mode;
        p.has_lighting = ep.has_lighting;
        p.has_pixel_shader = ep.has_pixel_shader;
        p.light_type_mask = ep.has_lighting ? static_cast<uint8_t>(outMat.light_type_mask | 0x07u) : 0u;
        const bool epDx8UnlitNoLighting = !ep.has_lighting && !p.uses_lightmap &&
                                          !ep.has_stream_diffuse && !ep.later_tmu_uses_diffuse;
        p.unlit = (ep.tmu0_unlit_color_op && !ep.later_tmu_uses_diffuse && !p.uses_lightmap) || epDx8UnlitNoLighting;
        p.detail_op = ep.tmu1_detail_op;
        p.detail_additive = (ep.tmu1_detail_op == DetailColorOp::Add);
        p.detail_mul_with_si = ep.psh_mul_t0_t1;
        p.tmu0_env_texgen = ep.tmu0_env_texgen;
        resolvePerTmuTexGenAndMod(ep.diffuse_tmu_index, ep.detail_tmu_index, !p.detail_tex.empty(),
                                  ep.tmu_planar_texgen, ep.tmu_tex_mod,
                                  p.tmu0_planar_texgen, p.detail_planar_texgen,
                                  p.tex_mod, p.tex_mod_on_detail, p.detail_tex_mod);
        if (p.diffuse_tex.empty() && !ep.tmu0_cubemap_tex.empty()) {
            p.diffuse_tex = ep.tmu0_cubemap_tex;
        }

        if (ep.has_reflection_tmu) {
            std::string env = getConst("cubemap_front");
            if (env.empty()) env = getConst("cubemap_left");
            if (env.empty()) env = envmap;
            if (env.empty()) env = ep.tmu1_cubemap_tex;
            if (!env.empty()) {
                p.env_tex = env;
                const std::string refStr = getConst("ref_strength");
                if (!refStr.empty()) {
                    try {
                        p.ref_strength = std::clamp(std::stof(refStr), 0.0f, 1.0f);
                    } catch (...) {
                        p.ref_strength = 0.0f;
                    }
                }
            }
        }

        // Only secondary passes that bind a texture/lightmap or emit EmissiveColor produce visible output;
        // DX8 zero-color no-TMU dummy passes (e.g. @glass1_CUBEENV.mtt:60-112) must not draw white quads.
        p.has_visible_output = !p.diffuse_tex.empty() || !p.detail_tex.empty() ||
                               !p.env_tex.empty() || p.uses_lightmap || p.has_emissive;
        outMat.extra_passes.push_back(std::move(p));
    }

    return true;
}

void EvaluateMaterialUvTransform(const RuntimeTexModDesc& tm, float timeSec, float outUvTransform[4]) {
    // SRC: ChromeEngine2.c:295429 (TexMod), 296601-296725 (FUN_1022a590), 322610-322745 (FUN_102457c0)
    auto evalAxis = [&](const RuntimeTexModAxis& ax, float identityVal, bool wrapUnit) -> float {
        float val = identityVal;
        switch (ax.func) {
            case TexModWaveFunc::Const:
                val = ax.p0;
                break;
            case TexModWaveFunc::Linear:
                val = ax.p0 + ax.p1 * timeSec;
                if (wrapUnit && std::isfinite(val)) {
                    val = std::fmod(val, 1.0f);
                }
                break;
            case TexModWaveFunc::Sin:
                // SRC: ChromeEngine2.c:322662-322664 (FUN_102457c0: fsin(p1 * timeSec) * p2 + p0)
                val = ax.p0 + ax.p2 * std::sin(timeSec * ax.p1);
                break;
            case TexModWaveFunc::None:
            default:
                val = identityVal;
                break;
        }
        return std::isfinite(val) ? val : identityVal;
    };

    outUvTransform[0] = tm.has_translate ? evalAxis(tm.trans_u, 0.0f, true) : 0.0f;
    outUvTransform[1] = tm.has_translate ? evalAxis(tm.trans_v, 0.0f, true) : 0.0f;
    outUvTransform[2] = tm.has_scale ? evalAxis(tm.scale_u, 1.0f, false) : 1.0f;
    outUvTransform[3] = tm.has_scale ? evalAxis(tm.scale_v, 1.0f, false) : 1.0f;
    if (tm.translate_before_scale && tm.has_translate && tm.has_scale) {
        // SRC: ChromeEngine2.c:322592-322732 (FUN_102457c0): (uv + trans) * scale = uv * scale + trans * scale
        outUvTransform[0] *= outUvTransform[2];
        outUvTransform[1] *= outUvTransform[3];
    }
}

float EvaluateColorGenScalar(const RuntimeTexModAxis& cg, float timeSec) {
    // SRC: ChromeEngine2.c:294264-294303 (ColorGen), 322405-322460 (FUN_102452f0)
    float val = 1.0f;
    switch (cg.func) {
        case TexModWaveFunc::Const:
            val = cg.p0;
            break;
        case TexModWaveFunc::Linear:
            val = cg.p0 + cg.p1 * timeSec;
            break;
        case TexModWaveFunc::Sin:
            val = cg.p0 + cg.p2 * std::sin(timeSec * cg.p1);
            break;
        case TexModWaveFunc::None:
        default:
            return 1.0f;
    }
    if (!std::isfinite(val)) return 1.0f;
    return std::clamp(val, 0.0f, 1.0f);
}

std::filesystem::path ResolveChromeMaterialPath(const std::string& materialName,
                                                const std::filesystem::path& dataDir) {
    if (materialName.empty()) {
        return {};
    }
    namespace fs = std::filesystem;
    const fs::path matRoot = dataDir / "materials";
    if (!fs::exists(matRoot)) {
        return {};
    }

    // Build per-root lowercase filename -> full path cache once
    static std::string cachedRoot;
    static std::unordered_map<std::string, fs::path> materialIndex;
    const std::string rootKey = ToLowerAscii(matRoot.lexically_normal().string());
    if (cachedRoot != rootKey) {
        cachedRoot = rootKey;
        materialIndex.clear();
        std::error_code ec;
        for (const auto& entry : fs::recursive_directory_iterator(matRoot, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const std::string fname = ToLowerAscii(entry.path().filename().string());
            if (materialIndex.find(fname) == materialIndex.end()) {
                materialIndex.emplace(fname, entry.path());
            }
        }
    }

    std::string clean = materialName;
    std::replace(clean.begin(), clean.end(), '\\', '/');
    const fs::path direct = matRoot / clean;
    if (fs::exists(direct) && fs::is_regular_file(direct)) {
        return direct;
    }

    const std::string lowerFile = ToLowerAscii(fs::path(clean).filename().string());
    if (auto it = materialIndex.find(lowerFile); it != materialIndex.end()) {
        return it->second;
    }
    return {};
}

std::filesystem::path ResolveChromeTexturePath(const std::string& textureName,
                                               const std::filesystem::path& dataDir,
                                               const std::string& levelName) {
    if (textureName.empty()) {
        return {};
    }

    namespace fs = std::filesystem;
    std::string cleanName = textureName;
    std::replace(cleanName.begin(), cleanName.end(), '\\', '/');

    std::vector<fs::path> searchRoots;
    if (!levelName.empty()) {
        searchRoots.push_back(dataDir / "Levels" / levelName / "textures");
        searchRoots.push_back(dataDir / "Levels" / levelName);
    }
    searchRoots.push_back(dataDir / "textures");
    searchRoots.push_back(dataDir / "materials");
    searchRoots.push_back(dataDir);

    const fs::path baseName(cleanName);
    const fs::path filenameOnly = baseName.filename();

    auto tryWithExtensions = [](const fs::path& p) -> fs::path {
        if (fs::exists(p) && fs::is_regular_file(p)) {
            return p;
        }
        fs::path asTex = p;
        asTex.replace_extension(".tex");
        if (fs::exists(asTex) && fs::is_regular_file(asTex)) {
            return asTex;
        }
        fs::path asPng = p;
        asPng.replace_extension(".png");
        if (fs::exists(asPng) && fs::is_regular_file(asPng)) {
            return asPng;
        }
        if (!p.has_extension()) {
            fs::path pTex = fs::path(p.string() + ".tex");
            if (fs::exists(pTex) && fs::is_regular_file(pTex)) return pTex;
            fs::path pPng = fs::path(p.string() + ".png");
            if (fs::exists(pPng) && fs::is_regular_file(pPng)) return pPng;
        }
        return {};
    };

    for (const auto& root : searchRoots) {
        if (auto found = tryWithExtensions(root / baseName); !found.empty()) {
            return found;
        }
        if (filenameOnly != baseName) {
            if (auto found = tryWithExtensions(root / filenameOnly); !found.empty()) {
                return found;
            }
        }
    }

    // Persistent global index per dataDir (built once, avoids rescanning Data/textures on every FX lookup)
    static std::string cachedGlobalDataDir;
    static std::unordered_map<std::string, fs::path> globalTexStemIndex;
    const std::string dataDirKey = ToLowerAscii(dataDir.lexically_normal().string());
    if (cachedGlobalDataDir != dataDirKey) {
        cachedGlobalDataDir = dataDirKey;
        globalTexStemIndex.clear();
        std::error_code ec;
        for (const auto& dir : {dataDir / "textures", dataDir / "materials"}) {
            if (!fs::exists(dir, ec)) continue;
            for (const auto& entry : fs::recursive_directory_iterator(dir, ec)) {
                if (!entry.is_regular_file(ec)) continue;
                const std::string ext = ToLowerAscii(entry.path().extension().string());
                if (ext != ".tex" && ext != ".png" && ext != ".jpg" && ext != ".tga") continue;
                const std::string fname = ToLowerAscii(entry.path().filename().string());
                const std::string stem = ToLowerAscii(entry.path().stem().string());
                if (globalTexStemIndex.find(fname) == globalTexStemIndex.end()) {
                    globalTexStemIndex.emplace(fname, entry.path());
                }
                if (globalTexStemIndex.find(stem) == globalTexStemIndex.end() || ext == ".tex") {
                    globalTexStemIndex[stem] = entry.path();
                }
            }
        }
    }

    const std::string lowerFile = ToLowerAscii(filenameOnly.string());
    const std::string lowerStem = ToLowerAscii(filenameOnly.stem().string());

    if (!levelName.empty()) {
        static std::string cachedLevelKey;
        static std::unordered_map<std::string, fs::path> levelTexStemIndex;
        const std::string levelKey = ToLowerAscii((dataDir / "Levels" / levelName).lexically_normal().string());
        if (cachedLevelKey != levelKey) {
            cachedLevelKey = levelKey;
            levelTexStemIndex.clear();
            std::error_code ec;
            const fs::path levelDir = dataDir / "Levels" / levelName;
            if (fs::exists(levelDir, ec)) {
                for (const auto& entry : fs::recursive_directory_iterator(levelDir, ec)) {
                    if (!entry.is_regular_file(ec)) continue;
                    const std::string ext = ToLowerAscii(entry.path().extension().string());
                    if (ext != ".tex" && ext != ".png" && ext != ".jpg" && ext != ".tga") continue;
                    const std::string fname = ToLowerAscii(entry.path().filename().string());
                    const std::string stem = ToLowerAscii(entry.path().stem().string());
                    if (levelTexStemIndex.find(fname) == levelTexStemIndex.end()) {
                        levelTexStemIndex.emplace(fname, entry.path());
                    }
                    if (levelTexStemIndex.find(stem) == levelTexStemIndex.end() || ext == ".tex") {
                        levelTexStemIndex[stem] = entry.path();
                    }
                }
            }
        }
        if (auto it = levelTexStemIndex.find(lowerFile); it != levelTexStemIndex.end()) {
            return it->second;
        }
        if (auto it = levelTexStemIndex.find(lowerStem); it != levelTexStemIndex.end()) {
            return it->second;
        }
    }

    if (auto it = globalTexStemIndex.find(lowerFile); it != globalTexStemIndex.end()) {
        return it->second;
    }
    if (auto it = globalTexStemIndex.find(lowerStem); it != globalTexStemIndex.end()) {
        return it->second;
    }

    return {};
}

} // namespace chrome::renderer
