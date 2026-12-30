#include "script/script_parser.h"
#include "core/diagnostics.h"

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>

namespace chrome::script {

namespace {

constexpr int kMaxIncludeDepth = 32;

bool IsIdentStart(char c) {
    const unsigned char uc = static_cast<unsigned char>(c);
    return std::isalpha(uc) != 0 || uc == '_';
}

bool IsIdentChar(char c) {
    const unsigned char uc = static_cast<unsigned char>(c);
    return std::isalnum(uc) != 0 || uc == '_';
}

} // namespace

int32_t RuntimeScriptParam::AsInt() const {
    CHROME_VERIFY(type == ScriptParamType::Int, "RuntimeScriptParam is not Int");
    return std::get<int32_t>(value);
}

float RuntimeScriptParam::AsFloat() const {
    CHROME_VERIFY(type == ScriptParamType::Float, "RuntimeScriptParam is not Float");
    return std::get<float>(value);
}

const std::string& RuntimeScriptParam::AsString() const {
    CHROME_VERIFY(type == ScriptParamType::String, "RuntimeScriptParam is not String");
    return std::get<std::string>(value);
}

bool RuntimeScriptNode::NameEquals(std::string_view other) const {
    if (name.size() != other.size()) {
        return false;
    }
    for (size_t i = 0; i < name.size(); ++i) {
        const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(name[i])));
        const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(other[i])));
        if (a != b) {
            return false;
        }
    }
    return true;
}

std::string RuntimeScriptParser::ToLowerAscii(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (char c : text) {
        result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return result;
}

bool RuntimeScriptParser::ParseTypeChar(char c, ScriptParamType& outType) {
    switch (c) {
        case 'i':
        case 'I':
        case 'n':
        case 'N':
            outType = ScriptParamType::Int;
            return true;
        case 'f':
        case 'F':
            outType = ScriptParamType::Float;
            return true;
        case 's':
        case 'S':
            outType = ScriptParamType::String;
            return true;
        default:
            return false;
    }
}

std::string RuntimeScriptParser::FormatError(const ParseContext& ctx, std::string_view message) {
    std::ostringstream oss;
    oss << ctx.filePath.string() << "(" << ctx.line << "): " << message;
    return oss.str();
}

char RuntimeScriptParser::Peek(const ParseContext& ctx, size_t offset) const {
    if (ctx.pos + offset >= ctx.buffer.size()) {
        return '\0';
    }
    return ctx.buffer[ctx.pos + offset];
}

char RuntimeScriptParser::Advance(ParseContext& ctx) {
    if (ctx.pos >= ctx.buffer.size()) {
        return '\0';
    }
    const char c = ctx.buffer[ctx.pos++];
    if (c == '\n') {
        ++ctx.line;
    } else if (c == '\r' && Peek(ctx) != '\n') {
        ++ctx.line;
    }
    return c;
}

bool RuntimeScriptParser::IsEof(const ParseContext& ctx) const {
    return ctx.pos >= ctx.buffer.size();
}

bool RuntimeScriptParser::SkipWhitespaceAndComments(ParseContext& ctx, std::string& outError) {
    while (!IsEof(ctx)) {
        const char c = Peek(ctx);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            Advance(ctx);
            continue;
        }
        if (c == '/' && Peek(ctx, 1) == '/') {
            Advance(ctx);
            Advance(ctx);
            while (!IsEof(ctx) && Peek(ctx) != '\n' && Peek(ctx) != '\r') {
                Advance(ctx);
            }
            continue;
        }
        if (c == '/' && Peek(ctx, 1) == '*') {
            Advance(ctx);
            Advance(ctx);
            bool closed = false;
            while (!IsEof(ctx)) {
                if (Peek(ctx) == '*' && Peek(ctx, 1) == '/') {
                    Advance(ctx);
                    Advance(ctx);
                    closed = true;
                    break;
                }
                Advance(ctx);
            }
            if (!closed) {
                outError = FormatError(ctx, "Unterminated block comment");
                return false;
            }
            continue;
        }
        break;
    }
    return true;
}

std::string RuntimeScriptParser::ReadIdentifier(ParseContext& ctx) {
    std::string ident;
    while (!IsEof(ctx) && IsIdentChar(Peek(ctx))) {
        ident.push_back(Advance(ctx));
    }
    return ident;
}

const std::vector<ScriptCommandSignature>* RuntimeScriptParser::FindCommandSignatures(
    const std::string& lowerName) const {
    for (auto it = commandScopes_.rbegin(); it != commandScopes_.rend(); ++it) {
        auto found = it->find(lowerName);
        if (found != it->end()) {
            return &found->second;
        }
    }
    return nullptr;
}

bool RuntimeScriptParser::ParseFile(const std::filesystem::path& path,
                                    std::vector<RuntimeScriptNode>& outNodes,
                                    std::string& outError) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        outError = "Failed to open script file: " + path.string();
        return false;
    }

    std::ostringstream ss;
    ss << file.rdbuf();
    return ParseString(ss.str(), path, outNodes, outError);
}

bool RuntimeScriptParser::ParseString(std::string_view content,
                                      const std::filesystem::path& virtualPath,
                                      std::vector<RuntimeScriptNode>& outNodes,
                                      std::string& outError) {
    outNodes.clear();
    outError.clear();
    consts_.clear();
    commandScopes_.clear();
    commandScopes_.emplace_back(); // global scope

    ParseContext ctx;
    ctx.filePath = virtualPath;
    ctx.baseDir = virtualPath.has_parent_path() ? virtualPath.parent_path() : std::filesystem::path{};
    ctx.buffer.assign(content);
    ctx.pos = 0;
    ctx.line = 1;

    return ParseInternal(ctx, outNodes, outError, false, 0);
}

bool RuntimeScriptParser::ParseInternal(ParseContext& ctx,
                                        std::vector<RuntimeScriptNode>& outNodes,
                                        std::string& outError,
                                        bool stopAtClosingBrace,
                                        int includeDepth) {
    while (true) {
        if (!SkipWhitespaceAndComments(ctx, outError)) {
            return false;
        }
        if (IsEof(ctx)) {
            if (stopAtClosingBrace) {
                outError = FormatError(ctx, "Unexpected end of file, expected '}'");
                return false;
            }
            return true;
        }

        const char c = Peek(ctx);
        if (c == '}') {
            if (stopAtClosingBrace) {
                return true;
            }
            outError = FormatError(ctx, "Unexpected '}'");
            return false;
        }
        if (c == ';') {
            outError = FormatError(ctx, "its not c++");
            return false;
        }
        if (c == '!') {
            if (!ParseDirective(ctx, outNodes, outError, includeDepth)) {
                return false;
            }
            continue;
        }
        if (c == '$') {
            if (!ParseConstantDef(ctx, outError)) {
                return false;
            }
            continue;
        }
        if (IsIdentStart(c)) {
            if (!ParseCommandCall(ctx, outNodes, outError, includeDepth)) {
                return false;
            }
            continue;
        }

        outError = FormatError(ctx, std::string("Unexpected character: '") + c + "'");
        return false;
    }
}

bool RuntimeScriptParser::ParseDirective(ParseContext& ctx,
                                         std::vector<RuntimeScriptNode>& outNodes,
                                         std::string& outError,
                                         int includeDepth) {
    Advance(ctx); // consume '!'
    if (!SkipWhitespaceAndComments(ctx, outError)) {
        return false;
    }

    const std::string rawName = ReadIdentifier(ctx);
    if (rawName.empty()) {
        outError = FormatError(ctx, "Expected directive or command name after '!'");
        return false;
    }
    const std::string lowerName = ToLowerAscii(rawName);

    if (!SkipWhitespaceAndComments(ctx, outError)) {
        return false;
    }
    if (Peek(ctx) != '(') {
        outError = FormatError(ctx, "Expected '(' after '!" + rawName + "'");
        return false;
    }
    Advance(ctx); // consume '('

    if (lowerName == "include") {
        if (includeDepth >= kMaxIncludeDepth) {
            outError = FormatError(ctx, "Maximum !include recursion depth exceeded");
            return false;
        }

        std::string includeRelPath;
        if (!ParseStringValue(ctx, includeRelPath, outError)) {
            return false;
        }
        if (!SkipWhitespaceAndComments(ctx, outError)) {
            return false;
        }
        if (Peek(ctx) != ')') {
            outError = FormatError(ctx, "Expected ')' after !include path");
            return false;
        }
        Advance(ctx); // consume ')'

        std::filesystem::path resolvedPath;
        if (!includeRelPath.empty() && (includeRelPath[0] == '/' || includeRelPath[0] == '\\')) {
            std::string trimmed = includeRelPath;
            while (!trimmed.empty() && (trimmed[0] == '/' || trimmed[0] == '\\')) {
                trimmed.erase(0, 1);
            }
            // Chrome .scr !include("/levels/...") and !include("/films/...") are relative to Data/
            std::filesystem::path dataRoot = ctx.baseDir;
            for (std::filesystem::path cur = ctx.baseDir; !cur.empty(); ) {
                if (ToLowerAscii(cur.filename().string()) == "data") {
                    dataRoot = cur;
                    break;
                }
                const auto parent = cur.parent_path();
                if (parent == cur) break;
                cur = parent;
            }
            std::error_code ec;
            resolvedPath = dataRoot.empty() ? std::filesystem::path(trimmed) : (dataRoot / trimmed);
            if (!std::filesystem::exists(resolvedPath, ec) && !ctx.baseDir.empty()) {
                const auto alt = ctx.baseDir / trimmed;
                if (std::filesystem::exists(alt, ec)) {
                    resolvedPath = alt;
                }
            }
        } else {
            resolvedPath = ctx.baseDir.empty()
                               ? std::filesystem::path(includeRelPath)
                               : (ctx.baseDir / includeRelPath);
        }

        std::ifstream incFile(resolvedPath, std::ios::binary);
        if (!incFile.is_open()) {
            outError = FormatError(ctx, "Failed to open !include file: " + resolvedPath.string());
            return false;
        }
        std::ostringstream ss;
        ss << incFile.rdbuf();

        ParseContext incCtx;
        incCtx.filePath = resolvedPath;
        incCtx.baseDir = resolvedPath.has_parent_path() ? resolvedPath.parent_path() : ctx.baseDir;
        incCtx.buffer = ss.str();
        if (incCtx.buffer.size() >= 3 &&
            static_cast<unsigned char>(incCtx.buffer[0]) == 0xEF &&
            static_cast<unsigned char>(incCtx.buffer[1]) == 0xBB &&
            static_cast<unsigned char>(incCtx.buffer[2]) == 0xBF) {
            incCtx.buffer.erase(0, 3);
        }
        incCtx.pos = 0;
        incCtx.line = 1;

        return ParseInternal(incCtx, outNodes, outError, false, includeDepth + 1);
    }

    // Command signature declaration: !CmdName(type1, type2, ...)
    ScriptCommandSignature sig;
    if (!SkipWhitespaceAndComments(ctx, outError)) {
        return false;
    }

    if (Peek(ctx) == ')') {
        Advance(ctx); // empty parameter list
    } else {
        while (true) {
            if (!SkipWhitespaceAndComments(ctx, outError)) {
                return false;
            }
            const std::string typeToken = ReadIdentifier(ctx);
            ScriptParamType paramType = ScriptParamType::Int;
            if (typeToken.size() != 1 || !ParseTypeChar(typeToken[0], paramType)) {
                outError = FormatError(ctx, "Invalid parameter type '" + typeToken + "' in declaration of '!" + rawName + "'");
                return false;
            }
            sig.paramTypes.push_back(paramType);

            if (!SkipWhitespaceAndComments(ctx, outError)) {
                return false;
            }
            if (Peek(ctx) == ',') {
                Advance(ctx);
                continue;
            }
            if (Peek(ctx) == ')') {
                Advance(ctx);
                break;
            }
            outError = FormatError(ctx, "Expected ',' or ')' in declaration of '!" + rawName + "'");
            return false;
        }
    }

    commandScopes_.back()[lowerName].push_back(std::move(sig));
    return true;
}

bool RuntimeScriptParser::ParseConstantDef(ParseContext& ctx, std::string& outError) {
    Advance(ctx); // consume '$'
    const std::string rawName = ReadIdentifier(ctx);
    if (rawName.empty()) {
        outError = FormatError(ctx, "Expected constant name after '$'");
        return false;
    }
    const std::string lowerName = ToLowerAscii(rawName);

    if (!SkipWhitespaceAndComments(ctx, outError)) {
        return false;
    }
    if (Peek(ctx) != '(') {
        outError = FormatError(ctx, "Expected '(' after constant '$" + rawName + "'");
        return false;
    }
    Advance(ctx); // consume '('

    if (!SkipWhitespaceAndComments(ctx, outError)) {
        return false;
    }
    const std::string typeToken = ReadIdentifier(ctx);
    ScriptParamType paramType = ScriptParamType::Int;
    if (typeToken.size() != 1 || !ParseTypeChar(typeToken[0], paramType)) {
        outError = FormatError(ctx, "Invalid constant type '" + typeToken + "' for '$" + rawName + "'");
        return false;
    }

    if (!SkipWhitespaceAndComments(ctx, outError)) {
        return false;
    }
    if (Peek(ctx) != ',') {
        outError = FormatError(ctx, "Expected ',' after type in constant '$" + rawName + "'");
        return false;
    }
    Advance(ctx); // consume ','

    RuntimeScriptParam param;
    if (!ParseParamValue(ctx, paramType, param, outError)) {
        return false;
    }

    if (!SkipWhitespaceAndComments(ctx, outError)) {
        return false;
    }
    if (Peek(ctx) != ')') {
        outError = FormatError(ctx, "Expected ')' after value in constant '$" + rawName + "'");
        return false;
    }
    Advance(ctx); // consume ')'

    consts_[lowerName] = std::move(param);
    return true;
}

bool RuntimeScriptParser::ParseCommandCall(ParseContext& ctx,
                                           std::vector<RuntimeScriptNode>& outNodes,
                                           std::string& outError,
                                           int includeDepth) {
    const std::string rawName = ReadIdentifier(ctx);
    const std::string lowerName = ToLowerAscii(rawName);

    const auto* sigs = FindCommandSignatures(lowerName);
    if (!sigs || sigs->empty()) {
        outError = FormatError(ctx, "Unknown command '" + rawName + "'");
        return false;
    }

    if (!SkipWhitespaceAndComments(ctx, outError)) {
        return false;
    }
    if (Peek(ctx) != '(') {
        outError = FormatError(ctx, "Expected '(' after command '" + rawName + "'");
        return false;
    }
    Advance(ctx); // consume '('

    RuntimeScriptNode node;
    node.name = lowerName;

    const size_t savedPos = ctx.pos;
    const int32_t savedLine = ctx.line;
    std::string lastSigError;
    bool matched = false;

    for (const auto& sig : *sigs) {
        ctx.pos = savedPos;
        ctx.line = savedLine;
        node.params.clear();
        std::string sigError;
        bool ok = true;

        if (!SkipWhitespaceAndComments(ctx, sigError)) {
            lastSigError = std::move(sigError);
            continue;
        }

        if (sig.paramTypes.empty()) {
            if (Peek(ctx) != ')') {
                sigError = FormatError(ctx, "Expected ')' for zero-argument command '" + rawName + "'");
                ok = false;
            } else {
                Advance(ctx);
            }
        } else {
            for (size_t i = 0; i < sig.paramTypes.size(); ++i) {
                RuntimeScriptParam param;
                if (!ParseParamValue(ctx, sig.paramTypes[i], param, sigError)) {
                    ok = false;
                    break;
                }
                node.params.push_back(std::move(param));

                if (!SkipWhitespaceAndComments(ctx, sigError)) {
                    ok = false;
                    break;
                }
                if (i + 1 < sig.paramTypes.size()) {
                    if (Peek(ctx) != ',') {
                        sigError = FormatError(ctx, "Expected ',' between arguments of '" + rawName + "'");
                        ok = false;
                        break;
                    }
                    Advance(ctx);
                } else {
                    if (Peek(ctx) != ')') {
                        sigError = FormatError(ctx, "Expected ')' after arguments of '" + rawName + "'");
                        ok = false;
                        break;
                    }
                    Advance(ctx);
                }
            }
        }

        if (ok) {
            matched = true;
            break;
        }
        lastSigError = std::move(sigError);
    }

    if (!matched) {
        outError = lastSigError.empty()
                       ? FormatError(ctx, "No matching signature for command '" + rawName + "'")
                       : lastSigError;
        return false;
    }

    if (!SkipWhitespaceAndComments(ctx, outError)) {
        return false;
    }

    if (Peek(ctx) == ';') {
        outError = FormatError(ctx, "its not c++");
        return false;
    }

    if (Peek(ctx) == '{') {
        Advance(ctx); // consume '{'
        commandScopes_.emplace_back(); // block-scoped !Cmd declarations
        const bool blockOk = ParseInternal(ctx, node.children, outError, true, includeDepth);
        commandScopes_.pop_back();
        if (!blockOk) {
            return false;
        }
        if (Peek(ctx) != '}') {
            outError = FormatError(ctx, "Expected '}' to close block of '" + rawName + "'");
            return false;
        }
        Advance(ctx); // consume '}'
    }

    outNodes.push_back(std::move(node));
    return true;
}

bool RuntimeScriptParser::ParseParamValue(ParseContext& ctx,
                                          ScriptParamType expectedType,
                                          RuntimeScriptParam& outParam,
                                          std::string& outError) {
    outParam.type = expectedType;
    switch (expectedType) {
        case ScriptParamType::Int: {
            int32_t v = 0;
            if (!ParseIntValue(ctx, v, outError)) {
                return false;
            }
            outParam.value = v;
            return true;
        }
        case ScriptParamType::Float: {
            float v = 0.0f;
            if (!ParseFloatValue(ctx, v, outError)) {
                return false;
            }
            outParam.value = v;
            return true;
        }
        case ScriptParamType::String: {
            std::string v;
            if (!ParseStringValue(ctx, v, outError)) {
                return false;
            }
            outParam.value = std::move(v);
            return true;
        }
    }
    return false;
}

bool RuntimeScriptParser::ParseIntValue(ParseContext& ctx, int32_t& outVal, std::string& outError) {
    if (!SkipWhitespaceAndComments(ctx, outError)) {
        return false;
    }

    const char c = Peek(ctx);
    if (c == '$' || IsIdentStart(c)) {
        if (c == '$') {
            Advance(ctx);
        }
        const std::string ident = ReadIdentifier(ctx);
        const std::string lower = ToLowerAscii(ident);
        auto it = consts_.find(lower);
        if (it == consts_.end()) {
            outError = FormatError(ctx, "Undefined constant '" + ident + "'");
            return false;
        }
        if (it->second.type != ScriptParamType::Int) {
            outError = FormatError(ctx, "Constant '" + ident + "' is not of type Int");
            return false;
        }
        outVal = it->second.AsInt();
        return true;
    }

    bool negative = false;
    if (c == '-') {
        negative = true;
        Advance(ctx);
        if (!SkipWhitespaceAndComments(ctx, outError)) {
            return false;
        }
    } else if (c == '+') {
        Advance(ctx);
    }

    if (!std::isdigit(static_cast<unsigned char>(Peek(ctx)))) {
        outError = FormatError(ctx, "Expected integer literal");
        return false;
    }

    int64_t accum = 0;
    while (!IsEof(ctx) && std::isdigit(static_cast<unsigned char>(Peek(ctx)))) {
        const int digit = Advance(ctx) - '0';
        accum = accum * 10 + digit;
        if (accum > static_cast<int64_t>(std::numeric_limits<int32_t>::max()) + 1) {
            outError = FormatError(ctx, "Integer literal overflow");
            return false;
        }
    }

    const int64_t signedVal = negative ? -accum : accum;
    if (signedVal < std::numeric_limits<int32_t>::min() || signedVal > std::numeric_limits<int32_t>::max()) {
        outError = FormatError(ctx, "Integer literal out of int32 range");
        return false;
    }
    outVal = static_cast<int32_t>(signedVal);
    return true;
}

bool RuntimeScriptParser::ParseFloatValue(ParseContext& ctx, float& outVal, std::string& outError) {
    if (!SkipWhitespaceAndComments(ctx, outError)) {
        return false;
    }

    const char c = Peek(ctx);
    if (c == '$' || IsIdentStart(c)) {
        if (c == '$') {
            Advance(ctx);
        }
        const std::string ident = ReadIdentifier(ctx);
        const std::string lower = ToLowerAscii(ident);
        auto it = consts_.find(lower);
        if (it == consts_.end()) {
            outError = FormatError(ctx, "Undefined constant '" + ident + "'");
            return false;
        }
        if (it->second.type != ScriptParamType::Float) {
            outError = FormatError(ctx, "Constant '" + ident + "' is not of type Float");
            return false;
        }
        outVal = it->second.AsFloat();
        return true;
    }

    const char* startPtr = ctx.buffer.c_str() + ctx.pos;
    char* endPtr = nullptr;
    errno = 0;
    const float parsed = std::strtof(startPtr, &endPtr);
    if (endPtr == startPtr || errno == ERANGE) {
        outError = FormatError(ctx, "Expected float literal");
        return false;
    }

    ctx.pos = static_cast<size_t>(endPtr - ctx.buffer.c_str());
    if (Peek(ctx) == 'f' || Peek(ctx) == 'F') {
        Advance(ctx);
    }
    outVal = parsed;
    return true;
}

bool RuntimeScriptParser::ParseStringValue(ParseContext& ctx, std::string& outVal, std::string& outError) {
    if (!SkipWhitespaceAndComments(ctx, outError)) {
        return false;
    }

    const char c = Peek(ctx);
    if (c == '$' || IsIdentStart(c)) {
        if (c == '$') {
            Advance(ctx);
        }
        const std::string ident = ReadIdentifier(ctx);
        const std::string lower = ToLowerAscii(ident);
        auto it = consts_.find(lower);
        if (it == consts_.end()) {
            outError = FormatError(ctx, "Undefined constant '" + ident + "'");
            return false;
        }
        if (it->second.type != ScriptParamType::String) {
            outError = FormatError(ctx, "Constant '" + ident + "' is not of type String");
            return false;
        }
        outVal = it->second.AsString();
        return true;
    }

    if (c != '"') {
        // Original Chrome .scr files occasionally contain corrupted unquoted numeric tokens in string args
        // (e.g. Data/Menu/ChromeControlsMenu.scr:454: Font(3.58307e-038)). Consume token gracefully.
        if (std::isdigit(static_cast<unsigned char>(c)) || c == '-' || c == '+' || c == '.') {
            std::string raw;
            while (!IsEof(ctx)) {
                const char ch = Peek(ctx);
                if (ch == ',' || ch == ')' || ch == '\r' || ch == '\n' ||
                    std::isspace(static_cast<unsigned char>(ch))) {
                    break;
                }
                raw.push_back(Advance(ctx));
            }
            outVal = std::move(raw);
            return true;
        }
        outError = FormatError(ctx, "Expected string literal");
        return false;
    }
    Advance(ctx); // consume opening '"'

    std::string result;
    while (!IsEof(ctx)) {
        const char ch = Advance(ctx);
        if (ch == '"') {
            outVal = std::move(result);
            return true;
        }
        if (ch == '\\') {
            if (IsEof(ctx)) {
                outError = FormatError(ctx, "Unterminated escape sequence in string literal");
                return false;
            }
            const char esc = Advance(ctx);
            if (esc == 'n') {
                result.append("\r\n");
            } else if (esc == 't') {
                result.push_back('\t');
            } else if (esc == '\r') {
                if (Peek(ctx) == '\n') {
                    Advance(ctx);
                }
            } else if (esc == '\n') {
                // line continuation
            } else {
                result.push_back(esc);
            }
            continue;
        }
        result.push_back(ch);
    }

    outError = FormatError(ctx, "Unterminated string literal");
    return false;
}

} // namespace chrome::script
