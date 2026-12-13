#include "keel/regex.h"

#include "keel/arena.h"
#include "keel/format.h"

namespace {

keel::i32 g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            keel::eprintln("FAIL [line {}]: {}", __LINE__, #cond);                                 \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

[[nodiscard]] keel::regex::Regex must_compile(
    keel::StringRef pattern,
    keel::regex::RegexOptions opts = {},
    keel::Allocator *alloc = keel::default_allocator()) {
    auto res = keel::regex::Regex::compile(pattern, opts, alloc);
    CHECK(res.is_ok());
    return keel::move(res.value());
}

void test_basics_and_options() {
    auto re = must_compile("hel+o");
    CHECK(re.is_match("hello"));
    CHECK(re.is_match("xxheloYY"));
    CHECK(!re.is_match("heo"));

    auto dot_def = must_compile("a.b");
    CHECK(dot_def.is_match("axb"));
    CHECK(!dot_def.is_match("a\nb"));

    keel::regex::RegexOptions dot_opts{};
    dot_opts.dot_all = true;
    auto dot_all = must_compile("a.b", dot_opts);
    CHECK(dot_all.is_match("a\nb"));

    auto anch = must_compile("^abc$");
    CHECK(anch.is_match("abc"));
    CHECK(!anch.is_match("x\nabc\ny"));

    keel::regex::RegexOptions ml_opts{};
    ml_opts.multiline = true;
    auto ml = must_compile("^abc$", ml_opts);
    CHECK(ml.is_match("x\nabc\ny"));
    CHECK(!ml.is_match("x\nabcd\ny"));

    keel::regex::RegexOptions ic_opts{};
    ic_opts.ignore_case = true;
    auto ic = must_compile("Hello [a-c]+", ic_opts);
    CHECK(ic.is_match("hElLo AbC"));
    auto ic_neg = must_compile("[^a]", ic_opts);
    CHECK(!ic_neg.is_match("A"));
    CHECK(ic_neg.is_match("b"));
}

void test_escapes_and_classes() {
    auto esc = must_compile(R"(\d+\s+\w+\b\s+\x41\/\-\\)");
    CHECK(esc.is_match("123   foo_1 A/-\\"));
    CHECK(!esc.is_match("123   foo_1 B/-\\"));

    auto wb = must_compile(R"(\bcat\b)");
    CHECK(wb.is_match("a cat sat"));
    CHECK(!wb.is_match("scatter"));

    auto nwb = must_compile(R"(\Bcat\B)");
    CHECK(nwb.is_match("scatter"));
    CHECK(!nwb.is_match("a cat sat"));

    auto escaped_rbracket = must_compile(R"(^[\]a]+$)");
    CHECK(escaped_rbracket.is_match("]a]]"));
    CHECK(!escaped_rbracket.is_match("]b"));

    auto empty_class = must_compile("[]");
    CHECK(!empty_class.is_match("a"));
    CHECK(!empty_class.is_match(""));

    auto empty_neg_class = must_compile("^[^]+$");
    CHECK(empty_neg_class.is_match("a\nb\rc"));

    auto trail_dash = must_compile("^[a-]+$");
    CHECK(trail_dash.is_match("a-a-"));
    auto lead_dash = must_compile("^[-a]+$");
    CHECK(lead_dash.is_match("-a-"));

    auto lit_lbracket = must_compile("^[a[b]+$");
    CHECK(lit_lbracket.is_match("a[b"));

    auto ecma_escapes = must_compile(R"(^\cA\u0041\0$)");
    CHECK(ecma_escapes.is_match(keel::StringRef("\x01" "A\0", 3u)));

    keel::regex::RegexOptions ml_cr_opts{};
    ml_cr_opts.multiline = true;
    CHECK(must_compile("^b$", ml_cr_opts).is_match("a\rb\rc"));
    CHECK(!must_compile("a.b").is_match("a\rb"));
}

void test_groups_quantifiers_and_backrefs() {
    auto re = must_compile(R"((?<word>[a-z]+)\s+\1)", {.ignore_case = true});
    CHECK(re.capture_count() == 1u);
    CHECK(re.named_groups().size() == 1u);
    CHECK(re.named_groups()[0].name == "word");
    CHECK(re.named_groups()[0].group_index == 1u);

    auto m = re.find("hello HELLO world");
    CHECK(m.has_value());
    CHECK(m->full.start == 0u);
    CHECK(m->full.end == 11u);
    CHECK(m->captures.size() == 2u);
    CHECK(m->captures[1].start == 0u);
    CHECK(m->captures[1].end == 5u);

    auto noncap = must_compile("(?:foo|bar)-(baz)");
    CHECK(noncap.capture_count() == 1u);
    auto m2 = noncap.find("bar-baz");
    CHECK(m2.has_value());
    CHECK(m2->captures[1].start == 4u);
    CHECK(m2->captures[1].end == 7u);

    auto lazy = must_compile("a+?b");
    auto ml = lazy.find("aaab");
    CHECK(ml.has_value());
    CHECK(ml->full.start == 0u);
    CHECK(ml->full.end == 4u);

    auto lazy2 = must_compile("a+?");
    auto ml2 = lazy2.find("aaa");
    CHECK(ml2.has_value());
    CHECK(ml2->full.start == 0u);
    CHECK(ml2->full.end == 1u);

    auto braced = must_compile("^a{2,4}$");
    CHECK(!braced.is_match("a"));
    CHECK(braced.is_match("aa"));
    CHECK(braced.is_match("aaaa"));
    CHECK(!braced.is_match("aaaaa"));

    auto rep_reset = must_compile("((a)|b)+");
    auto mr = rep_reset.find("ab");
    CHECK(mr.has_value());
    CHECK(mr->captures.size() == 3u);
    CHECK(mr->captures[1].matched);
    CHECK(mr->captures[1].start == 1u);
    CHECK(mr->captures[1].end == 2u);
    CHECK(!mr->captures[2].matched);

    auto empty_rep = must_compile("(a*)*");
    auto me = empty_rep.find("");
    CHECK(me.has_value());
    CHECK(me->full.length() == 0u);
    CHECK(!me->captures[1].matched);

    auto empty_plus = must_compile("(a*)+");
    auto mep = empty_plus.find("");
    CHECK(mep.has_value());
    CHECK(mep->captures[1].matched);
    CHECK(mep->captures[1].length() == 0u);

    auto opt_empty = must_compile("(a*)?");
    auto moe = opt_empty.find("");
    CHECK(moe.has_value());
    CHECK(!moe->captures[1].matched);

    auto named_bref = must_compile(R"((?<w>[a-z]+)=\k<w>)");
    CHECK(named_bref.is_match("foo=foo"));
    CHECK(!named_bref.is_match("foo=bar"));
}

void test_lookarounds() {
    auto la_pos = must_compile(R"(\w+(?=\s*=))");
    auto m1 = la_pos.find("foo = 1, bar: 2");
    CHECK(m1.has_value());
    CHECK(m1->full.start == 0u);
    CHECK(m1->full.end == 3u);

    auto la_neg = must_compile(R"(\bfoo(?!bar)\b)");
    CHECK(la_neg.is_match("foo baz"));
    CHECK(!la_neg.is_match("foobar"));

    auto lb_fixed = must_compile(R"((?<=\$)\d+)");
    auto m2 = lb_fixed.find("price: $42");
    CHECK(m2.has_value());
    CHECK(m2->full.start == 8u);
    CHECK(m2->full.end == 10u);

    auto lb_var = must_compile(R"((?<=[a-z]+)\d+)");
    auto m3 = lb_var.find("123 abc456");
    CHECK(m3.has_value());
    CHECK(m3->full.start == 7u);
    CHECK(m3->full.end == 10u);

    auto lb_neg = must_compile(R"((?<!not\s)good)");
    CHECK(lb_neg.is_match("very good"));
    CHECK(!lb_neg.is_match("not good"));

    auto lb_nested = must_compile(R"((?<=(?=a)[a-z]+)\d+)");
    auto m4 = lb_nested.find("ab99");
    CHECK(m4.has_value());
    CHECK(m4->full.start == 2u);
    CHECK(m4->full.end == 4u);

    auto lb_alt = must_compile("(?<=(a|ba))c");
    auto m5 = lb_alt.find("bac");
    CHECK(m5.has_value());
    CHECK(m5->captures[1].matched);
    CHECK(m5->captures[1].start == 1u && m5->captures[1].end == 2u);

    auto lb_lazy = must_compile("(?<=(a+?))b");
    auto m6 = lb_lazy.find("aaab");
    CHECK(m6.has_value());
    CHECK(m6->captures[1].start == 2u && m6->captures[1].end == 3u);
}

void test_find_all_split_replace_and_helpers() {
    auto re = must_compile("a*");
    auto all = re.find_all("aba");
    CHECK(all.size() == 4u);
    CHECK(all[0].full.start == 0u && all[0].full.end == 1u);
    CHECK(all[1].full.start == 1u && all[1].full.end == 1u);
    CHECK(all[2].full.start == 2u && all[2].full.end == 3u);
    CHECK(all[3].full.start == 3u && all[3].full.end == 3u);

    auto comma = must_compile(",");
    auto sp_all = comma.split("a,b,");
    CHECK(sp_all.size() == 3u);
    CHECK(sp_all[0] == "a");
    CHECK(sp_all[1] == "b");
    CHECK(sp_all[2] == "");

    auto sp_once = comma.split("a,b,c", true);
    CHECK(sp_once.size() == 2u);
    CHECK(sp_once[0] == "a");
    CHECK(sp_once[1] == "b,c");

    auto kv = must_compile(R"((?<key>\w+)=(\d+))");
    CHECK(kv.replace("x=10 y=20", "$<key>:$2") == "x:10 y:20");
    CHECK(kv.replace("x=10 y=20", "[$&/$0/$9/$$]", true) == "[x=10/$0/$9/$] y=20");

    auto emp = must_compile("(?:)");
    auto sp_empty = emp.split("");
    CHECK(sp_empty.size() == 0u);
    auto sp_ab = emp.split("ab");
    CHECK(sp_ab.size() == 2u && sp_ab[0] == "a" && sp_ab[1] == "b");
    auto sp_astar = must_compile("a*").split("aba");
    CHECK(sp_astar.size() == 3u && sp_astar[0] == "" && sp_astar[1] == "b" && sp_astar[2] == "");

    auto mid = must_compile("mid");
    CHECK(mid.replace("premidpost", "$`|$'") == "prepre|postpost");

    CHECK(keel::regex::escape("a.b*c+?(d)[e]{f}^$\\") == R"(a\.b\*c\+\?\(d\)\[e\]\{f\}\^\$\\)");
    CHECK(keel::regex::wildcard_to_regex("foo_*.txt?") == R"(foo_.*\.txt.)");
}

void test_errors_and_safety() {
    using EC = keel::regex::RegexErrorCode;
    CHECK(keel::regex::Regex::compile("(abc").error().code == EC::UnmatchedParen);
    CHECK(keel::regex::Regex::compile("abc)").error().code == EC::UnmatchedParen);
    CHECK(keel::regex::Regex::compile("[abc").error().code == EC::UnmatchedBracket);
    CHECK(keel::regex::Regex::compile("a{2,3").error().code == EC::UnmatchedBrace);
    CHECK(keel::regex::Regex::compile("a{5,2}").error().code == EC::InvalidQuantifier);
    CHECK(keel::regex::Regex::compile("*abc").error().code == EC::InvalidQuantifier);
    CHECK(keel::regex::Regex::compile("[z-a]").error().code == EC::InvalidRange);
    CHECK(keel::regex::Regex::compile(R"(\x4Z)").error().code == EC::InvalidEscape);
    CHECK(keel::regex::Regex::compile("(?").error().code == EC::UnexpectedEnd);
    CHECK(keel::regex::Regex::compile("(?<>a)").error().code == EC::InvalidGroup);
    CHECK(keel::regex::Regex::compile("(?<x>a)(?<x>b)").error().code == EC::InvalidGroup);
    CHECK(keel::regex::Regex::compile("^*").error().code == EC::InvalidQuantifier);
    CHECK(keel::regex::Regex::compile("(?<=a)*").error().code == EC::InvalidQuantifier);
    CHECK(keel::regex::Regex::compile(R"(\1)").error().code == EC::InvalidBackref);
    CHECK(keel::regex::Regex::compile(R"(\k<miss>)").error().code == EC::InvalidBackref);
    CHECK(!keel::regex::error_message(EC::InvalidGroup).empty());

    // Deep nesting guard
    keel::String deep;
    for (keel::usize i = 0u; i < 200u; ++i) deep.push_back('(');
    deep.push_back('a');
    for (keel::usize i = 0u; i < 200u; ++i) deep.push_back(')');
    CHECK(keel::regex::Regex::compile(deep.as_ref()).error().code == EC::ComplexityLimit);

    // Catastrophic backtracking must terminate cleanly without hanging or crashing
    auto redos = must_compile("(a+)+$");
    CHECK(!redos.is_match("aaaaaaaaaaaaaaaaaaaaaaaaaaaa!"));

    // Custom arena allocator
    keel::Arena arena;
    auto are = must_compile(R"((?<n>\d+))", {}, arena.allocator());
    auto am = are.find("id=42", 0u, arena.allocator());
    CHECK(am.has_value());
    CHECK(am->captures[1].start == 3u);
    CHECK(am->captures[1].end == 5u);
    CHECK(are.replace("a1 b2", "[$<n>]", false, arena.allocator()) == "a[1] b[2]");
}

} // namespace

keel::i32 main() {
    test_basics_and_options();
    test_escapes_and_classes();
    test_groups_quantifiers_and_backrefs();
    test_lookarounds();
    test_find_all_split_replace_and_helpers();
    test_errors_and_safety();

    if (g_failures == 0) {
        keel::println("keel_regex tests passed.");
        return 0;
    }
    return 1;
}
