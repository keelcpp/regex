#include "keel/arena.h"
#include "keel/format.h"
#include "keel/io.h"
#include "keel/memory_diag.h"
#include "keel/regex.h"
#include "keel/time.h"

namespace {

using namespace keel;
using namespace keel::regex;

i32 g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            keel::eprintln("FAIL [line {}]: {}", __LINE__, #cond);                                 \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

[[nodiscard]] Regex must_compile(StringRef pattern, RegexOptions opts = {}, Allocator *alloc = nullptr) {
    auto res = Regex::compile(pattern, opts, alloc);
    if (res.is_err()) {
        keel::eprintln("FAIL compile '{}' err={} off={}", pattern, as<u32>(res.error().code), res.error().offset);
        ++g_failures;
        return Regex{};
    }
    return keel::move(res.value());
}

void check_match_caps(
    i32 line,
    StringRef pattern,
    RegexOptions opts,
    StringRef text,
    bool expect_hit,
    ArrayRef<CaptureSpan> expected_caps) {
    auto res = Regex::compile(pattern, opts);
    if (res.is_err()) {
        keel::eprintln("FAIL [line {}] compile '{}' err={}", line, pattern, as<u32>(res.error().code));
        ++g_failures;
        return;
    }
    const Regex &re = res.value();
    auto m = re.find(text);
    if (!expect_hit) {
        if (m.has_value()) {
            keel::eprintln("FAIL [line {}] expected no match for '{}' on '{}' got [{}, {})",
                           line, pattern, text, m->full.start, m->full.end);
            ++g_failures;
        }
        return;
    }
    if (!m.has_value()) {
        keel::eprintln("FAIL [line {}] expected match for '{}' on '{}'", line, pattern, text);
        ++g_failures;
        return;
    }
    if (m->captures.size() != expected_caps.size()) {
        keel::eprintln("FAIL [line {}] capture count mismatch for '{}': got {} expected {}",
                       line, pattern, m->captures.size(), expected_caps.size());
        ++g_failures;
        return;
    }
    for (usize i = 0u; i < expected_caps.size(); ++i) {
        if (!(m->captures[i] == expected_caps[i])) {
            keel::eprintln("FAIL [line {}] cap[{}] mismatch for '{}' on '{}': got ({},{},{}) exp ({},{},{})",
                           line, i, pattern, text,
                           m->captures[i].matched ? 1 : 0, m->captures[i].start, m->captures[i].end,
                           expected_caps[i].matched ? 1 : 0, expected_caps[i].start, expected_caps[i].end);
            ++g_failures;
        }
    }
}

void check_err(i32 line, StringRef pattern, RegexErrorCode code, usize expected_off = kInvalidIndex) {
    auto res = Regex::compile(pattern);
    if (res.is_ok()) {
        keel::eprintln("FAIL [line {}] expected error {} for '{}'", line, as<u32>(code), pattern);
        ++g_failures;
        return;
    }
    if (res.error().code != code) {
        keel::eprintln("FAIL [line {}] wrong error code for '{}': got {} expected {}",
                       line, pattern, as<u32>(res.error().code), as<u32>(code));
        ++g_failures;
    }
    if (expected_off != kInvalidIndex && res.error().offset != expected_off) {
        keel::eprintln("FAIL [line {}] wrong error offset for '{}': got {} expected {}",
                       line, pattern, res.error().offset, expected_off);
        ++g_failures;
    }
}

void test_fowler_and_nullsubexpr() {
    // Classic Fowler / AT&T basic, nullsubexpr & repetition patterns (leftmost-first ECMAScript semantics)
    {
        const CaptureSpan exp[] = {{1u, 3u, true}, {1u, 2u, true}, {2u, 3u, true}};
        check_match_caps(__LINE__, "(a|b)(b|c)", {}, "xabcy", true, exp);
    }
    {
        // Leftmost-first alternation prefers 'a' over 'ab' unless remainder forces backtrack
        const CaptureSpan exp1[] = {{0u, 1u, true}, {0u, 1u, true}};
        check_match_caps(__LINE__, "(a|ab)", {}, "ab", true, exp1);

        const CaptureSpan exp2[] = {{0u, 2u, true}, {0u, 2u, true}};
        check_match_caps(__LINE__, "(a|ab)$", {}, "ab", true, exp2);

        const CaptureSpan exp3[] = {{0u, 2u, true}, {0u, 1u, true}, {1u, 2u, true}};
        check_match_caps(__LINE__, "(a|ab)(b|bc)", {}, "abc", true, exp3);
    }
    {
        // Nullsubexpr capture semantics (ECMA-262 RepeatMatcher)
        const CaptureSpan e_star_star[] = {{0u, 0u, true}, {0u, 0u, false}};
        check_match_caps(__LINE__, "(a*)*", {}, "", true, e_star_star);

        const CaptureSpan e_star_plus[] = {{0u, 0u, true}, {0u, 0u, true}};
        check_match_caps(__LINE__, "(a*)+", {}, "", true, e_star_plus);

        const CaptureSpan e_opt_empty[] = {{0u, 0u, true}, {0u, 0u, false}};
        check_match_caps(__LINE__, "(a*)?", {}, "", true, e_opt_empty);

        const CaptureSpan e_nested_q[] = {{0u, 1u, true}, {0u, 1u, true}, {0u, 1u, true}};
        check_match_caps(__LINE__, "((a?)*)*", {}, "a", true, e_nested_q);

        const CaptureSpan e_aba[] = {{0u, 3u, true}, {2u, 3u, true}, {2u, 3u, true}};
        check_match_caps(__LINE__, "((a)|b)+", {}, "aba", true, e_aba);
        const CaptureSpan e_ab[] = {{0u, 2u, true}, {1u, 2u, true}, {0u, 0u, false}};
        check_match_caps(__LINE__, "((a)|b)+", {}, "ab", true, e_ab);

        const CaptureSpan e_multi_a[] = {{0u, 2u, true}, {0u, 2u, true}, {0u, 1u, true}, {0u, 0u, false}, {1u, 2u, true}};
        check_match_caps(__LINE__, "((a+)?(b+)?(c))*", {}, "ac", true, e_multi_a);
    }
    {
        // Capture reset across quantifier iterations
        const CaptureSpan exp_real[] = {{0u, 3u, true}, {0u, 0u, false}, {0u, 0u, false}, {2u, 3u, true}};
        check_match_caps(__LINE__, "(?:(a)|(b)|(c))+", {}, "abc", true, exp_real);

        const CaptureSpan exp_zero[] = {{1u, 2u, true}, {0u, 0u, false}};
        check_match_caps(__LINE__, "(a){0}b", {}, "ab", true, exp_zero);

        const CaptureSpan exp_bound[] = {{0u, 7u, true}, {6u, 7u, true}};
        const CaptureSpan exp_abc[] = {{0u, 3u, true}, {1u, 2u, true}};
        check_match_caps(__LINE__, "([a-z]){2,4}c", {}, "abcdec", true, exp_abc);
        check_match_caps(__LINE__, "^([a-z]{1,2}){2,4}$", {}, "abcdefg", true, exp_bound);
    }
    {
        // Greedy vs lazy quantifier backtracking
        const CaptureSpan exp1[] = {{0u, 3u, true}, {0u, 1u, true}, {1u, 3u, true}};
        check_match_caps(__LINE__, "(a+?)(a+)", {}, "aaa", true, exp1);

        const CaptureSpan exp2[] = {{0u, 3u, true}, {0u, 3u, true}, {3u, 3u, true}};
        check_match_caps(__LINE__, "(a*)(a*)", {}, "aaa", true, exp2);

        const CaptureSpan exp3[] = {{0u, 1u, true}, {0u, 0u, false}};
        check_match_caps(__LINE__, "(a)??b", {}, "b", true, exp3);

        const CaptureSpan exp4[] = {{0u, 2u, true}, {0u, 1u, true}};
        check_match_caps(__LINE__, "(a)??b", {}, "ab", true, exp4);
    }
}

void test_ecmascript_semantics() {
    // Lookbehind right-to-left execution & capture semantics
    {
        const CaptureSpan exp1[] = {{2u, 3u, true}, {1u, 2u, true}};
        check_match_caps(__LINE__, "(?<=(a|ba))c", {}, "bac", true, exp1);

        const CaptureSpan exp2[] = {{3u, 4u, true}, {2u, 3u, true}};
        check_match_caps(__LINE__, "(?<=(a+?))b", {}, "aaab", true, exp2);

        const CaptureSpan exp3[] = {{1u, 4u, true}, {0u, 1u, true}, {1u, 4u, true}};
        check_match_caps(__LINE__, R"((?<=(\d+))(\d+))", {}, "1053", true, exp3);

        const CaptureSpan exp4[] = {{2u, 3u, true}, {1u, 2u, true}};
        check_match_caps(__LINE__, R"((?<=\1(a))b)", {}, "aab", true, exp4);

        const CaptureSpan exp5_ok[] = {{4u, 5u, true}, {0u, 4u, true}};
        check_match_caps(__LINE__, "(?<=([a-z]+))e", {}, "abcde", true, exp5_ok);

        const CaptureSpan exp_nested[] = {{3u, 4u, true}, {0u, 1u, true}};
        check_match_caps(__LINE__, "(?<=(?=(a))[a-z]+)d", {}, "abcd", true, exp_nested);

        // Lookahead quantified (valid in ECMA-262) & lookbehind nested in lookahead
        const CaptureSpan exp_la_q[] = {{0u, 3u, true}, {0u, 1u, true}};
        check_match_caps(__LINE__, "(?=(a))+abc", {}, "abc", true, exp_la_q);

        const CaptureSpan exp_lb_in_la[] = {{1u, 2u, true}};
        check_match_caps(__LINE__, "(?=(?<=a)b)b", {}, "ab", true, exp_lb_in_la);

        // Negative lookaround unwinds captures inside failed attempt
        const CaptureSpan exp_neg_unwind[] = {{0u, 2u, true}, {0u, 0u, false}};
        check_match_caps(__LINE__, "(?!(a)b)ac", {}, "ac", true, exp_neg_unwind);
        check_match_caps(__LINE__, "(?<!(x)y)ab", {}, "xyab", false, {});
        const CaptureSpan exp_nlb[] = {{2u, 4u, true}, {0u, 0u, false}};
        check_match_caps(__LINE__, "(?<!(x)y)ab", {}, "zzab", true, exp_nlb);
    }

    // Forward, self, and named backreferences
    {
        const CaptureSpan exp_bba[] = {{0u, 3u, true}, {2u, 3u, true}, {0u, 0u, false}};
        check_match_caps(__LINE__, R"((\2a|(b))+)", {}, "bba", true, exp_bba);

        const CaptureSpan exp_k[] = {{0u, 2u, true}, {0u, 1u, true}};
        check_match_caps(__LINE__, R"((?<ch>[a-z])\k<ch>)", {}, "aa", true, exp_k);
        check_match_caps(__LINE__, R"((?<ch>[a-z])\k<ch>)", {.ignore_case = true}, "aA", true, exp_k);
        check_match_caps(__LINE__, R"(\k<late>(?<late>ok))", {}, "ok", true, {{0u, 2u, true}, {0u, 2u, true}});
    }

    // \r and \n line terminators & classes
    {
        const RegexOptions ml{.multiline = true};
        const RegexOptions ds{.dot_all = true};
        CHECK(must_compile("^b$", ml).is_match("a\rb\rc"));
        CHECK(must_compile("^$", ml).is_match("a\r\nb"));
        CHECK(!must_compile("a.b").is_match("a\rb"));
        CHECK(must_compile("a.b", ds).is_match("a\rb"));

        CHECK(!must_compile("[]").is_match("a"));
        CHECK(must_compile("^[^]$", ds).is_match("\r"));
        CHECK(must_compile("^[^]$").is_match("\n"));
        CHECK(must_compile("^[a-c-e]+$").is_match("abc-e"));
        CHECK(!must_compile("^[a-c-e]+$").is_match("d"));
        CHECK(must_compile(R"(^[\cA\cZ\ca\u0041\x7f\0]+$)").is_match(StringRef("\x01\x1a\x01" "A\x7f\0", 6u)));
    }

    // split & replace edge cases
    {
        auto emp = must_compile("(?:)");
        CHECK(emp.split("").empty());
        auto sp_ab = emp.split("ab");
        CHECK(sp_ab.size() == 2u && sp_ab[0] == "a" && sp_ab[1] == "b");
        auto sp_a = emp.split("a");
        CHECK(sp_a.size() == 1u && sp_a[0] == "a");

        auto sp_astar = must_compile("a*").split("aba");
        CHECK(sp_astar.size() == 3u && sp_astar[0] == "" && sp_astar[1] == "b" && sp_astar[2] == "");

        auto sp_comma = must_compile(",").split("a,b,c", true);
        CHECK(sp_comma.size() == 2u && sp_comma[0] == "a" && sp_comma[1] == "b,c");

        CHECK(emp.split("", true).empty());
        auto sp_emp_once = emp.split("abc", true);
        CHECK(sp_emp_once.size() == 2u && sp_emp_once[0] == "a" && sp_emp_once[1] == "bc");
        auto sp_wb_once = must_compile(R"(\b)").split("122", true);
        CHECK(sp_wb_once.size() == 1u && sp_wb_once[0] == "122");

        // Additional Test262/V8 edge regressions
        check_match_caps(__LINE__, "(?=(a))*", {}, "a", true, {{0u, 0u, true}, {0u, 0u, false}});
        check_match_caps(__LINE__, "(?=(a))+", {}, "a", true, {{0u, 0u, true}, {0u, 1u, true}});
        check_match_caps(__LINE__, "(?=(a)){2}", {}, "a", true, {{0u, 0u, true}, {0u, 1u, true}});
        CHECK(must_compile("^[Z-a]+$", {.ignore_case = true}).is_match(R"(Z[\]^_`aAz)"));
        check_match_caps(__LINE__, R"((?<=(\w+)\1)!)", {}, "abab!", true, {{4u, 5u, true}, {0u, 4u, true}});
        check_match_caps(__LINE__, R"(([a-z])(?<=\1)b)", {}, "ab", true, {{0u, 2u, true}, {0u, 1u, true}});
        check_match_caps(__LINE__, "((a)?)+", {}, "a", true, {{0u, 1u, true}, {0u, 1u, true}, {0u, 1u, true}});
        check_match_caps(__LINE__, "((a)??)+", {}, "a", true, {{0u, 1u, true}, {0u, 1u, true}, {0u, 1u, true}});

        auto rep_re = must_compile("(a)(b)?");
        CHECK(rep_re.replace("a", "$0|$00|$01|$02|$1|$2|$12|$9|$<m>|$<") == "$0|$00|a||a||a2|$9|$<m>|$<");

        auto rep_named = must_compile("(?<first>a)(b)?");
        CHECK(rep_named.replace("a", "$<first>:$<missing>:$<unclosed") == "a::$<unclosed");
        CHECK(rep_re.replace("aba", "[$&:$`:$']", true) == "[ab::a]a");
    }
}

void test_errors_binary_and_limits() {
    using EC = RegexErrorCode;
    check_err(__LINE__, "(abc", EC::UnmatchedParen, 0u);
    check_err(__LINE__, "abc)", EC::UnmatchedParen, 3u);
    check_err(__LINE__, "[abc", EC::UnmatchedBracket, 0u);
    check_err(__LINE__, "[^", EC::UnmatchedBracket, 0u);
    check_err(__LINE__, "a{2,3", EC::UnmatchedBrace, 1u);
    check_err(__LINE__, "a{3,2}", EC::InvalidQuantifier, 1u);
    check_err(__LINE__, "a{1000001}", EC::InvalidQuantifier, 1u);
    check_err(__LINE__, "*abc", EC::InvalidQuantifier, 0u);
    check_err(__LINE__, "a**", EC::InvalidQuantifier, 2u);
    check_err(__LINE__, "^*", EC::InvalidQuantifier, 1u);
    check_err(__LINE__, "$+", EC::InvalidQuantifier, 1u);
    check_err(__LINE__, R"(\b?)", EC::InvalidQuantifier, 2u);
    check_err(__LINE__, "(?<=a)*", EC::InvalidQuantifier, 6u);
    check_err(__LINE__, "[z-a]", EC::InvalidRange, 1u);
    check_err(__LINE__, R"([\d-a])", EC::InvalidRange, 1u);
    check_err(__LINE__, R"([a-\w])", EC::InvalidRange, 1u);
    check_err(__LINE__, R"(\x4Z)", EC::InvalidEscape, 0u);
    check_err(__LINE__, R"(\u0100)", EC::InvalidEscape, 0u);
    check_err(__LINE__, R"(\u{41})", EC::InvalidEscape, 0u);
    check_err(__LINE__, R"(\01)", EC::InvalidEscape, 0u);
    check_err(__LINE__, R"(\c1)", EC::InvalidEscape, 0u);
    check_err(__LINE__, R"(\z)", EC::InvalidEscape, 0u);
    check_err(__LINE__, "(?", EC::UnexpectedEnd, 2u);
    check_err(__LINE__, "(?<", EC::InvalidGroup, 0u);
    check_err(__LINE__, "(?<>a)", EC::InvalidGroup, 0u);
    check_err(__LINE__, "(?<1a>a)", EC::InvalidGroup, 0u);
    check_err(__LINE__, "(?<x>a)(?<x>b)", EC::InvalidGroup, 7u);
    check_err(__LINE__, "(?<x>a)|(?<x>b)", EC::InvalidGroup, 8u);
    check_err(__LINE__, "(?P<x>a)", EC::InvalidGroup, 0u);
    check_err(__LINE__, R"(\1)", EC::InvalidBackref, 0u);
    check_err(__LINE__, R"((a)\2)", EC::InvalidBackref, 3u);
    check_err(__LINE__, R"(\k<missing>)", EC::InvalidBackref, 0u);
    check_err(__LINE__, R"(\k<>)", EC::InvalidBackref, 0u);

    // kMaxCaptures (255 ok, 256 -> ComplexityLimit)
    String ok_caps;
    for (u32 i = 0u; i < 255u; ++i) ok_caps.append("(a)");
    auto ok_255 = Regex::compile(ok_caps.as_ref());
    CHECK(ok_255.is_ok() && ok_255.value().capture_count() == 255u);
    ok_caps.append("(a)");
    check_err(__LINE__, ok_caps.as_ref(), EC::ComplexityLimit);

    // kMaxBytecodeOps guard
    String big_pat;
    for (u32 i = 0u; i < 15000u; ++i) big_pat.append("a|b|c|");
    big_pat.push_back('d');
    check_err(__LINE__, big_pat.as_ref(), EC::ComplexityLimit);

    // Binary \0 and full 0x00..0xFF sweep
    String all_bytes;
    all_bytes.reserve(256u);
    for (u32 b = 0u; b < 256u; ++b) {
        all_bytes.push_back(as<char>(as<u8>(b)));
    }
    auto any_byte = must_compile(R"(^[\x00-\xff]+$)");
    CHECK(any_byte.is_match(all_bytes.as_ref()));
    auto null_pat = must_compile(StringRef("a\0b", 3u));
    CHECK(null_pat.is_match(StringRef("xxa\0byy", 7u)));
    CHECK(!null_pat.is_match(StringRef("xxabyy", 6u)));

    // find start_pos & escape/wildcard helpers & moved-from Regex
    auto d = must_compile(R"(\d+)");
    auto fd = d.find("12-34", 2u);
    CHECK(fd.has_value() && fd->full.start == 3u && fd->full.end == 5u);
    CHECK(!d.find("12", 3u).has_value());

    String ascii_all;
    for (u32 c = 1u; c < 128u; ++c) ascii_all.push_back(as<char>(as<u8>(c)));
    const String esc_all = escape(ascii_all.as_ref());
    auto esc_re = must_compile(esc_all.as_ref());
    auto esc_m = esc_re.find(ascii_all.as_ref());
    CHECK(esc_m.has_value() && esc_m->full.start == 0u && esc_m->full.end == ascii_all.size());

    auto wc = must_compile(wildcard_to_regex("foo[1]?.txt*").as_ref());
    CHECK(wc.is_match("foo[1]A.txt.bak"));
    CHECK(!wc.is_match("foo1A.txt"));

    Regex moved_src = keel::move(d);
    CHECK(moved_src.is_valid() && !d.is_valid() && !static_cast<bool>(d));
    CHECK(!d.is_match("123"));
    CHECK(!d.find("123").has_value());
    CHECK(d.find_all("123").empty());
    auto moved_sp = d.split("abc");
    CHECK(moved_sp.size() == 1u && moved_sp[0] == "abc");
    CHECK(d.replace("abc", "x") == "abc");
}

void test_redos_corpus() {
    static constexpr StringRef kEvilPatterns[] = {
        "(a+)+$",
        "(a|aa)+$",
        "(a|a?)+$",
        "([a-zA-Z]+)*$",
        "(.*a){10}$",
        "^(([a-z])+.)+[A-Z]([a-z])+$",
        "^(a+)+b",
        "^(?:a+){2,}c",
        R"((\d+)*\d+x)",
        R"(^(?:\w+\s?)*$)",
        "(a*)*b",
        "(a|ab)*c",
        "([a-z]+)+[0-9]",
        "^(x+x+)+y",
        "([a-c]*)*d",
        R"((?<=(a+)+)b)",
        R"((?=(a+)+b)a+c)",
        R"((a+)\1+z)",
        "((a*)*)*b",
        "((?:a|a?)*)+z",
    };

    String non_matching;
    for (u32 i = 0u; i < 36u; ++i) non_matching.push_back('a');
    non_matching.push_back('!');

    const u64 t0 = monotonic_ns();
    for (usize i = 0u; i < (sizeof(kEvilPatterns) / sizeof(kEvilPatterns[0])); ++i) {
        auto re = must_compile(kEvilPatterns[i]);
        CHECK(!re.is_match(non_matching.as_ref()));
    }
    const u64 elapsed_ms = (monotonic_ns() - t0) / 1000000ULL;
#if defined(NDEBUG)
    constexpr u64 kMaxRedosMs = 500ULL;
#else
    constexpr u64 kMaxRedosMs = 3000ULL;
#endif
    const u64 max_redos_ms = (memory_diagnostics_mode() >= MemoryDiagMode::FullVerify) ? 10000ULL : kMaxRedosMs;
    CHECK(elapsed_ms < max_redos_ms);
}

void test_mutation_fuzzer() {
    u64 rng = 0x9E3779B97F4A7C15ULL;
    auto next_u64 = [&]() noexcept -> u64 {
        rng ^= rng << 13u;
        rng ^= rng >> 7u;
        rng ^= rng << 17u;
        return rng;
    };

    static constexpr StringRef kTokens[] = {
        "a", "b", ".", "^", "$", R"(\d)", R"(\D)", R"(\w)", R"(\W)", R"(\s)", R"(\S)",
        R"(\b)", R"(\B)", "(", ")", "(?:", "(?=", "(?!", "(?<=", "(?<!", "(?<g>",
        "*", "+", "?", "*?", "+?", "??", "{0,2}", "{1,3}?", "|", "[", "]", "[^", "-",
        R"(\1)", R"(\2)", R"(\k<g>)", R"(\x00)", R"(\u0061)", R"(\cA)", R"(\0)"
    };
    constexpr usize kTokCount = sizeof(kTokens) / sizeof(kTokens[0]);

    for (u32 iter = 0u; iter < 20000u; ++iter) {
        String pat;
        const u32 ntoks = 1u + as<u32>(next_u64() % 10u);
        for (u32 t = 0u; t < ntoks; ++t) {
            if ((next_u64() % 8u) == 0u) {
                pat.push_back(as<char>(as<u8>(next_u64() & 0xFFu)));
            } else {
                pat.append(kTokens[as<usize>(next_u64() % kTokCount)]);
            }
        }
        String text;
        const u32 tlen = as<u32>(next_u64() % 18u);
        for (u32 i = 0u; i < tlen; ++i) {
            static constexpr char kAlpha[] = "aabbc123 _-\r\n\0";
            text.push_back(kAlpha[as<usize>(next_u64() % (sizeof(kAlpha) - 1u))]);
        }
        RegexOptions opts{};
        const u64 f = next_u64();
        opts.ignore_case = (f & 1u) != 0u;
        opts.multiline = (f & 2u) != 0u;
        opts.dot_all = (f & 4u) != 0u;

        auto compiled = Regex::compile(pat.as_ref(), opts);
        if (compiled.is_ok()) {
            const Regex &re = compiled.value();
            keel::discard(re.is_match(text.as_ref()));
            auto all = re.find_all(text.as_ref());
            keel::unused(all);
            auto sp = re.split(text.as_ref());
            keel::unused(sp);
            auto rep = re.replace(text.as_ref(), "$&|$1|$<g>");
            keel::unused(rep);
        }
    }
}

void append_hex(String &dst, StringRef bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    for (usize i = 0u; i < bytes.size(); ++i) {
        const u8 b = as<u8>(bytes[i]);
        dst.push_back(kHex[(b >> 4u) & 0x0Fu]);
        dst.push_back(kHex[b & 0x0Fu]);
    }
}

[[nodiscard]] bool decode_hex(StringRef hex, String &out) {
    out.clear();
    if ((hex.size() & 1u) != 0u) return false;
    out.reserve(hex.size() / 2u);
    auto nibble = [](char c, u8 &v) noexcept -> bool {
        if (c >= '0' && c <= '9') { v = as<u8>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { v = as<u8>(c - 'a' + 10); return true; }
        if (c >= 'A' && c <= 'F') { v = as<u8>(c - 'A' + 10); return true; }
        return false;
    };
    for (usize i = 0u; i < hex.size(); i += 2u) {
        u8 hi = 0u;
        u8 lo = 0u;
        if (!nibble(hex[i], hi) || !nibble(hex[i + 1u], lo)) return false;
        out.push_back(as<char>((hi << 4u) | lo));
    }
    return true;
}

i32 run_eval_tsv() {
    String buf;
    u8 chunk[4096];
    while (true) {
        auto r = stdin_read(MutByteRef(chunk, sizeof(chunk)));
        if (r.is_err() || r.value() == 0u) break;
        buf.append(StringRef(reinterpret_cast<const char *>(chunk), r.value()));
    }

    String out;
    String pat;
    String text;
    String rep;

    usize line_start = 0u;
    const StringRef all(buf.as_ref());
    while (line_start < all.size()) {
        usize line_end = all.find('\n', line_start);
        if (line_end == kInvalidIndex) line_end = all.size();
        StringRef line = all.substr(line_start, line_end - line_start);
        line_start = (line_end < all.size()) ? (line_end + 1u) : line_end;
        if (!line.empty() && line[line.size() - 1u] == '\r') {
            line = line.substr(0u, line.size() - 1u);
        }
        if (line.empty()) continue;

        const usize t1 = line.find('\t', 0u);
        const usize t2 = (t1 == kInvalidIndex) ? kInvalidIndex : line.find('\t', t1 + 1u);
        const usize t3 = (t2 == kInvalidIndex) ? kInvalidIndex : line.find('\t', t2 + 1u);
        if (t1 == kInvalidIndex || t2 == kInvalidIndex || t3 == kInvalidIndex) {
            out.append("BAD_INPUT\n");
            continue;
        }
        const usize t4 = line.find('\t', t3 + 1u);

        const StringRef flags_str = line.substr(0u, t1);
        const StringRef pat_hex = line.substr(t1 + 1u, t2 - (t1 + 1u));
        const StringRef text_hex = line.substr(t2 + 1u, t3 - (t2 + 1u));
        const StringRef rep_hex = (t4 == kInvalidIndex) ? line.substr(t3 + 1u) : line.substr(t3 + 1u, t4 - (t3 + 1u));
        usize start_pos = 0u;
        if (t4 != kInvalidIndex) {
            const StringRef sp_str = line.substr(t4 + 1u);
            for (usize i = 0u; i < sp_str.size(); ++i) {
                if (sp_str[i] >= '0' && sp_str[i] <= '9') {
                    start_pos = start_pos * 10u + as<usize>(sp_str[i] - '0');
                }
            }
        }
        if (!decode_hex(pat_hex, pat) || !decode_hex(text_hex, text) || !decode_hex(rep_hex, rep)) {
            out.append("BAD_HEX\n");
            continue;
        }

        RegexOptions opts{};
        for (usize i = 0u; i < flags_str.size(); ++i) {
            if (flags_str[i] == 'i') opts.ignore_case = true;
            else if (flags_str[i] == 'm') opts.multiline = true;
            else if (flags_str[i] == 's') opts.dot_all = true;
        }

        out.clear();
        auto compiled = Regex::compile(pat.as_ref(), opts);
        if (compiled.is_err()) {
            format_into(out, "ERR\t{}\n", as<u32>(compiled.error().code));
            stdout_write(out.as_ref());
            continue;
        }

        const Regex &re = compiled.value();
        out.append("OK\t");
        out.push_back(re.is_match(text.as_ref()) ? '1' : '0');
        out.push_back('\t');

        auto m = re.find(text.as_ref());
        if (!m.has_value()) {
            out.push_back('-');
        } else {
            for (usize i = 0u; i < m->captures.size(); ++i) {
                if (i > 0u) out.push_back('|');
                const CaptureSpan &c = m->captures[i];
                if (!c.matched) {
                    out.append("-,-");
                } else {
                    format_into(out, "{},{}", c.start, c.end);
                }
            }
        }
        out.push_back('\t');

        auto all_m = re.find_all(text.as_ref());
        if (all_m.empty()) {
            out.push_back('-');
        } else {
            for (usize i = 0u; i < all_m.size(); ++i) {
                if (i > 0u) out.push_back(';');
                format_into(out, "{},{}", all_m[i].full.start, all_m[i].full.end);
            }
        }
        out.push_back('\t');

        auto sp = re.split(text.as_ref(), false);
        if (sp.empty()) {
            out.push_back('-');
        } else {
            for (usize i = 0u; i < sp.size(); ++i) {
                if (i > 0u) out.push_back(',');
                append_hex(out, sp[i]);
            }
        }
        out.push_back('\t');

        const String rep_all = re.replace(text.as_ref(), rep.as_ref(), false);
        append_hex(out, rep_all.as_ref());
        out.push_back('\t');

        const String rep_once = re.replace(text.as_ref(), rep.as_ref(), true);
        append_hex(out, rep_once.as_ref());
        out.push_back('\t');

        auto m_at = re.find(text.as_ref(), start_pos);
        if (!m_at.has_value()) {
            out.push_back('-');
        } else {
            for (usize i = 0u; i < m_at->captures.size(); ++i) {
                if (i > 0u) out.push_back('|');
                const CaptureSpan &c = m_at->captures[i];
                if (!c.matched) {
                    out.append("-,-");
                } else {
                    format_into(out, "{},{}", c.start, c.end);
                }
            }
        }
        out.push_back('\n');

        stdout_write(out.as_ref());
    }
    stdout_flush();
    return 0;
}

} // namespace

int main(int argc, char **argv) {
    if (argc >= 2 && StringRef(argv[1]) == "--eval-tsv") {
        return run_eval_tsv();
    }

    test_fowler_and_nullsubexpr();
    test_ecmascript_semantics();
    test_errors_binary_and_limits();
    test_redos_corpus();
    test_mutation_fuzzer();

    if (g_failures == 0) {
        keel::println("keel_regex conformance tests passed.");
        return 0;
    }
    return 1;
}
