#pragma once

#include "keel/arena.h"
#include "keel/regex/regex.h"
#include "keel/small_array.h"
#include "keel/utf8.h"

namespace keel::regex::detail {

inline constexpr u32 kUnboundedCount = 0xFFFFFFFFu;
inline constexpr u32 kMaxParenDepth = 128u;
inline constexpr u32 kMaxBytecodeOps = 65536u;
inline constexpr u32 kMaxCaptures = 255u;
inline constexpr usize kMaxExecutionSteps = 1000000u;

inline constexpr u8 kFlagIgnoreCase = 1u;
inline constexpr u8 kFlagDotAll = 1u;
inline constexpr u8 kFlagMultiline = 1u;
inline constexpr u8 kFlagBackward = 2u;

[[nodiscard]] inline Allocator *resolve_alloc(Allocator *alloc) noexcept {
    return alloc ? alloc : default_allocator();
}

[[nodiscard]] inline bool is_word_byte(char c) noexcept {
    return is_ascii_alnum(c) || c == '_';
}

[[nodiscard]] constexpr bool is_line_terminator(char c) noexcept {
    return c == '\n' || c == '\r';
}

enum class AstKind : u8 {
    Empty = 0u, Char, Any, Class, AnchorStart, AnchorEnd,
    WordBoundary, NotWordBoundary, Backref, NamedBackref, Concat, Alt, Group, Assert, Repeat,
};

struct CharBitmap {
    u64 words[4]{};

    constexpr void set(u8 byte) noexcept {
        words[byte >> 6u] |= (u64{1u} << (byte & 63u));
    }

    void set_folded(char c, bool ignore_case) noexcept {
        set(as<u8>(c));
        if (ignore_case) {
            if (is_ascii_upper(c)) {
                set(as<u8>(to_ascii_lower(c)));
            } else if (is_ascii_lower(c)) {
                set(as<u8>(to_ascii_upper(c)));
            }
        }
    }

    void set_range_folded(u8 lo, u8 hi, bool ignore_case) noexcept {
        for (u32 b = as<u32>(lo); b <= as<u32>(hi); ++b) {
            set_folded(as<char>(b), ignore_case);
        }
    }

    [[nodiscard]] constexpr bool test(u8 byte) const noexcept {
        return ((words[byte >> 6u] >> (byte & 63u)) & 1u) != 0u;
    }

    void negate() noexcept {
        for (usize i = 0u; i < 4u; ++i) {
            words[i] = ~words[i];
        }
    }

    void merge(const CharBitmap &other) noexcept {
        for (usize i = 0u; i < 4u; ++i) {
            words[i] |= other.words[i];
        }
    }
};

enum class AssertKind : u8 {
    LookaheadPos = 0u,
    LookaheadNeg,
    LookbehindPos,
    LookbehindNeg,
};

struct AstNode {
    AstKind kind = AstKind::Empty;
    char ch = '\0';
    bool greedy = true;
    AssertKind assert_kind = AssertKind::LookaheadPos;
    u32 index = 0u;
    u32 min_count = 0u;
    u32 max_count = 0u;
    u32 first_cap = 0u;
    u32 last_cap = 0u;
    AstNode *child = nullptr;
    AstNode **items = nullptr;
    usize item_count = 0u;
};

void apply_shorthand(CharBitmap &bm, char code) noexcept;
[[nodiscard]] bool emit_program_ast(Program &prog, const AstNode *root, Arena &scratch);

struct AssertMeta {
    AssertKind kind = AssertKind::LookaheadPos;
    u32 body_pc = 0u;
    u32 after_pc = 0u;
};

struct LoopMeta {
    u32 min_count = 0u;
    u32 max_count = 0u;
    u32 body_pc = 0u;
    u32 after_pc = 0u;
    u32 first_cap = 0u;
    u32 last_cap = 0u;
    bool greedy = true;
};

enum class Op : u8 {
    Match = 0u,
    AssertEnd,
    Char,
    Any,
    Class,
    AnchorStart,
    AnchorEnd,
    WordBoundary,
    NotWordBoundary,
    Backref,
    Jump,
    Split,
    SaveStart,
    SaveEnd,
    ResetCaptures,
    LoopInit,
    LoopCheck,
    LoopBodyEnter,
    LoopStep,
    AssertBegin,
};

struct Instr {
    Op op = Op::Match;
    u8 flag = 0u;
    char ch = '\0';
    u32 arg0 = 0u;
    u32 arg1 = 0u;
};

struct Program {
    RegexOptions opts{};
    usize capture_count = 0u;
    bool anchored_start = false;
    Array<Instr> code;
    Array<CharBitmap> classes;
    Array<LoopMeta> loops;
    Array<AssertMeta> asserts;
    Array<NamedGroup> named_groups;

    explicit Program(Allocator *alloc) noexcept
        : code(alloc),
          classes(alloc),
          loops(alloc),
          asserts(alloc),
          named_groups(alloc) {}
};

[[nodiscard]] Result<UniquePtr<Program>, RegexError> compile_program(
    StringRef pattern,
    RegexOptions opts,
    Allocator *alloc) noexcept;

[[nodiscard]] bool exec_at(
    const Program &prog,
    StringRef text,
    usize start_pos,
    MutArrayRef<CaptureSpan> out_caps,
    Arena &scratch_arena,
    bool &hit_limit) noexcept;

[[nodiscard]] bool find_next_match(
    const Program &prog,
    StringRef text,
    usize from_pos,
    MutArrayRef<CaptureSpan> out_caps,
    Arena &scratch_arena) noexcept;

} // namespace keel::regex::detail
