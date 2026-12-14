#include "regex_internal.hpp"

namespace keel::regex::detail {

namespace {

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
    void skip_free_spacing() noexcept {
        if (!opts.free_spacing) return;
        while (pos < pat.size()) {
            const char c = pat[pos];
            if (is_ascii_space(c)) {
                ++pos;
            } else if (c == '#') {
                while (pos < pat.size() && pat[pos] != '\n') ++pos;
            } else {
                break;
            }
        }
    }
    void fail_brace(usize off) noexcept {
        const usize close = pat.find('}', pos);
        fail((close == kInvalidIndex) ? RegexErrorCode::UnmatchedBrace : RegexErrorCode::InvalidQuantifier, off);
    }

    [[nodiscard]] AstNode *make_node(AstKind kind) noexcept {
        AstNode *n = ast_arena.create<AstNode>();
        n->kind = kind;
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

    [[nodiscard]] bool parse_unicode_byte(char &out_ch, usize err_off) noexcept {
        if (pos + 4u > pat.size()) {
            fail(RegexErrorCode::InvalidEscape, err_off);
            return false;
        }
        for (usize i = 0u; i < 4u; ++i) {
            if (!is_ascii_hex_digit(pat[pos + i])) {
                fail(RegexErrorCode::InvalidEscape, err_off);
                return false;
            }
        }
        if (pat[pos] != '0' || pat[pos + 1u] != '0') {
            fail(RegexErrorCode::InvalidEscape, err_off);
            return false;
        }
        pos += 2u;
        return parse_hex2(out_ch, err_off);
    }

    [[nodiscard]] bool parse_control_char(char &out_ch, usize err_off) noexcept {
        if (pos >= pat.size() || !is_ascii_alpha(pat[pos])) {
            fail(RegexErrorCode::InvalidEscape, err_off);
            return false;
        }
        out_ch = as<char>(as<u8>(pat[pos++]) & 0x1Fu);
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
        case '0':
            if (pos < pat.size() && is_ascii_digit(pat[pos])) {
                fail(RegexErrorCode::InvalidEscape, esc_off);
                return false;
            }
            out_ch = '\0';
            return true;
        case 'c': return parse_control_char(out_ch, esc_off);
        case 'x': return parse_hex2(out_ch, esc_off);
        case 'u': return parse_unicode_byte(out_ch, esc_off);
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
        bool closed = false;
        while (pos < pat.size()) {
            if (pat[pos] == ']') { ++pos; closed = true; break; }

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
        AstNode *n = make_node(AstKind::Class);
        n->index = intern_class(bm);
        return n;
    }

    [[nodiscard]] AstNode *parse_escape() {
        const usize esc_off = pos - 1u;
        if (pos >= pat.size()) { fail(RegexErrorCode::InvalidEscape, esc_off); return nullptr; }
        const char c = pat[pos++];
        switch (c) {
        case 'd': case 'D': case 'w': case 'W': case 's': case 'S': {
            AstNode *n = make_node(AstKind::Class);
            n->index = shorthand_class_id(c);
            return n;
        }
        case 'b': return make_node(AstKind::WordBoundary);
        case 'B': return make_node(AstKind::NotWordBoundary);
        case 'n': case 'r': case 't': case 'f': case 'v': {
            AstNode *n = make_node(AstKind::Char);
            n->ch = (c == 'n') ? '\n' : (c == 'r') ? '\r' : (c == 't') ? '\t'
                  : (c == 'f') ? '\f' : '\v';
            return n;
        }
        case '0': {
            if (pos < pat.size() && is_ascii_digit(pat[pos])) {
                fail(RegexErrorCode::InvalidEscape, esc_off);
                return nullptr;
            }
            AstNode *n = make_node(AstKind::Char);
            n->ch = '\0';
            return n;
        }
        case 'c': {
            char val = '\0';
            if (!parse_control_char(val, esc_off)) return nullptr;
            AstNode *n = make_node(AstKind::Char);
            n->ch = val;
            return n;
        }
        case 'x': {
            char val = '\0';
            if (!parse_hex2(val, esc_off)) return nullptr;
            AstNode *n = make_node(AstKind::Char);
            n->ch = val;
            return n;
        }
        case 'u': {
            char val = '\0';
            if (!parse_unicode_byte(val, esc_off)) return nullptr;
            AstNode *n = make_node(AstKind::Char);
            n->ch = val;
            return n;
        }
        case 'k': {
            if (pos >= pat.size() || pat[pos] != '<') {
                fail(RegexErrorCode::InvalidEscape, esc_off);
                return nullptr;
            }
            ++pos;
            const usize name_start = pos;
            if (pos >= pat.size() || (!is_ascii_alpha(pat[pos]) && pat[pos] != '_')) {
                fail(RegexErrorCode::InvalidBackref, esc_off);
                return nullptr;
            }
            ++pos;
            while (pos < pat.size() && (is_ascii_alnum(pat[pos]) || pat[pos] == '_')) ++pos;
            const usize name_len = pos - name_start;
            if (pos >= pat.size() || pat[pos] != '>') {
                fail(RegexErrorCode::InvalidBackref, esc_off);
                return nullptr;
            }
            ++pos;
            AstNode *n = make_node(AstKind::NamedBackref);
            n->index = as<u32>(name_start);
            n->min_count = as<u32>(name_len);
            n->max_count = as<u32>(esc_off);
            return n;
        }
        default:
            if (c >= '1' && c <= '9') {
                u32 num = as<u32>(c - '0');
                while (pos < pat.size() && is_ascii_digit(pat[pos])) {
                    if (num <= kMaxCaptures) {
                        num = num * 10u + as<u32>(pat[pos] - '0');
                    }
                    ++pos;
                }
                AstNode *n = make_node(AstKind::Backref);
                n->index = num;
                n->max_count = as<u32>(esc_off);
                return n;
            }
            if (!is_ascii_alnum(c)) {
                AstNode *n = make_node(AstKind::Char);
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
                    for (usize k = 0u; k < prog.named_groups.size(); ++k) {
                        if (prog.named_groups[k].name.as_ref() == gname) {
                            fail(RegexErrorCode::InvalidGroup, open_off);
                            return nullptr;
                        }
                    }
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

        AstNode *n = make_node(is_assert ? AstKind::Assert : AstKind::Group);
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
        case '.': return make_node(AstKind::Any);
        case '[': return parse_class();
        case '(': return parse_group(depth);
        case '\\': return parse_escape();
        default: {
            AstNode *n = make_node(AstKind::Char);
            n->ch = c;
            return n;
        }
        }
    }

    [[nodiscard]] AstNode *parse_repeat(u32 depth) {
        AstNode *atom = parse_atom(depth);
        if (!atom || has_error()) return atom;
        skip_free_spacing();
        if (pos >= pat.size()) return atom;
        const char q = pat[pos];
        if (q != '*' && q != '+' && q != '?' && q != '{') return atom;
        const usize q_off = pos;
        if (atom->kind == AstKind::AnchorStart || atom->kind == AstKind::AnchorEnd ||
            atom->kind == AstKind::WordBoundary || atom->kind == AstKind::NotWordBoundary ||
            (atom->kind == AstKind::Assert &&
             (atom->assert_kind == AssertKind::LookbehindPos ||
              atom->assert_kind == AssertKind::LookbehindNeg))) {
            fail(RegexErrorCode::InvalidQuantifier, q_off);
            return nullptr;
        }
        ++pos;
        u32 min_c = 0u;
        u32 max_c = 0u;
        if (q == '*') { min_c = 0u; max_c = kUnboundedCount; }
        else if (q == '+') { min_c = 1u; max_c = kUnboundedCount; }
        else if (q == '?') { min_c = 0u; max_c = 1u; }
        else if (!parse_brace_bounds(min_c, max_c, q_off)) return nullptr;

        bool greedy = true;
        if (pos < pat.size() && pat[pos] == '?') { greedy = false; ++pos; }
        AstNode *rep = make_node(AstKind::Repeat);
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
        while (true) {
            skip_free_spacing();
            if (pos >= pat.size() || pat[pos] == '|' || pat[pos] == ')') break;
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
        AstNode *alt = make_node(AstKind::Alt);
        alt->items = branches.data();
        alt->item_count = branches.size();
        for (usize i = 0u; i < branches.size(); ++i) {
            merge_caps(alt, branches[i]);
        }
        return alt;
    }

    void resolve_backrefs(AstNode *n) noexcept {
        if (!n || has_error()) return;
        if (n->kind == AstKind::Backref) {
            if (n->index == 0u || n->index > groups_seen) {
                fail(RegexErrorCode::InvalidBackref, as<usize>(n->max_count));
                return;
            }
            n->max_count = 0u;
            return;
        }
        if (n->kind == AstKind::NamedBackref) {
            const StringRef gname = pat.substr(as<usize>(n->index), as<usize>(n->min_count));
            for (usize k = 0u; k < prog.named_groups.size(); ++k) {
                if (prog.named_groups[k].name.as_ref() == gname) {
                    n->kind = AstKind::Backref;
                    n->index = as<u32>(prog.named_groups[k].group_index);
                    n->min_count = 0u;
                    n->max_count = 0u;
                    return;
                }
            }
            fail(RegexErrorCode::InvalidBackref, as<usize>(n->max_count));
            return;
        }
        if (n->child) resolve_backrefs(n->child);
        for (usize i = 0u; i < n->item_count; ++i) {
            resolve_backrefs(n->items[i]);
        }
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
    parser.resolve_backrefs(root);
    if (parser.has_error()) return parser.err;

    prog->capture_count = as<usize>(parser.groups_seen);
    if (!emit_program_ast(*prog, root, scratch.arena())) {
        return RegexError{RegexErrorCode::ComplexityLimit, pattern.size()};
    }
    return prog;
}

} // namespace keel::regex::detail
