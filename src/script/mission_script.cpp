#include "script/mission_script.h"

#include <cctype>
#include <cstdlib>

namespace chrome::script {

namespace {

class ExprParser {
public:
    ExprParser(std::string_view src, std::unordered_map<std::string, int32_t>& vars)
        : src_(src), vars_(vars) {}

    int32_t ParseProgram() {
        int32_t result = 0;
        SkipWhitespace();
        while (!AtEnd()) {
            result = ParseStatement();
            SkipWhitespace();
            if (!AtEnd() && Peek() == ';') {
                Advance();
                SkipWhitespace();
            } else {
                break;
            }
        }
        return result;
    }

private:
    bool AtEnd() const { return pos_ >= src_.size(); }
    char Peek(size_t offset = 0) const {
        return (pos_ + offset < src_.size()) ? src_[pos_ + offset] : '\0';
    }
    char Advance() { return AtEnd() ? '\0' : src_[pos_++]; }

    void SkipWhitespace() {
        while (!AtEnd() && std::isspace(static_cast<unsigned char>(Peek()))) {
            ++pos_;
        }
    }

    static bool IsIdentStart(char c) {
        return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
    }

    static bool IsIdentChar(char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
    }

    bool Match(std::string_view tok) {
        SkipWhitespace();
        if (pos_ + tok.size() > src_.size()) return false;
        if (src_.substr(pos_, tok.size()) != tok) return false;
        pos_ += tok.size();
        return true;
    }

    int32_t ParseStatement() {
        SkipWhitespace();
        const size_t saved = pos_;
        if (IsIdentStart(Peek())) {
            std::string ident = ReadIdentifier();
            SkipWhitespace();
            if (Peek() == ':' && Peek(1) == '=') {
                pos_ += 2;
                const int32_t rhs = ParseStatement();
                vars_[ident] = rhs;
                return rhs;
            }
        }
        pos_ = saved;
        return ParseLogicalOr();
    }

    int32_t ParseLogicalOr() {
        int32_t lhs = ParseLogicalAnd();
        while (Match("||")) {
            const int32_t rhs = ParseLogicalAnd();
            lhs = (lhs != 0 || rhs != 0) ? 1 : 0;
        }
        return lhs;
    }

    int32_t ParseLogicalAnd() {
        int32_t lhs = ParseEquality();
        while (Match("&&")) {
            const int32_t rhs = ParseEquality();
            lhs = (lhs != 0 && rhs != 0) ? 1 : 0;
        }
        return lhs;
    }

    int32_t ParseEquality() {
        int32_t lhs = ParseRelational();
        while (true) {
            if (Match("==")) {
                const int32_t rhs = ParseRelational();
                lhs = (lhs == rhs) ? 1 : 0;
            } else if (Match("!=")) {
                const int32_t rhs = ParseRelational();
                lhs = (lhs != rhs) ? 1 : 0;
            } else {
                break;
            }
        }
        return lhs;
    }

    int32_t ParseRelational() {
        int32_t lhs = ParseAdditive();
        while (true) {
            if (Match("<=")) {
                const int32_t rhs = ParseAdditive();
                lhs = (lhs <= rhs) ? 1 : 0;
            } else if (Match(">=")) {
                const int32_t rhs = ParseAdditive();
                lhs = (lhs >= rhs) ? 1 : 0;
            } else if (Match("<")) {
                const int32_t rhs = ParseAdditive();
                lhs = (lhs < rhs) ? 1 : 0;
            } else if (Match(">")) {
                const int32_t rhs = ParseAdditive();
                lhs = (lhs > rhs) ? 1 : 0;
            } else {
                break;
            }
        }
        return lhs;
    }

    int32_t ParseAdditive() {
        int32_t lhs = ParseMultiplicative();
        while (true) {
            if (Match("+")) {
                lhs += ParseMultiplicative();
            } else if (Match("-")) {
                lhs -= ParseMultiplicative();
            } else {
                break;
            }
        }
        return lhs;
    }

    int32_t ParseMultiplicative() {
        int32_t lhs = ParseUnary();
        while (true) {
            if (Match("*")) {
                lhs *= ParseUnary();
            } else if (Match("/")) {
                const int32_t rhs = ParseUnary();
                lhs = (rhs != 0) ? (lhs / rhs) : 0;
            } else {
                break;
            }
        }
        return lhs;
    }

    int32_t ParseUnary() {
        SkipWhitespace();
        if (Match("!")) {
            return (ParseUnary() == 0) ? 1 : 0;
        }
        if (Match("-")) {
            return -ParseUnary();
        }
        if (Match("+")) {
            return ParseUnary();
        }
        return ParsePrimary();
    }

    int32_t ParsePrimary() {
        SkipWhitespace();
        if (AtEnd()) return 0;

        if (Peek() == '(') {
            Advance();
            const int32_t val = ParseStatement();
            Match(")");
            return val;
        }

        if (std::isdigit(static_cast<unsigned char>(Peek()))) {
            const size_t start = pos_;
            while (!AtEnd() && std::isdigit(static_cast<unsigned char>(Peek()))) {
                Advance();
            }
            const std::string numStr(src_.substr(start, pos_ - start));
            return static_cast<int32_t>(std::strtol(numStr.c_str(), nullptr, 10));
        }

        if (IsIdentStart(Peek())) {
            const std::string ident = ReadIdentifier();
            auto it = vars_.find(ident);
            return (it != vars_.end()) ? it->second : 0;
        }

        // Skip unrecognized token to avoid infinite loop
        Advance();
        return 0;
    }

    std::string ReadIdentifier() {
        const size_t start = pos_;
        while (!AtEnd() && IsIdentChar(Peek())) {
            Advance();
        }
        return std::string(src_.substr(start, pos_ - start));
    }

    std::string_view src_;
    std::unordered_map<std::string, int32_t>& vars_;
    size_t pos_ = 0;
};

} // namespace

void RuntimeMissionScript::Clear() {
    variables_.clear();
    variableTypes_.clear();
}

int32_t RuntimeMissionScript::Evaluate(std::string_view expression) {
    if (expression.empty()) return 0;
    ExprParser parser(expression, variables_);
    return parser.ParseProgram();
}

int32_t RuntimeMissionScript::GetVariable(std::string_view name) const {
    auto it = variables_.find(std::string(name));
    return (it != variables_.end()) ? it->second : 0;
}

int32_t RuntimeMissionScript::GetVariableType(std::string_view name) const {
    // SRC: ChromeEngine2.c:70656-70720 (FUN_100969f0: CExpressionVariable+0x24 type)
    auto it = variableTypes_.find(std::string(name));
    return (it != variableTypes_.end()) ? it->second : 0;
}

void RuntimeMissionScript::SetVariable(std::string_view name, int32_t value) {
    variables_[std::string(name)] = value;
}

void RuntimeMissionScript::SetVariableWithType(std::string_view name, int32_t value, int32_t varType) {
    // SRC: ChromeEngine2.c:70656-70835 (FUN_100969f0/FUN_10096ae0: CExpressionVariableManager+0x24/+0x04)
    const std::string key(name);
    variables_[key] = value;
    variableTypes_[key] = varType;
}

bool RuntimeMissionScript::HasVariable(std::string_view name) const {
    return variables_.find(std::string(name)) != variables_.end();
}

} // namespace chrome::script
