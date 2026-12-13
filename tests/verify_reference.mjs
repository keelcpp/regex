import { execFileSync } from "node:child_process";

const exePath = process.argv[2];
if (!exePath) {
  console.error("Usage: node verify_reference.mjs <path-to-test_regex_conformance>");
  process.exit(2);
}

function toHex(str) {
  return Buffer.from(str, "latin1").toString("hex");
}

function fromHex(hex) {
  return Buffer.from(hex, "hex").toString("latin1");
}

// Curated strict-ECMAScript conformance + regression corpus
const curated = [
  // Basic literals, flags (i, m, s), \r and \n line terminators
  ["", "hello", "xxhelloYY", "$&"],
  ["", "a.b", "axb", "$&"],
  ["", "a.b", "a\nb", "$&"],
  ["", "a.b", "a\rb", "$&"],
  ["s", "a.b", "a\nb\rc", "$&"],
  ["", "^abc$", "x\nabc\ny", "$&"],
  ["m", "^abc$", "x\nabc\ny", "$&"],
  ["m", "^abc$", "x\rabc\ry", "$&"],
  ["m", "^$", "a\r\nb", "|"],
  ["i", "Hello [a-c]+", "hElLo AbC", "$&"],
  ["i", "[^a]", "AaB", "[$&]"],

  // Classes: empty [], [^], ranges, dashes, literal '['
  ["", "[]", "abc", "x"],
  ["", "[]", "", "x"],
  ["", "[^]", "\n", "x"],
  ["", "[^]", "\r", "x"],
  ["", "^[^]+$", "ab\nc\rd", "$&"],
  ["", "^[\\]a]+$", "]a]]", "$&"],
  ["", "^[^\\]a]+$", "xyz", "$&"],
  ["", "^[^\\]a]+$", "x]z", "$&"],
  ["", "^[a-]+$", "a-a-", "$&"],
  ["", "^[-a]+$", "-a-", "$&"],
  ["", "^[a-c-e]+$", "abc-ed", "$&"],
  ["", "^[a[b]+$", "a[b", "$&"],

  // Escapes: \d \w \s \b \B \c \u00HH \xHH \0
  ["", "\\d+\\s+\\w+\\b", "123  foo_1!", "$&"],
  ["", "\\bcat\\b", "a cat sat scatter", "[$&]"],
  ["", "\\Bcat\\B", "scatter cat", "[$&]"],
  ["", "^\\cA\\cZ\\ca\\u0041\\x7f\\0$", "\x01\x1a\x01A\x7f\x00", "ok"],
  ["", "[\\cA-\\cC]+", "\x01\x02\x03\x04", "$&"],

  // Alternation, captures, reset, nullable repeats (ECMA-262 RepeatMatcher)
  ["", "(a|ab)", "ab", "$1"],
  ["", "(a|ab)$", "ab", "$1"],
  ["", "(a|ab)(b|bc)", "abc", "[$1|$2]"],
  ["", "(a*)*", "", "[$1]"],
  ["", "(a*)+", "", "[$1]"],
  ["", "(a*)?", "", "[$1]"],
  ["", "(a*)??", "a", "[$1]"],
  ["", "((a?)*)*", "a", "[$1|$2]"],
  ["", "((a)|b)+", "ab", "[$1|$2]"],
  ["", "(?:(a)|(b)|(c))+", "abc", "[$1|$2|$3]"],
  ["", "(a){0}b", "ab", "[$1]"],
  ["", "(a+?)(a+)", "aaa", "[$1|$2]"],
  ["", "(a*)(a*)", "aaa", "[$1|$2]"],
  ["", "(a)??b", "ab", "[$1]"],
  ["", "(a)??b", "b", "[$1]"],
  ["", "^([a-z]{1,2}){2,4}$", "abcdefg", "[$1]"],

  // Backreferences (forward, backward, unmatched, named \k<name>, case-insensitive)
  ["", "(?:(a)|b)\\1", "b", "ok"],
  ["", "(\\2a|(b))+", "bba", "[$1|$2]"],
  ["", "(?<w>[a-z]+)=\\k<w>", "foo=foo bar=baz", "$<w>"],
  ["i", "(?<w>[a-z]+)-\\k<w>", "Ab-aB", "$<w>"],
  ["", "\\k<late>(?<late>ok)", "xxokyy", "$<late>"],
  ["", "(a)(b)(c)(d)(e)(f)(g)(h)(i)(j)(k)\\10\\11", "abcdefghijkjk", "$10|$11|$01|$99"],

  // Lookahead & Lookbehind (right-to-left ECMA-262)
  ["", "\\w+(?=\\s*=)", "foo = 1, bar: 2", "[$&]"],
  ["", "(?=(a))+abc", "abc", "$1"],
  ["", "(?<=\\$)\\d+", "price: $42 $9", "[$&]"],
  ["", "(?<=(a|ba))c", "bac", "$1"],
  ["", "(?<=(a+?))b", "aaab", "$1"],
  ["", "(?<=(\\d+))(\\d+)", "1053", "$1:$2"],
  ["", "(?<=\\1(a))b", "aab", "$1"],
  ["", "(?<=([a-z]+))e", "abcde", "$1"],
  ["", "(?<=(?=(a))[a-z]+)d", "abcd", "$1"],
  ["", "(?=(?<=a)b)b", "ab", "X"],
  ["", "(?!(a)b)ac", "ac", "[$1]"],
  ["", "(?<!(x)y)ab", "zzab", "[$1]"],
  ["", "(?<!(x)y)ab", "xyab", "[$1]"],

  // Empty matches, split, and replacement templates ($&, $$, $`, $', $0, $01, $12, $9, $<name>)
  ["", "(?:)", "", "-"],
  ["", "(?:)", "ab", "-"],
  ["", "a*", "aba", "[$&]"],
  ["", ",", "a,b,", ";"],
  ["", "(a)(b)?", "a", "$0|$00|$01|$02|$1|$2|$12|$9|$<m>|$<"],
  ["", "(?<first>a)(b)?", "a", "$<first>:$<missing>:$<unclosed:$1:$2"],
  ["", "mid", "premidpost", "$`|$'"],

  // Tricky ECMAScript split / find_all / lookaround nesting / empty alternatives
  ["", "(?=a)", "aba", "|"],
  ["m", "^", "a\nb\nc", "|"],
  ["m", "^", "a\r\nb", "|"],
  ["m", "$", "a\nb\n", "|"],
  ["", "(a|)", "aba", "[$1]"],
  ["", "(|a)", "aba", "[$1]"],
  ["", "(?:a*|b*){2}", "aaab", "[$&]"],
  ["", "(?<=(?<a>\\d)+)x", "123x", "$<a>"],
  ["", "(?<x>a)(?<y>b)\\k<y>\\k<x>", "abba", "$<x>$<y>"],
  ["i", "(?<x>a)(?<y>b)\\k<y>\\k<x>", "AbBa", "$<x>$<y>"],
  ["", "(?:a*)+?", "aaa", "[$&]"],
  ["", "((a*)b?)*", "ab", "[$1|$2]"],
  ["", "(?=(\\d+))\\d+\\1", "123123", "$1", 0],

  // Non-zero start_pos cases (lookbehind, anchors, multiline, word boundary)
  ["", "(?<=a)b", "ab", "$&", 1],
  ["", "^b", "ab", "$&", 1],
  ["m", "^b", "a\nb", "$&", 1],
  ["m", "^b", "a\nb", "$&", 2],
  ["", "\\bb", "ab", "$&", 1],
  ["", "\\bb", "a b", "$&", 1],
  ["", "(?=(a))*", "a", "$1", 0],
  ["", "(?<=(\\w+)\\1)!", "abab!", "$1", 3],
  ["", "([a-z])(?<=\\1)b", "ab", "$1", 0],
  ["", "((a)?)+", "a", "$1|$2", 0],
  ["", "((a)??)+", "a", "$1|$2", 0],
];

// Count capture groups in an AST-valid pattern (approx for non-escaped '(' that isn't '(?')
function countCapturesInPattern(pat) {
  let count = 0;
  let inClass = false;
  for (let i = 0; i < pat.length; i++) {
    const c = pat[i];
    if (c === "\\") {
      i++;
      continue;
    }
    if (inClass) {
      if (c === "]") inClass = false;
      continue;
    }
    if (c === "[") {
      inClass = true;
      continue;
    }
    if (c === "(" && pat[i + 1] !== "?") {
      count++;
    } else if (c === "(" && pat[i + 1] === "?" && pat[i + 2] === "<" && pat[i + 3] !== "=" && pat[i + 3] !== "!") {
      count++;
    }
  }
  return count;
}

// Deterministic xorshift64-style PRNG (32-bit BigInt / Number mix) for reproducible differential fuzzing
let seed = 0x123456789abcdef1n;
function nextInt(mod) {
  seed ^= seed << 13n;
  seed &= 0xffffffffffffffffn;
  seed ^= seed >> 7n;
  seed ^= seed << 17n;
  seed &= 0xffffffffffffffffn;
  return Number(seed % BigInt(mod));
}

function genAstPattern(capState, depth, inLookbehind) {
  if (depth >= 2 || nextInt(10) < 3) {
    const atoms = [
      "a", "b", "c", ".", "\\d", "\\w", "\\s", "[ab]", "[^a]", "[a-c]", "[]", "[^]", "\\b", "\\B", "\\0",
    ];
    let atom = atoms[nextInt(atoms.length)];
    if (atom === "\\b" || atom === "\\B") return atom;
    if (capState.count > 0 && nextInt(7) === 0) {
      const idx = 1 + nextInt(capState.count);
      atom = "\\" + idx;
    }
    if (nextInt(3) === 0) {
      const qs = ["?", "*", "+", "*?", "+?", "??", "{0,2}", "{1,2}", "{0,2}?"];
      return atom + qs[nextInt(qs.length)];
    }
    return atom;
  }

  const kind = nextInt(6);
  if (kind === 0) {
    const n = 2 + nextInt(2);
    let s = "";
    for (let i = 0; i < n; i++) s += genAstPattern(capState, depth + 1, inLookbehind);
    return s;
  }
  if (kind === 1) {
    const left = nextInt(9) === 0 ? "" : genAstPattern(capState, depth + 1, inLookbehind);
    const right = nextInt(9) === 0 ? "" : genAstPattern(capState, depth + 1, inLookbehind);
    return "(?:" + left + "|" + right + ")";
  }
  if (kind === 2) {
    const myIdx = ++capState.count;
    const inner = genAstPattern(capState, depth + 1, inLookbehind);
    let grp = myIdx === 1 && nextInt(3) === 0 ? "(?<g>" + inner + ")" : "(" + inner + ")";
    if (nextInt(3) === 0) {
      const qs = ["?", "*", "+", "*?", "??", "{0,2}"];
      grp += qs[nextInt(qs.length)];
    }
    return grp;
  }
  if (kind === 3 && depth <= 1) {
    const pref = ["(?=", "(?!", "(?<=", "(?<!"][nextInt(4)];
    const inner = genAstPattern(capState, depth + 1, pref.includes("<"));
    return pref + inner + ")";
  }
  const a = genAstPattern(capState, depth + 1, inLookbehind);
  return "(?:" + a + ")";
}

const flagCombos = ["", "i", "m", "s", "im", "ims"];
const generated = [];
const fuzzCount = 10000;
const textAlpha = ["a", "b", "c", "1", "2", " ", "\n", "\r"];
const repPool = ["$&", "$1|$2", "[$`|$']", "$$:$0:$9", "$<g>", "$01|$12"];

for (let i = 0; i < fuzzCount; i++) {
  const capState = { count: 0 };
  let pat = genAstPattern(capState, 0, false);
  if (nextInt(6) === 0) pat = "^" + pat;
  if (nextInt(6) === 0) pat = pat + "$";
  // Validate with V8 before running differential comparison
  const flags = flagCombos[nextInt(flagCombos.length)];
  try {
    new RegExp(pat, flags);
  } catch {
    continue;
  }
  const tlen = nextInt(10);
  let text = "";
  for (let k = 0; k < tlen; k++) text += textAlpha[nextInt(textAlpha.length)];
  const rep = repPool[nextInt(repPool.length)];
  const startPos = tlen === 0 ? 0 : nextInt(tlen + 1);
  generated.push([flags, pat, text, rep, startPos]);
}

const cases = [...curated, ...generated];
const stdinPayload =
  cases.map(([f, p, t, r, sp = 0]) => `${f}\t${toHex(p)}\t${toHex(t)}\t${toHex(r)}\t${sp}`).join("\n") + "\n";

const stdoutText = execFileSync(exePath, ["--eval-tsv"], {
  input: stdinPayload,
  encoding: "utf8",
  maxBuffer: 64 * 1024 * 1024,
});

const outLines = stdoutText.trimEnd().split(/\r?\n/);
if (outLines.length !== cases.length) {
  console.error(`Line count mismatch: expected ${cases.length}, got ${outLines.length}`);
  process.exit(1);
}

function jsFindAll(pat, flags, text) {
  const re = new RegExp(pat, flags + "g");
  const spans = [];
  while (true) {
    const m = re.exec(text);
    if (!m) break;
    const s = m.index;
    const e = s + m[0].length;
    spans.push(`${s},${e}`);
    if (s === e) {
      if (e >= text.length) break;
      re.lastIndex = e + 1;
    }
  }
  return spans.length === 0 ? "-" : spans.join(";");
}

let mismatches = 0;
for (let i = 0; i < cases.length; i++) {
  const [flags, pat, text, rep, startPos = 0] = cases[i];
  const line = outLines[i];
  const parts = line.split("\t");
  if (parts[0] !== "OK") {
    console.error(`Case #${i} compile failure on keel::regex: /${pat}/${flags} -> ${line}`);
    mismatches++;
    if (mismatches >= 10) break;
    continue;
  }

  const [, kIsMatch, kFind, kFindAll, kSplitHex, kRepAllHex, kRepOnceHex, kFindAt] = parts;

  // 1. is_match & find (with captures)
  const reOnce = new RegExp(pat, flags + "d");
  const jm = reOnce.exec(text);
  const jIsMatch = jm ? "1" : "0";
  let jFind = "-";
  if (jm) {
    jFind = jm.indices
      .map((sp) => (sp ? `${sp[0]},${sp[1]}` : "-,-"))
      .join("|");
  }

  // 1b. find(text, startPos) vs V8 global lastIndex = startPos
  const reAt = new RegExp(pat, flags + "dg");
  reAt.lastIndex = startPos;
  const jmAt = reAt.exec(text);
  let jFindAt = "-";
  if (jmAt) {
    jFindAt = jmAt.indices
      .map((sp) => (sp ? `${sp[0]},${sp[1]}` : "-,-"))
      .join("|");
  }

  // 2. find_all
  const jFindAll = jsFindAll(pat, flags, text);

  // 3. replace (all & once)
  const jRepAll = text.replace(new RegExp(pat, flags + "g"), rep);
  const jRepOnce = text.replace(new RegExp(pat, flags), rep);

  // 4. split (compare only when pattern has 0 capturing groups)
  const capCount = countCapturesInPattern(pat);
  const kSplitArr = kSplitHex === "-" ? [] : kSplitHex.split(",").map(fromHex);
  const jSplitArr = capCount === 0 ? text.split(new RegExp(pat, flags)) : null;

  const kRepAll = fromHex(kRepAllHex);
  const kRepOnce = fromHex(kRepOnceHex);

  const errMsgs = [];
  if (kIsMatch !== jIsMatch) errMsgs.push(`is_match keel=${kIsMatch} v8=${jIsMatch}`);
  if (kFind !== jFind) errMsgs.push(`find keel=${kFind} v8=${jFind}`);
  if (kFindAt !== jFindAt) errMsgs.push(`find@${startPos} keel=${kFindAt} v8=${jFindAt}`);
  if (kFindAll !== jFindAll) errMsgs.push(`find_all keel=${kFindAll} v8=${jFindAll}`);
  if (kRepAll !== jRepAll) errMsgs.push(`rep_all keel=${JSON.stringify(kRepAll)} v8=${JSON.stringify(jRepAll)}`);
  if (kRepOnce !== jRepOnce) errMsgs.push(`rep_once keel=${JSON.stringify(kRepOnce)} v8=${JSON.stringify(jRepOnce)}`);
  if (jSplitArr !== null && JSON.stringify(kSplitArr) !== JSON.stringify(jSplitArr)) {
    errMsgs.push(`split keel=${JSON.stringify(kSplitArr)} v8=${JSON.stringify(jSplitArr)}`);
  }

  if (errMsgs.length > 0) {
    console.error(
      `Mismatch #${i}: /${pat}/${flags} text=${JSON.stringify(text)} rep=${JSON.stringify(rep)}\n  ` +
        errMsgs.join("\n  ")
    );
    mismatches++;
    if (mismatches >= 20) break;
  }
}

if (mismatches > 0) {
  console.error(`FAILED with ${mismatches} differential mismatch(es) out of ${cases.length} cases.`);
  process.exit(1);
}

console.log(`V8 differential oracle PASSED: ${cases.length} cases (${curated.length} curated + ${generated.length} generated), 0 discrepancies.`);
