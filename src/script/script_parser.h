#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace chrome::script {

enum class ScriptParamType : uint8_t {
    Int = 0,
    Float = 1,
    String = 2,
};

struct RuntimeScriptParam {
    ScriptParamType type = ScriptParamType::Int;
    std::variant<int32_t, float, std::string> value = int32_t{0};

    int32_t AsInt() const;
    float AsFloat() const;
    const std::string& AsString() const;
};

struct RuntimeScriptNode {
    std::string name; // stored lowercase for case-insensitive matching
    std::vector<RuntimeScriptParam> params;
    std::vector<RuntimeScriptNode> children;

    bool NameEquals(std::string_view other) const;
};

struct ScriptCommandSignature {
    std::vector<ScriptParamType> paramTypes;
};

class RuntimeScriptParser {
public:
    bool ParseFile(const std::filesystem::path& path,
                   std::vector<RuntimeScriptNode>& outNodes,
                   std::string& outError);

    bool ParseString(std::string_view content,
                     const std::filesystem::path& virtualPath,
                     std::vector<RuntimeScriptNode>& outNodes,
                     std::string& outError);

private:
    struct ParseContext {
        std::filesystem::path baseDir;
        std::filesystem::path filePath;
        std::string buffer;
        size_t pos = 0;
        int32_t line = 1;
        uint32_t reserved_214 = 0; // TODO(RE): Verify CScriptParser+0x214
    };

    using ScopeMap = std::unordered_map<std::string, std::vector<ScriptCommandSignature>>;

    bool ParseInternal(ParseContext& ctx,
                       std::vector<RuntimeScriptNode>& outNodes,
                       std::string& outError,
                       bool stopAtClosingBrace,
                       int includeDepth);

    bool ParseDirective(ParseContext& ctx,
                        std::vector<RuntimeScriptNode>& outNodes,
                        std::string& outError,
                        int includeDepth);

    bool ParseConstantDef(ParseContext& ctx, std::string& outError);

    bool ParseCommandCall(ParseContext& ctx,
                          std::vector<RuntimeScriptNode>& outNodes,
                          std::string& outError,
                          int includeDepth);

    bool ParseParamValue(ParseContext& ctx,
                         ScriptParamType expectedType,
                         RuntimeScriptParam& outParam,
                         std::string& outError);

    bool ParseIntValue(ParseContext& ctx, int32_t& outVal, std::string& outError);
    bool ParseFloatValue(ParseContext& ctx, float& outVal, std::string& outError);
    bool ParseStringValue(ParseContext& ctx, std::string& outVal, std::string& outError);

    bool SkipWhitespaceAndComments(ParseContext& ctx, std::string& outError);
    std::string ReadIdentifier(ParseContext& ctx);
    char Peek(const ParseContext& ctx, size_t offset = 0) const;
    char Advance(ParseContext& ctx);
    bool IsEof(const ParseContext& ctx) const;

    const std::vector<ScriptCommandSignature>* FindCommandSignatures(const std::string& lowerName) const;
    static std::string FormatError(const ParseContext& ctx, std::string_view message);
    static std::string ToLowerAscii(std::string_view text);
    static bool ParseTypeChar(char c, ScriptParamType& outType);

    std::unordered_map<std::string, RuntimeScriptParam> consts_;
    std::vector<ScopeMap> commandScopes_;
};

} // namespace chrome::script
