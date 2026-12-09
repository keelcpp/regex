#include "regex_internal.hpp"

namespace keel::regex::detail {

void apply_shorthand(CharBitmap &bm, char code) noexcept {
    for (u32 b = 0u; b < 256u; ++b) {
        const char ch = as<char>(b);
        bool ok = false;
        if (code == 'd' || code == 'D') ok = (is_ascii_digit(ch) == (code == 'd'));
        else if (code == 'w' || code == 'W') ok = (is_word_byte(ch) == (code == 'w'));
        else if (code == 's' || code == 'S') ok = (is_ascii_space(ch) == (code == 's'));
        if (ok) bm.set(as<u8>(b));
    }
}

bool apply_posix_class(CharBitmap &bm, StringRef name, bool ignore_case) noexcept {
    u32 kind = kUnboundedCount;
    static constexpr StringRef kNames[] = {
        "alpha", "digit", "alnum", "space", "upper",
        "lower", "xdigit", "punct", "word", "blank"
    };
    for (u32 i = 0u; i < 10u; ++i) {
        if (name == kNames[i]) { kind = i; break; }
    }
    if (kind == kUnboundedCount) return false;
    for (u32 b = 0u; b < 256u; ++b) {
        const char ch = as<char>(b);
        bool ok = false;
        switch (kind) {
        case 0u: ok = is_ascii_alpha(ch); break;
        case 1u: ok = is_ascii_digit(ch); break;
        case 2u: ok = is_ascii_alnum(ch); break;
        case 3u: ok = is_ascii_space(ch); break;
        case 4u: ok = is_ascii_upper(ch); break;
        case 5u: ok = is_ascii_lower(ch); break;
        case 6u: ok = is_ascii_hex_digit(ch); break;
        case 7u: ok = is_ascii_punct(ch); break;
        case 8u: ok = is_word_byte(ch); break;
        case 9u: ok = is_ascii_blank(ch); break;
        default: break;
        }
        if (ok) bm.set_folded(ch, ignore_case);
    }
    return true;
}

namespace {

[[nodiscard]] bool is_always_start_anchored(const AstNode *n) noexcept {
    if (!n) return false;
    switch (n->kind) {
    case AstKind::AnchorStart: return true;
    case AstKind::Group: return is_always_start_anchored(n->child);
    case AstKind::Concat: return n->item_count > 0u && is_always_start_anchored(n->items[0]);
    case AstKind::Repeat: return n->min_count >= 1u && is_always_start_anchored(n->child);
    case AstKind::Alt:
        if (n->item_count == 0u) return false;
        for (usize i = 0u; i < n->item_count; ++i) {
            if (!is_always_start_anchored(n->items[i])) return false;
        }
        return true;
    default: return false;
    }
}

struct Emitter {
    Program &prog;
    Arena &scratch;
    bool overflowed = false;

    u32 emit(Instr ins) {
        if (prog.code.size() >= as<usize>(kMaxBytecodeOps)) { overflowed = true; return 0u; }
        const u32 pc = as<u32>(prog.code.size());
        prog.code.push_back(ins);
        return pc;
    }

    void emit_node(const AstNode *n) {
        if (!n || overflowed) return;
        const u8 icase = prog.opts.ignore_case ? 1u : 0u;
        switch (n->kind) {
        case AstKind::Empty: break;
        case AstKind::Char: emit(Instr{Op::Char, icase, n->ch, 0u, 0u}); break;
        case AstKind::Any: emit(Instr{Op::Any, prog.opts.dot_all ? 1u : 0u, '\0', 0u, 0u}); break;
        case AstKind::Class: emit(Instr{Op::Class, 0u, '\0', n->index, 0u}); break;
        case AstKind::AnchorStart: emit(Instr{Op::AnchorStart, prog.opts.multiline ? 1u : 0u, '\0', 0u, 0u}); break;
        case AstKind::AnchorEnd: emit(Instr{Op::AnchorEnd, prog.opts.multiline ? 1u : 0u, '\0', 0u, 0u}); break;
        case AstKind::WordBoundary: emit(Instr{Op::WordBoundary, 0u, '\0', 0u, 0u}); break;
        case AstKind::NotWordBoundary: emit(Instr{Op::NotWordBoundary, 0u, '\0', 0u, 0u}); break;
        case AstKind::Backref: emit(Instr{Op::Backref, icase, '\0', n->index, 0u}); break;
        case AstKind::Concat:
            for (usize i = 0u; i < n->item_count; ++i) emit_node(n->items[i]);
            break;
        case AstKind::Alt: {
            ArenaArray<u32> jump_ends(scratch);
            for (usize i = 0u; i + 1u < n->item_count; ++i) {
                const u32 split_pc = emit(Instr{Op::Split, 0u, '\0', 0u, 0u});
                prog.code[split_pc].arg0 = as<u32>(prog.code.size());
                emit_node(n->items[i]);
                jump_ends.push_back(emit(Instr{Op::Jump, 0u, '\0', 0u, 0u}));
                prog.code[split_pc].arg1 = as<u32>(prog.code.size());
            }
            emit_node(n->items[n->item_count - 1u]);
            const u32 end_pc = as<u32>(prog.code.size());
            for (usize i = 0u; i < jump_ends.size(); ++i) prog.code[jump_ends[i]].arg0 = end_pc;
            break;
        }
        case AstKind::Group:
            if (n->index != 0u) emit(Instr{Op::SaveStart, 0u, '\0', n->index, 0u});
            emit_node(n->child);
            if (n->index != 0u) emit(Instr{Op::SaveEnd, 0u, '\0', n->index, 0u});
            break;
        case AstKind::Assert: {
            const u32 aid = as<u32>(prog.asserts.size());
            prog.asserts.push_back(AssertMeta{n->assert_kind, 0u, 0u, n->child->min_len, n->child->max_len});
            emit(Instr{Op::AssertBegin, 0u, '\0', aid, 0u});
            const u32 jump_after = emit(Instr{Op::Jump, 0u, '\0', 0u, 0u});
            const u32 body_pc = as<u32>(prog.code.size());
            emit_node(n->child);
            emit(Instr{Op::AssertEnd, 0u, '\0', 0u, 0u});
            const u32 after_pc = as<u32>(prog.code.size());
            prog.code[jump_after].arg0 = after_pc;
            prog.asserts[aid].body_pc = body_pc;
            prog.asserts[aid].after_pc = after_pc;
            break;
        }
        case AstKind::Repeat: {
            if (n->max_count == 0u) break;
            if (n->min_count == 1u && n->max_count == 1u) { emit_node(n->child); break; }
            if (n->min_count == 0u && n->max_count == 1u) {
                const u32 split_pc = emit(Instr{Op::Split, 0u, '\0', 0u, 0u});
                const u32 body_pc = as<u32>(prog.code.size());
                emit_node(n->child);
                const u32 after_pc = as<u32>(prog.code.size());
                prog.code[split_pc].arg0 = n->greedy ? body_pc : after_pc;
                prog.code[split_pc].arg1 = n->greedy ? after_pc : body_pc;
                break;
            }
            const u32 lid = as<u32>(prog.loops.size());
            prog.loops.push_back(LoopMeta{
                n->min_count, n->max_count, 0u, 0u, n->first_cap, n->last_cap, n->greedy});
            emit(Instr{Op::LoopInit, 0u, '\0', lid, 0u});
            const u32 check_pc = emit(Instr{Op::LoopCheck, 0u, '\0', lid, 0u});
            const u32 body_pc = emit(Instr{Op::LoopBodyEnter, 0u, '\0', lid, 0u});
            if (n->first_cap != 0u && n->last_cap >= n->first_cap) {
                emit(Instr{Op::ResetCaptures, 0u, '\0', n->first_cap, n->last_cap});
            }
            emit_node(n->child);
            emit(Instr{Op::LoopStep, 0u, '\0', lid, check_pc});
            const u32 after_pc = as<u32>(prog.code.size());
            prog.loops[lid].body_pc = body_pc;
            prog.loops[lid].after_pc = after_pc;
            break;
        }
        }
    }
};

} // namespace

bool emit_program_ast(Program &prog, const AstNode *root, Arena &scratch) {
    prog.anchored_start = !prog.opts.multiline && is_always_start_anchored(root);
    Emitter emitter{prog, scratch, false};
    emitter.emit_node(root);
    emitter.emit(Instr{Op::Match, 0u, '\0', 0u, 0u});
    return !emitter.overflowed;
}

} // namespace keel::regex::detail

namespace keel::regex {

namespace {

[[nodiscard]] bool is_regex_meta(char c) noexcept {
    switch (c) {
    case '.': case '*': case '+': case '?': case '|':
    case '(': case ')': case '[': case ']': case '{': case '}':
    case '^': case '$': case '\\':
        return true;
    default:
        return false;
    }
}

void append_capture(String &out, StringRef text, CaptureSpan span) {
    if (span.matched && span.end >= span.start && span.end <= text.size()) {
        out.append(text.substr(span.start, span.length()));
    }
}

void expand_replacement(
    String &out,
    StringRef text,
    StringRef rep,
    ArrayRef<CaptureSpan> caps,
    ArrayRef<NamedGroup> named) {
    usize i = 0u;
    while (i < rep.size()) {
        const char c = rep[i];
        if (c != '$' || i + 1u >= rep.size()) {
            out.push_back(c);
            ++i;
            continue;
        }
        const char next = rep[i + 1u];
        if (next == '$') {
            out.push_back('$');
            i += 2u;
        } else if (next == '&' || next == '0') {
            append_capture(out, text, caps[0]);
            i += 2u;
        } else if (next == '`') {
            out.append(text.substr(0u, caps[0].start));
            i += 2u;
        } else if (next == '\'') {
            out.append(text.substr(caps[0].end));
            i += 2u;
        } else if (next == '<') {
            const usize close = rep.find('>', i + 2u);
            if (close == kInvalidIndex) {
                out.append("$<");
                i += 2u;
            } else {
                const StringRef gname = rep.substr(i + 2u, close - (i + 2u));
                for (usize k = 0u; k < named.size(); ++k) {
                    if (named[k].name.as_ref() == gname) {
                        const usize gi = named[k].group_index;
                        if (gi < caps.size()) {
                            append_capture(out, text, caps[gi]);
                        }
                        break;
                    }
                }
                i = close + 1u;
            }
        } else if (next >= '1' && next <= '9') {
            const usize d1 = as<usize>(next - '0');
            if (i + 2u < rep.size() && is_ascii_digit(rep[i + 2u])) {
                const usize d2 = d1 * 10u + as<usize>(rep[i + 2u] - '0');
                if (d2 < caps.size()) {
                    append_capture(out, text, caps[d2]);
                    i += 3u;
                } else if (d1 < caps.size()) {
                    append_capture(out, text, caps[d1]);
                    i += 2u;
                } else {
                    i += 3u;
                }
            } else {
                if (d1 < caps.size()) {
                    append_capture(out, text, caps[d1]);
                }
                i += 2u;
            }
        } else {
            out.push_back('$');
            ++i;
        }
    }
}

} // namespace

Array<StringRef> Regex::split(StringRef text, bool once, Allocator *alloc) const {
    Allocator *mr = detail::resolve_alloc(alloc);
    Array<StringRef> parts(mr);
    if (!m_prog) {
        parts.push_back(text);
        return parts;
    }

    ArenaTemp scratch = get_scratch(mr);
    const usize ncaps = m_prog->capture_count + 1u;
    MutArrayRef<CaptureSpan> caps = scratch.arena().alloc_slice<CaptureSpan>(ncaps);

    if (once) {
        if (!detail::find_next_match(*m_prog, text, 0u, caps, scratch.arena())) {
            parts.push_back(text);
        } else {
            parts.push_back(text.substr(0u, caps[0].start));
            parts.push_back(text.substr(caps[0].end));
        }
        return parts;
    }

    usize pos = 0u;
    usize prev = 0u;
    while (pos <= text.size()) {
        if (!detail::find_next_match(*m_prog, text, pos, caps, scratch.arena())) {
            break;
        }
        const CaptureSpan full = caps[0];
        parts.push_back(text.substr(prev, full.start - prev));
        prev = full.end;
        pos = (full.length() == 0u) ? (full.end + 1u) : full.end;
    }
    parts.push_back(text.substr(prev));
    return parts;
}

String Regex::replace(
    StringRef text,
    StringRef replacement,
    bool once,
    Allocator *alloc) const {
    Allocator *mr = detail::resolve_alloc(alloc);
    if (!m_prog) {
        return String::from(text, mr);
    }

    String out(mr);
    out.reserve(text.size());

    ArenaTemp scratch = get_scratch(mr);
    const usize ncaps = m_prog->capture_count + 1u;
    MutArrayRef<CaptureSpan> caps = scratch.arena().alloc_slice<CaptureSpan>(ncaps);

    usize pos = 0u;
    usize prev = 0u;
    while (pos <= text.size()) {
        if (!detail::find_next_match(*m_prog, text, pos, caps, scratch.arena())) {
            break;
        }
        const CaptureSpan full = caps[0];
        out.append(text.substr(prev, full.start - prev));
        expand_replacement(
            out,
            text,
            replacement,
            ArrayRef<CaptureSpan>(caps.data(), ncaps),
            m_prog->named_groups.as_ref());
        prev = full.end;
        if (once) {
            break;
        }
        pos = (full.length() == 0u) ? (full.end + 1u) : full.end;
    }
    out.append(text.substr(prev));
    return out;
}

String escape(StringRef literal, Allocator *alloc) {
    Allocator *mr = detail::resolve_alloc(alloc);
    String out(mr);
    out.reserve(literal.size() * 2u);
    for (usize i = 0u; i < literal.size(); ++i) {
        const char c = literal[i];
        if (is_regex_meta(c)) {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    return out;
}

String wildcard_to_regex(StringRef pattern, Allocator *alloc) {
    Allocator *mr = detail::resolve_alloc(alloc);
    String out(mr);
    out.reserve(pattern.size() * 2u);
    for (usize i = 0u; i < pattern.size(); ++i) {
        const char c = pattern[i];
        if (c == '*') {
            out.append(".*");
        } else if (c == '?') {
            out.push_back('.');
        } else {
            if (is_regex_meta(c)) {
                out.push_back('\\');
            }
            out.push_back(c);
        }
    }
    return out;
}

} // namespace keel::regex
