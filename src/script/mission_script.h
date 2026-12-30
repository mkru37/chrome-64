#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace chrome::script {

// x64 counterpart of ChromeEngine2.dll GameObject::EvaluateExpression / GetVariableValue / SetVariableValue (RE-023).
// Evaluates integer mission expressions and assignments (:=, ||, &&, ==, !=, <, >, <=, >=, +, -, *, /, !, unary -/+).
class RuntimeMissionScript {
public:
    RuntimeMissionScript() = default;

    void Clear();

    // Evaluates one or more semicolon-separated statements/expressions.
    // Returns the integer result of the final statement (0 on empty/parse error).
    int32_t Evaluate(std::string_view expression);

    int32_t GetVariable(std::string_view name) const;
    int32_t GetVariableType(std::string_view name) const;
    void SetVariable(std::string_view name, int32_t value);
    // SRC: ChromeEngine2.c:70656-70835 (FUN_100969f0/FUN_10096ae0: CExpressionVariableManager stores type +0x24 and value +0x04)
    void SetVariableWithType(std::string_view name, int32_t value, int32_t varType);
    bool HasVariable(std::string_view name) const;

    const std::unordered_map<std::string, int32_t>& Variables() const { return variables_; }

private:
    std::unordered_map<std::string, int32_t> variables_;
    std::unordered_map<std::string, int32_t> variableTypes_;
};

} // namespace chrome::script
