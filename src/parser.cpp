#include "regex_internal.hpp"

namespace keel::regex::detail {

namespace {

[[nodiscard]] u32 sat_add_len(u32 a, u32 b) noexcept {
    if (a == kUnboundedCount || b == kUnboundedCount) return kUnboundedCount;
    const u64 sum = as<u64>(a) + as<u64>(b);
    return (sum >= as<u64>(kUnboundedCount)) ? kUnboundedCount : as<u32>(sum);
}

[[nodiscard]] u32 sat_mul_len(u32 a, u32 b) noexcept {
    if (a == 0u || b == 0u) return 0u;
    if (a == kUnboundedCount || b == kUnboundedCount) return kUnboundedCount;
    const u64 prod = as<u64>(a) * as<u64>(b);
    return (prod >= as<u64>(kUnboundedCount)) ? kUnboundedCount : as<u32>(prod);
}

[[nodiscard]] u8 hex_val(char c) noexcept {
    if (c >= '0' && c <= '9') return as<u8>(c - '0');
    if (c >= 'a' && c <= 'f') return as<u8>(c - 'a' + 10);
    return as<u8>(c - 'A' + 10);
}

struct Parser {
    StringRef pat;
    RegexOptions opts{};
    Arena &ast_arena;
    Program &prog;
    Allocator *prog_alloc = nullptr;
    usize pos = 0u;
    u32 groups_seen = 0u;
    RegexError err{};
    u32 shorthand_ids[6]{kUnboundedCount, kUnboundedCount, kUnboundedCount,
                         kUnboundedCount, kUnboundedCount, kUnboundedCount};

    Parser(StringRef p, RegexOptions o, Arena &aa, Program &pr, Allocator *pa) noexcept
        : pat(p), opts(o), ast_arena(aa), prog(pr), prog_alloc(pa) {}

    [[nodiscard]] bool has_error() const noexcept { return err.is_err(); }
    void fail(RegexErrorCode code, usize off) noexcept { if (!err.is_err()) err = RegexError{code, off}; }
    void fail_brace(usize off) noexcept {
        const usize close = pat.find('}', pos);
        fail((close == kInvalidIndex) ? RegexErrorCode::UnmatchedBrace : RegexErrorCode::InvalidQuantifier, off);
    }

    [[nodiscard]] AstNode *make_node(AstKind kind, u32 min_l = 0u, u32 max_l = 0u) noexcept {
        AstNode *n = ast_arena.create<AstNode>();
        n->kind = kind;
        n->min_len = min_l;
        n->max_len = max_l;
        return n;
    }

    [[nodiscard]] u32 intern_class(const CharBitmap &bm) {
        const u32 id = as<u32>(prog.classes.size());
        prog.classes.push_back(bm);
        return id;
    }

    [[nodiscard]] u32 shorthand_class_id(char code) {
        static constexpr char kCodes[] = {'d', 'D', 'w', 'W', 's', 'S'};
        usize slot = 0u;
        for (usize i = 0u; i < 6u; ++i) {
            if (kCodes[i] == code) { slot = i; break; }
        }
        if (shorthand_ids[slot] == kUnboundedCount) {
            CharBitmap bm{};
            apply_shorthand(bm, code);
            shorthand_ids[slot] = intern_class(bm);
        }
        return shorthand_ids[slot];
    }

    [[nodiscard]] bool parse_hex2(char &out_ch, usize err_off) noexcept {
        if (pos + 2u > pat.size() || !is_ascii_hex_digit(pat[pos]) || !is_ascii_hex_digit(pat[pos + 1u])) {
            fail(RegexErrorCode::InvalidEscape, err_off);
            return false;
        }
        out_ch = as<char>((hex_val(pat[pos]) << 4u) | hex_val(pat[pos + 1u]));
        pos += 2u;
        return true;
    }

    [[nodiscard]] bool parse_class_escape(CharBitmap &bm, bool &is_short, char &out_ch) {
        const usize esc_off = pos - 1u;
        if (pos >= pat.size()) { fail(RegexErrorCode::UnmatchedBracket, esc_off); return false; }
        const char c = pat[pos++];
        is_short = false;
        switch (c) {
        case 'd': case 'D': case 'w': case 'W': case 's': case 'S':
            apply_shorthand(bm, c);
            is_short = true;
            return true;
        case 'n': out_ch = '\n'; return true;
        case 'r': out_ch = '\r'; return true;
        case 't': out_ch = '\t'; return true;
        case 'f': out_ch = '\f'; return true;
        case 'v': out_ch = '\v'; return true;
        case 'b': out_ch = '\b'; return true;
        case '0': out_ch = '\0'; return true;
        case 'x': return parse_hex2(out_ch, esc_off);
        default:
            if (!is_ascii_alnum(c)) { out_ch = c; return true; }
            fail(RegexErrorCode::InvalidEscape, esc_off);
            return false;
        }
    }

    [[nodiscard]] AstNode *parse_class() {
        const usize open_off = pos - 1u;
        if (pos >= pat.size()) { fail(RegexErrorCode::UnmatchedBracket, open_off); return nullptr; }
        bool negated = false;
        if (pat[pos] == '^') { negated = true; ++pos; }
        if (pos >= pat.size()) { fail(RegexErrorCode::UnmatchedBracket, open_off); return nullptr; }

        CharBitmap bm{};
        bool first_item = true;
        bool closed = false;
        while (pos < pat.size()) {
            if (pat[pos] == ']' && !first_item) { ++pos; closed = true; break; }
            first_item = false;

            if (pat[pos] == '[' && pos + 1u < pat.size() && pat[pos + 1u] == ':') {
                const usize posix_off = pos;
                const usize end_posix = pat.find(":]", pos + 2u);
                if (end_posix != kInvalidIndex) {
                    if (!apply_posix_class(bm, pat.substr(pos + 2u, end_posix - (pos + 2u)), opts.ignore_case)) {
                        fail(RegexErrorCode::InvalidRange, posix_off);
                        return nullptr;
                    }
                    pos = end_posix + 2u;
                    continue;
                }
            }

            char ch = '\0';
            bool is_short = false;
            const usize item_off = pos;
            if (pat[pos] == '\\') {
                ++pos;
                if (!parse_class_escape(bm, is_short, ch)) return nullptr;
            } else {
                ch = pat[pos++];
            }

            if (pos + 1u < pat.size() && pat[pos] == '-' && pat[pos + 1u] != ']') {
                if (is_short) { fail(RegexErrorCode::InvalidRange, item_off); return nullptr; }
                ++pos;
                if (pat[pos] == '[' && pos + 1u < pat.size() && pat[pos + 1u] == ':') {
                    fail(RegexErrorCode::InvalidRange, item_off);
                    return nullptr;
                }
                char hi = '\0';
                bool hi_short = false;
                if (pat[pos] == '\\') {
                    ++pos;
                    CharBitmap dummy{};
                    if (!parse_class_escape(dummy, hi_short, hi)) return nullptr;
                    if (hi_short) { fail(RegexErrorCode::InvalidRange, item_off); return nullptr; }
                } else {
                    hi = pat[pos++];
                }
                if (as<u8>(ch) > as<u8>(hi)) { fail(RegexErrorCode::InvalidRange, item_off); return nullptr; }
                bm.set_range_folded(as<u8>(ch), as<u8>(hi), opts.ignore_case);
            } else if (!is_short) {
                bm.set_folded(ch, opts.ignore_case);
            }
        }

        if (!closed) { fail(RegexErrorCode::UnmatchedBracket, open_off); return nullptr; }
        if (negated) bm.negate();
        AstNode *n = make_node(AstKind::Class, 1u, 1u);
        n->index = intern_class(bm);
        return n;
    }

    [[nodiscard]] AstNode *parse_escape() {
        const usize esc_off = pos - 1u;
        if (pos >= pat.size()) { fail(RegexErrorCode::InvalidEscape, esc_off); return nullptr; }
        const char c = pat[pos++];
        switch (c) {
        case 'd': case 'D': case 'w': case 'W': case 's': case 'S': {
            AstNode *n = make_node(AstKind::Class, 1u, 1u);
            n->index = shorthand_class_id(c);
            return n;
        }
        case 'b': return make_node(AstKind::WordBoundary);
        case 'B': return make_node(AstKind::NotWordBoundary);
        case 'n': case 'r': case 't': case 'f': case 'v': case '0': {
            AstNode *n = make_node(AstKind::Char, 1u, 1u);
            n->ch = (c == 'n') ? '\n' : (c == 'r') ? '\r' : (c == 't') ? '\t'
                  : (c == 'f') ? '\f' : (c == 'v') ? '\v' : '\0';
            return n;
        }
        case 'x': {
            char val = '\0';
            if (!parse_hex2(val, esc_off)) return nullptr;
            AstNode *n = make_node(AstKind::Char, 1u, 1u);
            n->ch = val;
            return n;
        }
        default:
            if (c >= '1' && c <= '9') {
                u32 num = as<u32>(c - '0');
                if (num > groups_seen) { fail(RegexErrorCode::InvalidBackref, esc_off); return nullptr; }
                while (pos < pat.size() && is_ascii_digit(pat[pos])) {
                    const u32 cand = num * 10u + as<u32>(pat[pos] - '0');
                    if (cand > groups_seen) break;
                    num = cand;
                    ++pos;
                }
                AstNode *n = make_node(AstKind::Backref, 0u, kUnboundedCount);
                n->index = num;
                return n;
            }
            if (!is_ascii_alnum(c)) {
                AstNode *n = make_node(AstKind::Char, 1u, 1u);
                n->ch = c;
                return n;
            }
            fail(RegexErrorCode::InvalidEscape, esc_off);
            return nullptr;
        }
    }

    [[nodiscard]] AstNode *parse_group(u32 depth) {
        const usize open_off = pos - 1u;
        if (depth + 1u > kMaxParenDepth) { fail(RegexErrorCode::ComplexityLimit, open_off); return nullptr; }
        if (pos >= pat.size()) { fail(RegexErrorCode::UnmatchedParen, open_off); return nullptr; }

        bool is_assert = false;
        AssertKind akind = AssertKind::LookaheadPos;
        u32 cap_idx = 0u;
        if (pat[pos] == '?') {
            ++pos;
            if (pos >= pat.size()) { fail(RegexErrorCode::UnexpectedEnd, pos); return nullptr; }
            const char tag = pat[pos++];
            if (tag == ':') {
                // Non-capturing group
            } else if (tag == '=' || tag == '!') {
                is_assert = true;
                akind = (tag == '=') ? AssertKind::LookaheadPos : AssertKind::LookaheadNeg;
            } else if (tag == '<') {
                if (pos >= pat.size()) { fail(RegexErrorCode::InvalidGroup, open_off); return nullptr; }
                if (pat[pos] == '=' || pat[pos] == '!') {
                    is_assert = true;
                    akind = (pat[pos++] == '=') ? AssertKind::LookbehindPos : AssertKind::LookbehindNeg;
                } else {
                    const usize name_start = pos;
                    if (!is_ascii_alpha(pat[pos]) && pat[pos] != '_') {
                        fail(RegexErrorCode::InvalidGroup, open_off);
                        return nullptr;
                    }
                    ++pos;
                    while (pos < pat.size() && (is_ascii_alnum(pat[pos]) || pat[pos] == '_')) ++pos;
                    if (pos >= pat.size() || pat[pos] != '>') {
                        fail(RegexErrorCode::InvalidGroup, open_off);
                        return nullptr;
                    }
                    const StringRef gname = pat.substr(name_start, pos - name_start);
                    ++pos;
                    if (groups_seen >= kMaxCaptures) { fail(RegexErrorCode::ComplexityLimit, open_off); return nullptr; }
                    cap_idx = ++groups_seen;
                    prog.named_groups.emplace_back(String::from(gname, prog_alloc), as<usize>(cap_idx));
                }
            } else {
                fail(RegexErrorCode::InvalidGroup, open_off);
                return nullptr;
            }
        } else {
            if (groups_seen >= kMaxCaptures) { fail(RegexErrorCode::ComplexityLimit, open_off); return nullptr; }
            cap_idx = ++groups_seen;
        }

        const u32 cap_before = groups_seen;
        AstNode *inner = parse_alt(depth + 1u);
        if (has_error()) return nullptr;
        if (pos >= pat.size() || pat[pos] != ')') { fail(RegexErrorCode::UnmatchedParen, open_off); return nullptr; }
        ++pos;

        AstNode *n = make_node(is_assert ? AstKind::Assert : AstKind::Group,
                               is_assert ? 0u : inner->min_len,
                               is_assert ? 0u : inner->max_len);
        n->assert_kind = akind;
        n->index = cap_idx;
        n->child = inner;
        if (!is_assert && cap_idx != 0u) {
            n->first_cap = cap_idx;
            n->last_cap = groups_seen;
        } else if (groups_seen > cap_before) {
            n->first_cap = cap_before + 1u;
            n->last_cap = groups_seen;
        }
        return n;
    }

    [[nodiscard]] bool parse_uint(u32 &out, usize brace_off) noexcept {
        constexpr u64 kMaxRepeat = 1000000u;
        if (pos >= pat.size()) { fail(RegexErrorCode::UnmatchedBrace, brace_off); return false; }
        if (!is_ascii_digit(pat[pos])) { fail_brace(brace_off); return false; }
        u64 v = 0u;
        while (pos < pat.size() && is_ascii_digit(pat[pos])) {
            v = v * 10u + as<u64>(pat[pos++] - '0');
            if (v > kMaxRepeat) { fail(RegexErrorCode::InvalidQuantifier, brace_off); return false; }
        }
        out = as<u32>(v);
        return true;
    }

    [[nodiscard]] bool parse_brace_bounds(u32 &out_min, u32 &out_max, usize brace_off) noexcept {
        if (!parse_uint(out_min, brace_off)) return false;
        if (pos >= pat.size()) { fail(RegexErrorCode::UnmatchedBrace, brace_off); return false; }
        if (pat[pos] == '}') { ++pos; out_max = out_min; return true; }
        if (pat[pos] != ',') { fail_brace(brace_off); return false; }
        ++pos;
        if (pos >= pat.size()) { fail(RegexErrorCode::UnmatchedBrace, brace_off); return false; }
        if (pat[pos] == '}') { ++pos; out_max = kUnboundedCount; return true; }
        if (!parse_uint(out_max, brace_off)) return false;
        if (pos >= pat.size()) { fail(RegexErrorCode::UnmatchedBrace, brace_off); return false; }
        if (pat[pos] != '}') { fail_brace(brace_off); return false; }
        ++pos;
        if (out_min > out_max) { fail(RegexErrorCode::InvalidQuantifier, brace_off); return false; }
        return true;
    }

    [[nodiscard]] AstNode *parse_atom(u32 depth) {
        const usize atom_off = pos;
        const char c = pat[pos++];
        switch (c) {
        case '*': case '+': case '?': case '{':
            fail(RegexErrorCode::InvalidQuantifier, atom_off);
            return nullptr;
        case '^': return make_node(AstKind::AnchorStart);
        case '$': return make_node(AstKind::AnchorEnd);
        case '.': return make_node(AstKind::Any, 1u, 1u);
        case '[': return parse_class();
        case '(': return parse_group(depth);
        case '\\': return parse_escape();
        default: {
            AstNode *n = make_node(AstKind::Char, 1u, 1u);
            n->ch = c;
            return n;
        }
        }
    }

    [[nodiscard]] AstNode *parse_repeat(u32 depth) {
        AstNode *atom = parse_atom(depth);
        if (!atom || has_error() || pos >= pat.size()) return atom;
        const char q = pat[pos];
        if (q != '*' && q != '+' && q != '?' && q != '{') return atom;
        const usize q_off = pos++;
        u32 min_c = 0u;
        u32 max_c = 0u;
        if (q == '*') { min_c = 0u; max_c = kUnboundedCount; }
        else if (q == '+') { min_c = 1u; max_c = kUnboundedCount; }
        else if (q == '?') { min_c = 0u; max_c = 1u; }
        else if (!parse_brace_bounds(min_c, max_c, q_off)) return nullptr;

        bool greedy = true;
        if (pos < pat.size() && pat[pos] == '?') { greedy = false; ++pos; }
        AstNode *rep = make_node(AstKind::Repeat,
                                 sat_mul_len(atom->min_len, min_c),
                                 (max_c == kUnboundedCount)
                                     ? (atom->max_len == 0u ? 0u : kUnboundedCount)
                                     : sat_mul_len(atom->max_len, max_c));
        rep->child = atom;
        rep->min_count = min_c;
        rep->max_count = max_c;
        rep->greedy = greedy;
        rep->first_cap = atom->first_cap;
        rep->last_cap = atom->last_cap;
        return rep;
    }

    void merge_caps(AstNode *dst, const AstNode *src) noexcept {
        if (src->first_cap != 0u) {
            if (dst->first_cap == 0u || src->first_cap < dst->first_cap) dst->first_cap = src->first_cap;
            if (src->last_cap > dst->last_cap) dst->last_cap = src->last_cap;
        }
    }

    [[nodiscard]] AstNode *parse_concat(u32 depth) {
        ArenaArray<AstNode *> parts(ast_arena);
        while (pos < pat.size() && pat[pos] != '|' && pat[pos] != ')') {
            AstNode *item = parse_repeat(depth);
            if (!item || has_error()) return nullptr;
            parts.push_back(item);
        }
        if (parts.empty()) return make_node(AstKind::Empty);
        if (parts.size() == 1u) return parts[0];
        AstNode *cat = make_node(AstKind::Concat);
        cat->items = parts.data();
        cat->item_count = parts.size();
        for (usize i = 0u; i < parts.size(); ++i) {
            cat->min_len = sat_add_len(cat->min_len, parts[i]->min_len);
            cat->max_len = sat_add_len(cat->max_len, parts[i]->max_len);
            merge_caps(cat, parts[i]);
        }
        return cat;
    }

    [[nodiscard]] AstNode *parse_alt(u32 depth) {
        ArenaArray<AstNode *> branches(ast_arena);
        while (true) {
            AstNode *b = parse_concat(depth);
            if (!b || has_error()) return nullptr;
            branches.push_back(b);
            if (pos >= pat.size() || pat[pos] != '|') break;
            ++pos;
        }
        if (branches.size() == 1u) return branches[0];
        AstNode *alt = make_node(AstKind::Alt, branches[0]->min_len, branches[0]->max_len);
        alt->items = branches.data();
        alt->item_count = branches.size();
        for (usize i = 0u; i < branches.size(); ++i) {
            alt->min_len = keel::min(alt->min_len, branches[i]->min_len);
            alt->max_len = keel::max(alt->max_len, branches[i]->max_len);
            merge_caps(alt, branches[i]);
        }
        return alt;
    }
};

} // namespace

Result<UniquePtr<Program>, RegexError> compile_program(
    StringRef pattern,
    RegexOptions opts,
    Allocator *alloc) noexcept {
    Allocator *mr = resolve_alloc(alloc);
    ArenaTemp scratch = get_scratch(mr);
    UniquePtr<Program> prog = make_unique_in<Program>(mr, mr);
    prog->opts = opts;

    Parser parser(pattern, opts, scratch.arena(), *prog, mr);
    AstNode *root = parser.parse_alt(0u);
    if (parser.has_error()) return parser.err;
    if (parser.pos < pattern.size()) return RegexError{RegexErrorCode::UnmatchedParen, parser.pos};

    prog->capture_count = as<usize>(parser.groups_seen);
    if (!emit_program_ast(*prog, root, scratch.arena())) {
        return RegexError{RegexErrorCode::ComplexityLimit, pattern.size()};
    }
    return prog;
}

} // namespace keel::regex::detail
