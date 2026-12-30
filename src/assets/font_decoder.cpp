#include "assets/font_decoder.h"

#include "core/diagnostics.h"
#include "script/script_parser.h"

#include <cstring>
#include <fstream>

namespace chrome::assets {
namespace {

bool ParseFontMappingNodes(const std::vector<chrome::script::RuntimeScriptNode>& nodes,
                           std::vector<RuntimeFontMappingBlock>& outBlocks,
                           std::string& outError) {
    outBlocks.clear();
    for (const auto& node : nodes) {
        if (!node.NameEquals("Font")) {
            continue;
        }
        if (node.params.size() != 1 || node.params[0].type != chrome::script::ScriptParamType::String) {
            outError = "FontMapping.scr: Font() expects 1 string parameter";
            return false;
        }

        RuntimeFontMappingBlock block;
        block.fontName = node.params[0].AsString();

        for (const auto& child : node.children) {
            const bool isLeft = child.NameEquals("MapL");
            const bool isRight = child.NameEquals("MapR");
            if (!isLeft && !isRight) {
                continue;
            }
            if (child.params.size() != 2 ||
                child.params[0].type != chrome::script::ScriptParamType::String ||
                child.params[1].type != chrome::script::ScriptParamType::Int) {
                outError = "FontMapping.scr: MapL/MapR expects (string, int)";
                return false;
            }
            const std::string& charStr = child.params[0].AsString();
            if (charStr.empty()) {
                outError = "FontMapping.scr: MapL/MapR character string cannot be empty";
                return false;
            }

            RuntimeFontCharMappingEntry entry;
            entry.ch = static_cast<uint8_t>(charStr[0]);
            entry.isLeft = isLeft;
            entry.deltaPx = child.params[1].AsInt();
            block.entries.push_back(entry);
        }

        outBlocks.push_back(std::move(block));
    }
    return true;
}

} // namespace

bool LoadFntFile(const std::filesystem::path& path, RuntimeBitmapFont& outFont, std::string& outError) {
    outFont = RuntimeBitmapFont{};

    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in.is_open()) {
        outError = "Failed to open FNT file: " + path.string();
        return false;
    }

    const std::streamsize fileSize = in.tellg();
    if (fileSize < static_cast<std::streamsize>(sizeof(DiskFontHeader))) {
        outError = "FNT file truncated (smaller than DiskFontHeader): " + path.string();
        return false;
    }

    in.seekg(0, std::ios::beg);
    DiskFontHeader header{};
    if (!in.read(reinterpret_cast<char*>(&header), sizeof(DiskFontHeader))) {
        outError = "Failed to read DiskFontHeader from: " + path.string();
        return false;
    }

    if (header.textureWidth <= 0 || header.textureHeight <= 0 || header.fontHeight <= 0) {
        outError = "Invalid FNT dimensions in: " + path.string();
        return false;
    }

    const size_t nameLen = strnlen(header.fontName, sizeof(header.fontName));
    outFont.fontName.assign(header.fontName, nameLen);
    outFont.textureWidth = static_cast<uint32_t>(header.textureWidth);
    outFont.textureHeight = static_cast<uint32_t>(header.textureHeight);
    outFont.fontHeight = static_cast<uint32_t>(header.fontHeight);
    outFont.hasPixelData = (header.hasPixelData != 0);

    for (size_t i = 0; i < 256; ++i) {
        const DiskFontGlyph& src = header.glyphs[i];
        RuntimeFontGlyph& dst = outFont.glyphs[i];
        dst.width = src.width;
        dst.u1 = src.u1;
        dst.v1 = src.v1;
        dst.u2 = src.u2;
        dst.v2 = src.v2;
        dst.mapL = 0;
        dst.mapR = 0;
        dst.origU1 = src.u1;
        dst.origU2 = src.u2;
    }

    const size_t remainingBytes = static_cast<size_t>(fileSize) - sizeof(DiskFontHeader);
    if (outFont.hasPixelData) {
        const size_t expectedPixelBytes =
            static_cast<size_t>(outFont.textureWidth) * outFont.textureHeight * 4u;
        if (remainingBytes < expectedPixelBytes) {
            outError = "FNT pixel buffer truncated in: " + path.string() +
                       " (expected " + std::to_string(expectedPixelBytes) +
                       " B, got " + std::to_string(remainingBytes) + " B)";
            return false;
        }

        std::vector<uint8_t> rawBgra(expectedPixelBytes);
        if (!in.read(reinterpret_cast<char*>(rawBgra.data()), static_cast<std::streamsize>(expectedPixelBytes))) {
            outError = "Failed to read FNT pixel data from: " + path.string();
            return false;
        }

        // Disk pixels are 32-bit Windows DIBSection [B, G, R, A]; convert to RGBA8888 [R, G, B, A].
        outFont.rgbaPixels.resize(expectedPixelBytes);
        for (size_t i = 0; i < expectedPixelBytes; i += 4) {
            outFont.rgbaPixels[i + 0] = rawBgra[i + 2]; // R
            outFont.rgbaPixels[i + 1] = rawBgra[i + 1]; // G
            outFont.rgbaPixels[i + 2] = rawBgra[i + 0]; // B
            outFont.rgbaPixels[i + 3] = rawBgra[i + 3]; // A
        }
    }

    return true;
}

bool LoadFontMappingScript(const std::filesystem::path& path,
                           std::vector<RuntimeFontMappingBlock>& outBlocks,
                           std::string& outError) {
    chrome::script::RuntimeScriptParser parser;
    std::vector<chrome::script::RuntimeScriptNode> nodes;
    if (!parser.ParseFile(path, nodes, outError)) {
        return false;
    }
    return ParseFontMappingNodes(nodes, outBlocks, outError);
}

bool ParseFontMappingScriptString(std::string_view content,
                                  const std::filesystem::path& virtualPath,
                                  std::vector<RuntimeFontMappingBlock>& outBlocks,
                                  std::string& outError) {
    chrome::script::RuntimeScriptParser parser;
    std::vector<chrome::script::RuntimeScriptNode> nodes;
    if (!parser.ParseString(content, virtualPath, nodes, outError)) {
        return false;
    }
    return ParseFontMappingNodes(nodes, outBlocks, outError);
}

void ApplyFontCharMapping(RuntimeBitmapFont& font, uint8_t ch, bool isLeft, int32_t deltaPx) {
    CHROME_VERIFY(font.textureWidth > 0, "ApplyFontCharMapping requires textureWidth > 0");
    RuntimeFontGlyph& g = font.glyphs[ch];
    const float invTexWidth = 1.0f / static_cast<float>(font.textureWidth);

    if (isLeft) {
        if (g.mapL != 0) {
            g.u1 = g.origU1;
        }
        g.width += (g.mapL - deltaPx);
        g.mapL = deltaPx;
        g.u1 += static_cast<float>(deltaPx) * invTexWidth;
    } else {
        if (g.mapR != 0) {
            g.u2 = g.origU2;
        }
        g.width += (deltaPx - g.mapR);
        g.mapR = deltaPx;
        g.u2 += static_cast<float>(deltaPx) * invTexWidth;
    }
}

void ApplyFontMappingBlock(RuntimeBitmapFont& font, const RuntimeFontMappingBlock& block) {
    for (const auto& entry : block.entries) {
        ApplyFontCharMapping(font, entry.ch, entry.isLeft, entry.deltaPx);
    }
}

void ForceFontCharacterWidth(RuntimeBitmapFont& font, uint8_t ch, int32_t width) {
    font.glyphs[ch].width = width;
}

} // namespace chrome::assets
