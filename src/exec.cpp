#include "regex_internal.hpp"

namespace keel::regex {

StringRef error_message(RegexErrorCode code) noexcept {
    switch (code) {
    case RegexErrorCode::Ok: return "ok";
    case RegexErrorCode::UnexpectedEnd: return "unexpected end of pattern";
    case RegexErrorCode::UnmatchedParen: return "unmatched parenthesis";
    case RegexErrorCode::UnmatchedBracket: return "unmatched character class bracket";
    case RegexErrorCode::UnmatchedBrace: return "unmatched quantifier brace";
    case RegexErrorCode::InvalidEscape: return "invalid escape sequence";
    case RegexErrorCode::InvalidQuantifier: return "invalid quantifier";
    case RegexErrorCode::InvalidRange: return "invalid character range";
    case RegexErrorCode::InvalidGroup: return "invalid group syntax";
    case RegexErrorCode::InvalidBackref: return "invalid backreference";
    case RegexErrorCode::ComplexityLimit: return "pattern complexity limit exceeded";
    }
    return "unknown regex error";
}

namespace detail {

namespace {

enum class UndoKind : u8 {
    CaptureStart = 0u,
    CaptureEnd,
    CaptureMatched,
    LoopIter,
    LoopEnterSp,
};

struct UndoEntry {
    UndoKind kind = UndoKind::CaptureStart;
    u32 index = 0u;
    usize prev_val = 0u;
};

struct ChoicePoint {
    u32 pc = 0u;
    usize sp = 0u;
    usize undo_len = 0u;
};

struct AssertFrame {
    AssertKind kind = AssertKind::LookaheadPos;
    u32 body_pc = 0u;
    u32 after_pc = 0u;
    usize outer_sp = 0u;
    usize outer_choice_base = 0u;
    usize outer_undo_base = 0u;
};

[[nodiscard]] bool match_char(char text_ch, char pat_ch, bool ignore_case) noexcept {
    if (text_ch == pat_ch) return true;
    if (!ignore_case) return false;
    return to_ascii_lower(text_ch) == to_ascii_lower(pat_ch);
}

[[nodiscard]] bool match_backref(
    StringRef text,
    usize sp,
    CaptureSpan cap,
    bool ignore_case,
    bool backward) noexcept {
    if (!cap.matched) return true;
    const usize len = cap.length();
    if (backward) {
        if (sp < len) return false;
        const StringRef prev = text.substr(cap.start, len);
        const StringRef cur = text.substr(sp - len, len);
        return ignore_case ? cur.equals_ignore_ascii_case(prev) : (cur == prev);
    }
    if (sp + len > text.size()) return false;
    const StringRef prev = text.substr(cap.start, len);
    const StringRef cur = text.substr(sp, len);
    return ignore_case ? cur.equals_ignore_ascii_case(prev) : (cur == prev);
}

} // namespace

bool exec_at(
    const Program &prog,
    StringRef text,
    usize start_pos,
    MutArrayRef<CaptureSpan> out_caps,
    Arena &scratch_arena,
    bool &hit_limit) noexcept {
    hit_limit = false;
    for (usize i = 0u; i < out_caps.size(); ++i) {
        out_caps[i] = CaptureSpan{};
    }
    if (start_pos > text.size()) {
        return false;
    }

    ArenaTemp frame_temp = scratch_arena.begin_temp();
    const usize num_loops = prog.loops.size();
    MutArrayRef<u32> loop_iters = scratch_arena.zero_slice<u32>(num_loops);
    MutArrayRef<usize> loop_enter_sp = scratch_arena.zero_slice<usize>(num_loops);

    ArenaArray<ChoicePoint> choice_stack(scratch_arena);
    ArenaArray<UndoEntry> undo_trail(scratch_arena);
    ArenaArray<AssertFrame> assert_stack(scratch_arena);

    auto unwind_undo = [&](usize target_len) noexcept {
        while (undo_trail.size() > target_len) {
            const UndoEntry e = undo_trail.back();
            undo_trail.pop_back();
            switch (e.kind) {
            case UndoKind::CaptureStart: out_caps[e.index].start = e.prev_val; break;
            case UndoKind::CaptureEnd: out_caps[e.index].end = e.prev_val; break;
            case UndoKind::CaptureMatched: out_caps[e.index].matched = (e.prev_val != 0u); break;
            case UndoKind::LoopIter: loop_iters[e.index] = as<u32>(e.prev_val); break;
            case UndoKind::LoopEnterSp: loop_enter_sp[e.index] = e.prev_val; break;
            }
        }
    };

    u32 pc = 0u;
    usize sp = start_pos;
    usize steps = 0u;

    auto try_backtrack = [&]() noexcept -> bool {
        while (true) {
            if (!assert_stack.empty()) {
                AssertFrame &af = assert_stack.back();
                if (choice_stack.size() > af.outer_choice_base) {
                    const ChoicePoint cp = choice_stack.back();
                    choice_stack.pop_back();
                    unwind_undo(cp.undo_len);
                    pc = cp.pc;
                    sp = cp.sp;
                    return true;
                }
                unwind_undo(af.outer_undo_base);
                const AssertKind ak = af.kind;
                const u32 after_pc = af.after_pc;
                const usize outer_sp = af.outer_sp;
                assert_stack.pop_back();
                if (ak == AssertKind::LookaheadNeg || ak == AssertKind::LookbehindNeg) {
                    pc = after_pc;
                    sp = outer_sp;
                    return true;
                }
                continue;
            }
            if (choice_stack.empty()) {
                return false;
            }
            const ChoicePoint cp = choice_stack.back();
            choice_stack.pop_back();
            unwind_undo(cp.undo_len);
            pc = cp.pc;
            sp = cp.sp;
            return true;
        }
    };

    while (true) {
        if (++steps > kMaxExecutionSteps) {
            hit_limit = true;
            return false;
        }

        const Instr &ins = prog.code[pc];
        bool ok = true;

        switch (ins.op) {
        case Op::Match:
            out_caps[0] = CaptureSpan{start_pos, sp, true};
            return true;

        case Op::AssertEnd: {
            KEEL_ASSERT(!assert_stack.empty());
            AssertFrame &af = assert_stack.back();
            const AssertKind ak = af.kind;
            const u32 after_pc = af.after_pc;
            const usize outer_sp = af.outer_sp;
            const usize outer_cb = af.outer_choice_base;
            const usize outer_ub = af.outer_undo_base;
            assert_stack.pop_back();
            if (ak == AssertKind::LookaheadPos || ak == AssertKind::LookbehindPos) {
                choice_stack.resize(outer_cb);
                pc = after_pc;
                sp = outer_sp;
            } else {
                choice_stack.resize(outer_cb);
                unwind_undo(outer_ub);
                ok = false;
            }
            break;
        }

        case Op::Char: {
            const bool backward = (ins.flag & kFlagBackward) != 0u;
            const bool icase = (ins.flag & kFlagIgnoreCase) != 0u;
            if (backward) {
                if (sp > 0u && match_char(text[sp - 1u], ins.ch, icase)) {
                    --sp;
                    ++pc;
                } else {
                    ok = false;
                }
            } else {
                if (sp < text.size() && match_char(text[sp], ins.ch, icase)) {
                    ++sp;
                    ++pc;
                } else {
                    ok = false;
                }
            }
            break;
        }

        case Op::Any: {
            const bool backward = (ins.flag & kFlagBackward) != 0u;
            const bool dot_all = (ins.flag & kFlagDotAll) != 0u;
            if (backward) {
                if (sp > 0u && (dot_all || !is_line_terminator(text[sp - 1u]))) {
                    --sp;
                    ++pc;
                } else {
                    ok = false;
                }
            } else {
                if (sp < text.size() && (dot_all || !is_line_terminator(text[sp]))) {
                    ++sp;
                    ++pc;
                } else {
                    ok = false;
                }
            }
            break;
        }

        case Op::Class: {
            const bool backward = (ins.flag & kFlagBackward) != 0u;
            if (backward) {
                if (sp > 0u && prog.classes[ins.arg0].test(as<u8>(text[sp - 1u]))) {
                    --sp;
                    ++pc;
                } else {
                    ok = false;
                }
            } else {
                if (sp < text.size() && prog.classes[ins.arg0].test(as<u8>(text[sp]))) {
                    ++sp;
                    ++pc;
                } else {
                    ok = false;
                }
            }
            break;
        }

        case Op::AnchorStart:
            if (sp == 0u || ((ins.flag & kFlagMultiline) != 0u && is_line_terminator(text[sp - 1u]))) {
                ++pc;
            } else {
                ok = false;
            }
            break;

        case Op::AnchorEnd:
            if (sp == text.size() || ((ins.flag & kFlagMultiline) != 0u && sp < text.size() && is_line_terminator(text[sp]))) {
                ++pc;
            } else {
                ok = false;
            }
            break;

        case Op::WordBoundary:
        case Op::NotWordBoundary: {
            const bool prev_w = (sp > 0u) && is_word_byte(text[sp - 1u]);
            const bool curr_w = (sp < text.size()) && is_word_byte(text[sp]);
            const bool is_b = (prev_w != curr_w);
            if ((ins.op == Op::WordBoundary) ? is_b : !is_b) {
                ++pc;
            } else {
                ok = false;
            }
            break;
        }

        case Op::Backref: {
            const u32 g = ins.arg0;
            const bool backward = (ins.flag & kFlagBackward) != 0u;
            const bool icase = (ins.flag & kFlagIgnoreCase) != 0u;
            const CaptureSpan cap = (g < out_caps.size()) ? out_caps[g] : CaptureSpan{};
            if (match_backref(text, sp, cap, icase, backward)) {
                if (backward) sp -= cap.length();
                else sp += cap.length();
                ++pc;
            } else {
                ok = false;
            }
            break;
        }

        case Op::Jump:
            pc = ins.arg0;
            break;

        case Op::Split:
            choice_stack.push_back(ChoicePoint{ins.arg1, sp, undo_trail.size()});
            pc = ins.arg0;
            break;

        case Op::SaveStart: {
            const u32 g = ins.arg0;
            undo_trail.push_back(UndoEntry{UndoKind::CaptureStart, g, out_caps[g].start});
            out_caps[g].start = sp;
            if ((ins.flag & kFlagBackward) != 0u) {
                undo_trail.push_back(UndoEntry{UndoKind::CaptureMatched, g, out_caps[g].matched ? 1u : 0u});
                out_caps[g].matched = true;
            }
            ++pc;
            break;
        }

        case Op::SaveEnd: {
            const u32 g = ins.arg0;
            undo_trail.push_back(UndoEntry{UndoKind::CaptureEnd, g, out_caps[g].end});
            out_caps[g].end = sp;
            if ((ins.flag & kFlagBackward) == 0u) {
                undo_trail.push_back(UndoEntry{UndoKind::CaptureMatched, g, out_caps[g].matched ? 1u : 0u});
                out_caps[g].matched = true;
            }
            ++pc;
            break;
        }

        case Op::ResetCaptures:
            for (u32 g = ins.arg0; g <= ins.arg1; ++g) {
                if (out_caps[g].matched || out_caps[g].start != 0u || out_caps[g].end != 0u) {
                    undo_trail.push_back(UndoEntry{UndoKind::CaptureStart, g, out_caps[g].start});
                    undo_trail.push_back(UndoEntry{UndoKind::CaptureEnd, g, out_caps[g].end});
                    undo_trail.push_back(UndoEntry{UndoKind::CaptureMatched, g, out_caps[g].matched ? 1u : 0u});
                    out_caps[g] = CaptureSpan{};
                }
            }
            ++pc;
            break;

        case Op::LoopInit: {
            const u32 lid = ins.arg0;
            undo_trail.push_back(UndoEntry{UndoKind::LoopIter, lid, as<usize>(loop_iters[lid])});
            undo_trail.push_back(UndoEntry{UndoKind::LoopEnterSp, lid, loop_enter_sp[lid]});
            loop_iters[lid] = 0u;
            loop_enter_sp[lid] = sp;
            ++pc;
            break;
        }

        case Op::LoopCheck: {
            const LoopMeta &lm = prog.loops[ins.arg0];
            const u32 cur_iter = loop_iters[ins.arg0];
            if (cur_iter < lm.min_count) {
                pc = lm.body_pc;
            } else if (lm.max_count != kUnboundedCount && cur_iter >= lm.max_count) {
                pc = lm.after_pc;
            } else if (lm.greedy) {
                choice_stack.push_back(ChoicePoint{lm.after_pc, sp, undo_trail.size()});
                pc = lm.body_pc;
            } else {
                choice_stack.push_back(ChoicePoint{lm.body_pc, sp, undo_trail.size()});
                pc = lm.after_pc;
            }
            break;
        }

        case Op::LoopBodyEnter: {
            const u32 lid = ins.arg0;
            undo_trail.push_back(UndoEntry{UndoKind::LoopEnterSp, lid, loop_enter_sp[lid]});
            loop_enter_sp[lid] = sp;
            ++pc;
            break;
        }

        case Op::LoopStep: {
            const u32 lid = ins.arg0;
            const LoopMeta &lm = prog.loops[lid];
            if (loop_iters[lid] >= lm.min_count && sp == loop_enter_sp[lid]) {
                ok = false;
            } else {
                undo_trail.push_back(UndoEntry{UndoKind::LoopIter, lid, as<usize>(loop_iters[lid])});
                loop_iters[lid] += 1u;
                pc = ins.arg1;
            }
            break;
        }

        case Op::AssertBegin: {
            const AssertMeta &am = prog.asserts[ins.arg0];
            assert_stack.push_back(AssertFrame{
                am.kind, am.body_pc, am.after_pc, sp,
                choice_stack.size(), undo_trail.size()});
            pc = am.body_pc;
            break;
        }
        }

        if (!ok && !try_backtrack()) {
            return false;
        }
    }
}

bool find_next_match(
    const Program &prog,
    StringRef text,
    usize from_pos,
    MutArrayRef<CaptureSpan> out_caps,
    Arena &scratch_arena) noexcept {
    if (from_pos > text.size()) {
        return false;
    }
    if (prog.anchored_start && from_pos > 0u) {
        return false;
    }
    const usize limit_pos = prog.anchored_start ? 0u : text.size();
    for (usize pos = from_pos; pos <= limit_pos; ++pos) {
        bool hit_limit = false;
        if (exec_at(prog, text, pos, out_caps, scratch_arena, hit_limit)) {
            if (prog.opts.no_empty_match && out_caps[0].length() == 0u) {
                continue;
            }
            return true;
        }
        if (hit_limit) {
            return false;
        }
    }
    return false;
}

} // namespace detail

Regex::Regex(UniquePtr<detail::Program> prog) noexcept : m_prog(keel::move(prog)) {}
Regex::~Regex() noexcept = default;
Regex::Regex(Regex &&) noexcept = default;
Regex &Regex::operator=(Regex &&) noexcept = default;

Result<Regex, RegexError> Regex::compile(
    StringRef pattern,
    RegexOptions opts,
    Allocator *alloc) noexcept {
    auto compiled = detail::compile_program(pattern, opts, alloc);
    if (compiled.is_err()) {
        return compiled.error();
    }
    return Regex(keel::move(compiled.value()));
}

usize Regex::capture_count() const noexcept {
    return m_prog ? m_prog->capture_count : 0u;
}

ArrayRef<NamedGroup> Regex::named_groups() const noexcept {
    if (!m_prog) return ArrayRef<NamedGroup>{};
    return m_prog->named_groups.as_ref();
}

bool Regex::is_match(StringRef text) const noexcept {
    if (!m_prog) return false;
    ArenaTemp scratch = get_scratch();
    const usize ncaps = m_prog->capture_count + 1u;
    MutArrayRef<CaptureSpan> caps = scratch.arena().alloc_slice<CaptureSpan>(ncaps);
    return detail::find_next_match(*m_prog, text, 0u, caps, scratch.arena());
}

Optional<RegexMatch> Regex::find(StringRef text, usize start_pos, Allocator *alloc) const {
    if (!m_prog || start_pos > text.size()) {
        return kNullOpt;
    }
    Allocator *mr = detail::resolve_alloc(alloc);
    ArenaTemp scratch = get_scratch(mr);
    const usize ncaps = m_prog->capture_count + 1u;
    MutArrayRef<CaptureSpan> caps = scratch.arena().alloc_slice<CaptureSpan>(ncaps);
    if (!detail::find_next_match(*m_prog, text, start_pos, caps, scratch.arena())) {
        return kNullOpt;
    }
    Array<CaptureSpan> out_caps(mr);
    out_caps.append(ArrayRef<CaptureSpan>(caps.data(), ncaps));
    return RegexMatch(caps[0], keel::move(out_caps));
}

Array<RegexMatch> Regex::find_all(StringRef text, Allocator *alloc) const {
    Allocator *mr = detail::resolve_alloc(alloc);
    Array<RegexMatch> results(mr);
    if (!m_prog) return results;

    ArenaTemp scratch = get_scratch(mr);
    const usize ncaps = m_prog->capture_count + 1u;
    MutArrayRef<CaptureSpan> caps = scratch.arena().alloc_slice<CaptureSpan>(ncaps);

    usize pos = 0u;
    while (pos <= text.size()) {
        if (!detail::find_next_match(*m_prog, text, pos, caps, scratch.arena())) {
            break;
        }
        Array<CaptureSpan> out_caps(mr);
        out_caps.append(ArrayRef<CaptureSpan>(caps.data(), ncaps));
        const CaptureSpan full = caps[0];
        results.emplace_back(full, keel::move(out_caps));
        pos = (full.length() == 0u) ? (full.end + 1u) : full.end;
    }
    return results;
}

} // namespace keel::regex
