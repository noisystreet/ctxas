#include "ctxas/check/arch.hpp"

namespace ctxas {

std::vector<Diagnostic> check_arch(const std::vector<Token>& tokens, const std::string& want) {
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].text != ".target") {
            continue;
        }
        if (i + 1 >= tokens.size()) {
            return {{tokens[i].line, ".target 后面缺少架构（形如 sm_89）"}};
        }
        const std::string& got = tokens[i + 1].text;
        if (!want.empty() && got != want) {
            return {{tokens[i].line, "产物的编译目标 " + got + " 与 --arch=" + want + " 不一致"}};
        }
        return {};
    }
    return {{0, "缺少 .target 指令（无法确定目标架构）"}};
}

}  // namespace ctxas
