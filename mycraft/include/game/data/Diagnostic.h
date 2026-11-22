#pragma once
#include <cstdint>
#include <string>

namespace game::data {

enum class Severity : std::uint8_t { Info, Warning, Error };

struct Diagnostic {
    Severity severity = Severity::Error;
    std::string source;  // 文件名，或 "blocks/stone" 这类逻辑位置
    std::string message;
};

inline const char* ToString(Severity s) {
    switch (s) {
        case Severity::Info:
            return "info";
        case Severity::Warning:
            return "warning";
        case Severity::Error:
            return "error";
    }
    return "unknown";
}

}  // namespace game::data