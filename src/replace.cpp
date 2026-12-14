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

    void emit_node(const AstNode *n, bool backward = false) {
        if (!n || overflowed) return;
        const u8 icase = prog.opts.ignore_case ? kFlagIgnoreCase : 0u;
        const u8 bw = backward ? kFlagBackward : 0u;
        switch (n->kind) {
        case AstKind::Empty: break;
        case AstKind::Char: emit(Instr{Op::Char, as<u8>(icase | bw), n->ch, 0u, 0u}); break;
        case AstKind::Any: emit(Instr{Op::Any, as<u8>((prog.opts.dot_all ? kFlagDotAll : 0u) | bw), '\0', 0u, 0u}); break;
        case AstKind::Class: emit(Instr{Op::Class, bw, '\0', n->index, 0u}); break;
        case AstKind::AnchorStart: emit(Instr{Op::AnchorStart, prog.opts.multiline ? kFlagMultiline : 0u, '\0', 0u, 0u}); break;
        case AstKind::AnchorEnd: emit(Instr{Op::AnchorEnd, prog.opts.multiline ? kFlagMultiline : 0u, '\0', 0u, 0u}); break;
        case AstKind::WordBoundary: emit(Instr{Op::WordBoundary, 0u, '\0', 0u, 0u}); break;
        case AstKind::NotWordBoundary: emit(Instr{Op::NotWordBoundary, 0u, '\0', 0u, 0u}); break;
        case AstKind::Backref: emit(Instr{Op::Backref, as<u8>(icase | bw), '\0', n->index, 0u}); break;
        case AstKind::NamedBackref: break;
        case AstKind::Concat:
            if (!backward) {
                for (usize i = 0u; i < n->item_count; ++i) emit_node(n->items[i], false);
            } else {
                for (usize i = n->item_count; i > 0u; --i) emit_node(n->items[i - 1u], true);
            }
            break;
        case AstKind::Alt: {
            ArenaArray<u32> jump_ends(scratch);
            for (usize i = 0u; i + 1u < n->item_count; ++i) {
                const u32 split_pc = emit(Instr{Op::Split, 0u, '\0', 0u, 0u});
                prog.code[split_pc].arg0 = as<u32>(prog.code.size());
                emit_node(n->items[i], backward);
                jump_ends.push_back(emit(Instr{Op::Jump, 0u, '\0', 0u, 0u}));
                prog.code[split_pc].arg1 = as<u32>(prog.code.size());
            }
            emit_node(n->items[n->item_count - 1u], backward);
            const u32 end_pc = as<u32>(prog.code.size());
            for (usize i = 0u; i < jump_ends.size(); ++i) prog.code[jump_ends[i]].arg0 = end_pc;
            break;
        }
        case AstKind::Group:
            if (n->index != 0u) emit(Instr{backward ? Op::SaveEnd : Op::SaveStart, bw, '\0', n->index, 0u});
            emit_node(n->child, backward);
            if (n->index != 0u) emit(Instr{backward ? Op::SaveStart : Op::SaveEnd, bw, '\0', n->index, 0u});
            break;
        case AstKind::Assert: {
            const bool child_backward =
                (n->assert_kind == AssertKind::LookbehindPos || n->assert_kind == AssertKind::LookbehindNeg);
            const u32 aid = as<u32>(prog.asserts.size());
            prog.asserts.push_back(AssertMeta{n->assert_kind, 0u, 0u});
            emit(Instr{Op::AssertBegin, 0u, '\0', aid, 0u});
            const u32 jump_after = emit(Instr{Op::Jump, 0u, '\0', 0u, 0u});
            const u32 body_pc = as<u32>(prog.code.size());
            emit_node(n->child, child_backward);
            emit(Instr{Op::AssertEnd, 0u, '\0', 0u, 0u});
            const u32 after_pc = as<u32>(prog.code.size());
            prog.code[jump_after].arg0 = after_pc;
            prog.asserts[aid].body_pc = body_pc;
            prog.asserts[aid].after_pc = after_pc;
            break;
        }
        case AstKind::Repeat: {
            if (n->max_count == 0u) break;
            if (n->min_count == 1u && n->max_count == 1u) { emit_node(n->child, backward); break; }
            const u32 lid = as<u32>(prog.loops.size());
            prog.loops.push_back(LoopMeta{
                n->min_count, n->max_count, 0u, 0u, n->first_cap, n->last_cap, n->greedy});
            emit(Instr{Op::LoopInit, 0u, '\0', lid, 0u});
            const u32 check_pc = emit(Instr{Op::LoopCheck, 0u, '\0', lid, 0u});
            const u32 body_pc = emit(Instr{Op::LoopBodyEnter, 0u, '\0', lid, 0u});
            if (n->first_cap != 0u && n->last_cap >= n->first_cap) {
                emit(Instr{Op::ResetCaptures, 0u, '\0', n->first_cap, n->last_cap});
            }
            emit_node(n->child, backward);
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

void apply_preserve_case(String &out, usize start_off, StringRef matched) {
    if (start_off >= out.size() || matched.empty()) return;
    bool has_upper = false;
    bool has_lower = false;
    bool first_upper = false;
    bool saw_alpha = false;
    for (usize i = 0u; i < matched.size(); ++i) {
        const char ch = matched[i];
        if (is_ascii_upper(ch)) {
            if (!saw_alpha) { first_upper = true; saw_alpha = true; }
            has_upper = true;
        } else if (is_ascii_lower(ch)) {
            if (!saw_alpha) { first_upper = false; saw_alpha = true; }
            has_lower = true;
        }
    }
    if (!saw_alpha) return;
    if (has_upper && !has_lower) {
        for (usize i = start_off; i < out.size(); ++i) out[i] = to_ascii_upper(out[i]);
    } else if (!has_upper && has_lower) {
        for (usize i = start_off; i < out.size(); ++i) out[i] = to_ascii_lower(out[i]);
    } else if (first_upper) {
        usize k = start_off;
        while (k < out.size() && !is_ascii_alpha(out[k])) ++k;
        if (k < out.size()) {
            out[k] = to_ascii_upper(out[k]);
            for (usize i = k + 1u; i < out.size(); ++i) out[i] = to_ascii_lower(out[i]);
        }
    }
}

void expand_replacement(
    String &out,
    StringRef text,
    StringRef rep,
    ArrayRef<CaptureSpan> caps,
    ArrayRef<NamedGroup> named,
    bool matlab_mode,
    bool preserve_case) {
    const usize start_off = out.size();
    usize i = 0u;
    while (i < rep.size()) {
        const char c = rep[i];
        if (matlab_mode && c == '\\' && i + 1u < rep.size()) {
            const char nx = rep[i + 1u];
            if (nx == '$' || nx == '\\') {
                out.push_back(nx);
                i += 2u;
                continue;
            }
        }
        if (c != '$' || i + 1u >= rep.size()) {
            out.push_back(c);
            ++i;
            continue;
        }
        const char next = rep[i + 1u];
        if (!matlab_mode && next == '$') {
            out.push_back('$');
            i += 2u;
        } else if (!matlab_mode && next == '&') {
            append_capture(out, text, caps[0]);
            i += 2u;
        } else if (!matlab_mode && next == '`') {
            out.append(text.substr(0u, caps[0].start));
            i += 2u;
        } else if (!matlab_mode && next == '\'') {
            out.append(text.substr(caps[0].end));
            i += 2u;
        } else if (next == '<') {
            const usize close = named.empty() ? kInvalidIndex : rep.find('>', i + 2u);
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
        } else if (next == '0') {
            if (matlab_mode) {
                append_capture(out, text, caps[0]);
                i += 2u;
                continue;
            }
            if (i + 2u < rep.size() && rep[i + 2u] >= '1' && rep[i + 2u] <= '9') {
                const usize d2 = as<usize>(rep[i + 2u] - '0');
                if (d2 < caps.size()) {
                    append_capture(out, text, caps[d2]);
                    i += 3u;
                    continue;
                }
            }
            out.push_back('$');
            out.push_back('0');
            i += 2u;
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
                    out.push_back('$');
                    out.push_back(next);
                    out.push_back(rep[i + 2u]);
                    i += 3u;
                }
            } else {
                if (d1 < caps.size()) {
                    append_capture(out, text, caps[d1]);
                } else {
                    out.push_back('$');
                    out.push_back(next);
                }
                i += 2u;
            }
        } else {
            out.push_back('$');
            ++i;
        }
    }
    if (preserve_case && caps[0].matched && caps[0].end <= text.size()) {
        apply_preserve_case(out, start_off, text.substr(caps[0].start, caps[0].length()));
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

    if (text.empty()) {
        if (!detail::find_next_match(*m_prog, text, 0u, caps, scratch.arena())) {
            parts.push_back(text);
        }
        return parts;
    }

    usize p = 0u;
    usize q = 0u;
    while (q < text.size()) {
        if (!detail::find_next_match(*m_prog, text, q, caps, scratch.arena())) {
            break;
        }
        const CaptureSpan full = caps[0];
        if (full.start >= text.size()) {
            break;
        }
        if (full.end == p) {
            q = full.end + 1u;
            continue;
        }
        parts.push_back(text.substr(p, full.start - p));
        p = full.end;
        q = p;
        if (once) {
            break;
        }
    }
    parts.push_back(text.substr(p));
    return parts;
}

String Regex::replace(
    StringRef text,
    StringRef replacement,
    bool once,
    Allocator *alloc) const {
    return replace(text, replacement, ReplaceOptions{once, false, false, 0u}, alloc);
}

String Regex::replace(
    StringRef text,
    StringRef replacement,
    ReplaceOptions opts,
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
    usize match_idx = 0u;
    while (pos <= text.size()) {
        if (!detail::find_next_match(*m_prog, text, pos, caps, scratch.arena())) {
            break;
        }
        ++match_idx;
        const CaptureSpan full = caps[0];
        if (opts.nth_occurrence > 0u && match_idx != opts.nth_occurrence) {
            out.append(text.substr(prev, full.end - prev));
            prev = full.end;
            pos = (full.length() == 0u) ? (full.end + 1u) : full.end;
            continue;
        }
        out.append(text.substr(prev, full.start - prev));
        expand_replacement(
            out,
            text,
            replacement,
            ArrayRef<CaptureSpan>(caps.data(), ncaps),
            m_prog->named_groups.as_ref(),
            opts.matlab_mode,
            opts.preserve_case);
        prev = full.end;
        if (opts.once || opts.nth_occurrence > 0u) {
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
