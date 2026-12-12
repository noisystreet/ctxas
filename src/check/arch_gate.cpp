#include "ctxas/check/arch_gate.hpp"

#include <array>
#include <string>

#include "ctxas/ptx/statement.hpp"

namespace ctxas {
namespace {

struct Gate {
    const char* prefix;
    int min_sm;
};

// 13 条，全部经 ptxas 实测（同族变体已交叉确认：`atom.global.{max,min}.{u64,s64}` 同档、
// `cp.async.{ca,cg,commit_group,wait_group}` 同档、`vote.sync.*` / `shfl.sync.*` 同档、
// `wmma.load.{a,b,c}` 同档）。数据在 `spike/feature-gates/gates.txt`。
constexpr std::array<Gate, 13> kGates = {{
    {"shf.l.wrap", 32},
    {"shf.r.wrap", 32},
    {"atom.global.max.u64", 32},
    {"atom.global.max.s64", 32},
    {"atom.global.min.u64", 32},
    {"atom.global.min.s64", 32},
    {"atom.global.add.f64", 60},
    {"cp.async", 80},
    {"activemask", 30},
    {"vote.sync", 30},
    {"shfl.sync", 30},
    {"ld.global.nc", 32},
    {"wmma", 70},
}};

bool starts_with(const std::string& text, const char* prefix) {
    return text.rfind(prefix, 0) == 0;
}

// `sm_80` -> 80，`sm_89a` -> 89。不是 `sm_NN` 形态返回 -1（缺 `.target` 由 R2 负责报）。
int parse_sm(const std::string& text) {
    if (text.rfind("sm_", 0) != 0) {
        return -1;
    }
    int value = 0;
    for (std::size_t i = 3; i < text.size(); ++i) {
        const char c = text[i];
        if (c < '0' || c > '9') {
            break;
        }
        value = value * 10 + (c - '0');
    }
    return value > 0 ? value : -1;
}

int target_sm(const std::vector<Token>& tokens) {
    for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
        if (tokens[i].text == ".target") {
            return parse_sm(tokens[i + 1].text);
        }
    }
    return -1;
}

const Gate* gate_of(const std::string& text) {
    for (const Gate& gate : kGates) {
        if (starts_with(text, gate.prefix)) {
            return &gate;
        }
    }
    return nullptr;
}

}  // namespace

std::vector<Diagnostic> check_arch_gates(const std::vector<Token>& tokens) {
    const int target = target_sm(tokens);
    if (target < 0) {
        return {};
    }
    std::vector<Diagnostic> out;
    for (const std::size_t i : instruction_positions(tokens)) {
        const Gate* gate = gate_of(tokens[i].text);
        if (gate == nullptr || gate->min_sm <= target) {
            continue;
        }
        out.push_back({tokens[i].line, tokens[i].text + " 需要 .target sm_" +
                                           std::to_string(gate->min_sm) +
                                           " 或更高，而产物声明的是 sm_" + std::to_string(target)});
    }
    return out;
}

}  // namespace ctxas
