#pragma once

#include "keel/array.h"
#include "keel/core.h"
#include "keel/memory.h"
#include "keel/optional.h"
#include "keel/ref.h"
#include "keel/result.h"
#include "keel/smart_ptr.h"
#include "keel/string.h"

namespace keel::regex {

/// Compilation and execution flags for `Regex`.
struct RegexOptions {
    bool ignore_case = false;
    bool multiline = false;
    bool dot_all = false;
    bool free_spacing = false;
    bool no_empty_match = false;
};

/// Options controlling replacement behavior in `Regex::replace`.
struct ReplaceOptions {
    bool once = false;
    bool matlab_mode = false;
    bool preserve_case = false;
    usize nth_occurrence = 0u; ///< 0 = all matches (unless `once`); k >= 1 = replace only the k-th match.
};

/// Error categories reported when compiling a regular expression pattern.
enum class RegexErrorCode : u8 {
    Ok = 0u,
    UnexpectedEnd,
    UnmatchedParen,
    UnmatchedBracket,
    UnmatchedBrace,
    InvalidEscape,
    InvalidQuantifier,
    InvalidRange,
    InvalidGroup,
    InvalidBackref,
    ComplexityLimit,
};

/// Diagnostic payload carried in `keel::Result<Regex, RegexError>`.
struct [[nodiscard]] RegexError {
    RegexErrorCode code = RegexErrorCode::Ok;
    usize offset = 0u;

    [[nodiscard]] constexpr bool is_ok() const noexcept { return code == RegexErrorCode::Ok; }
    [[nodiscard]] constexpr bool is_err() const noexcept { return code != RegexErrorCode::Ok; }
    [[nodiscard]] explicit constexpr operator bool() const noexcept { return is_ok(); }
    [[nodiscard]] constexpr bool operator==(const RegexError &) const noexcept = default;
};

/// Human-readable static message for a `RegexErrorCode`.
[[nodiscard]] StringRef error_message(RegexErrorCode code) noexcept;

/// Byte range `[start, end)` of a full match or capture group inside the input text.
struct CaptureSpan {
    usize start = 0u;
    usize end = 0u;
    bool matched = false;

    [[nodiscard]] constexpr usize length() const noexcept { return matched ? (end - start) : 0u; }
    [[nodiscard]] constexpr bool operator==(const CaptureSpan &) const noexcept = default;
};

/// Mapping from a named capture group `(?<name>...)` to its 1-based capture index.
struct NamedGroup {
    String name;
    usize group_index = 0u;

    NamedGroup() noexcept = default;
    NamedGroup(String group_name, usize index) noexcept
        : name(keel::move(group_name)), group_index(index) {}

    NamedGroup(const NamedGroup &) = delete;
    NamedGroup &operator=(const NamedGroup &) = delete;
    NamedGroup(NamedGroup &&) noexcept = default;
    NamedGroup &operator=(NamedGroup &&) noexcept = default;

    [[nodiscard]] NamedGroup clone(Allocator *alloc = nullptr) const {
        return NamedGroup{name.clone(alloc), group_index};
    }
};

/// Match result containing the full match span and all capture group spans (`captures[0] == full`).
struct RegexMatch {
    CaptureSpan full{};
    Array<CaptureSpan> captures;

    RegexMatch() noexcept = default;
    explicit RegexMatch(Allocator *alloc) noexcept : captures(alloc) {}
    RegexMatch(CaptureSpan full_span, Array<CaptureSpan> caps) noexcept
        : full(full_span), captures(keel::move(caps)) {}

    RegexMatch(const RegexMatch &) = delete;
    RegexMatch &operator=(const RegexMatch &) = delete;
    RegexMatch(RegexMatch &&) noexcept = default;
    RegexMatch &operator=(RegexMatch &&) noexcept = default;

    [[nodiscard]] RegexMatch clone(Allocator *alloc = nullptr) const {
        return RegexMatch{full, captures.clone(alloc)};
    }
};

namespace detail {
struct Program;
} // namespace detail

/// Compiled, allocator-aware ECMAScript-compatible regular expression engine.
class KEEL_LIFETIME_OWNER Regex {
public:
    Regex() noexcept = default;
    ~Regex() noexcept;

    Regex(const Regex &) = delete;
    Regex &operator=(const Regex &) = delete;
    Regex(Regex &&) noexcept;
    Regex &operator=(Regex &&) noexcept;

    /// Compile `pattern` with `opts`, returning `RegexError` on invalid syntax.
    [[nodiscard]] static Result<Regex, RegexError> compile(
        StringRef pattern,
        RegexOptions opts = {},
        Allocator *alloc = default_allocator()) noexcept;

    /// Returns true if this `Regex` holds a compiled program.
    [[nodiscard]] bool is_valid() const noexcept { return m_prog != nullptr; }
    [[nodiscard]] explicit operator bool() const noexcept { return is_valid(); }

    /// Number of capturing groups (excluding group 0).
    [[nodiscard]] usize capture_count() const noexcept;

    /// Named capture groups (`(?<name>...)`) in pattern order.
    [[nodiscard]] ArrayRef<NamedGroup> named_groups() const noexcept;

    /// Returns true if the pattern matches anywhere in `text`.
    [[nodiscard]] bool is_match(StringRef text) const noexcept;

    /// Finds the leftmost match in `text` starting at or after `start_pos`.
    [[nodiscard]] Optional<RegexMatch> find(
        StringRef text,
        usize start_pos = 0u,
        Allocator *alloc = default_allocator()) const;

    /// Finds all non-overlapping matches in `text`.
    [[nodiscard]] Array<RegexMatch> find_all(
        StringRef text,
        Allocator *alloc = default_allocator()) const;

    /// Splits `text` around pattern matches (`once = true` splits at the first match only).
    [[nodiscard]] Array<StringRef> split(
        StringRef text,
        bool once = false,
        Allocator *alloc = default_allocator()) const;

    /// Replaces pattern matches in `text` using ECMAScript `replacement` template (`$&`, `$1..$99`, `$<name>`, `` $` ``, `$'`, `$$`).
    [[nodiscard]] String replace(
        StringRef text,
        StringRef replacement,
        bool once = false,
        Allocator *alloc = default_allocator()) const;

    /// Replaces pattern matches in `text` using explicit `ReplaceOptions`.
    [[nodiscard]] String replace(
        StringRef text,
        StringRef replacement,
        ReplaceOptions opts,
        Allocator *alloc = default_allocator()) const;

private:
    explicit Regex(UniquePtr<detail::Program> prog) noexcept;

    UniquePtr<detail::Program> m_prog;
};

/// Escapes all regular expression metacharacters in `literal`.
[[nodiscard]] String escape(StringRef literal, Allocator *alloc = default_allocator());

/// Converts a shell-style wildcard (`*`, `?`) pattern into a regular expression string.
[[nodiscard]] String wildcard_to_regex(StringRef pattern, Allocator *alloc = default_allocator());

} // namespace keel::regex
