# keel::regex

Zero-STL C++20 ECMAScript-compatible regular expression engine built exclusively on [`keel`](https://github.com/keelcpp/keel), `-fno-exceptions -fno-rtti` compatible.

## SAST Tools

[![PVS-Studio](https://img.shields.io/badge/PVS--Studio-SAST%20Verified-01a8e5?style=for-the-badge)](https://pvs-studio.com/pvs-studio/?utm_source=website&utm_medium=github&utm_campaign=open_source)

[PVS-Studio](https://pvs-studio.com/pvs-studio/?utm_source=website&utm_medium=github&utm_campaign=open_source) - static code analyzer for Enterprise (C, C++, C#, Go, and Java) and Web (JS and TS) development.

## Features

- **Zero STL / No Exceptions**: Compiled `Regex` (`keel/regex.h`, `keel/regex/regex.h`) returns `keel::Result<Regex, RegexError>` with `RegexErrorCode`, byte `offset`, and `error_message()`.
- **Compilation Flags (`RegexOptions`)**: Supports `ignore_case`, `multiline`, and `dot_all`, along with `capture_count()` and `named_groups()` (`(?<name>...)`).
- **Matching, Splitting & Replacement**: `is_match`, `find`, `find_all`, `split` (all or `once`), and `replace` supporting ECMAScript `$&`, `$1..$99`, `$<name>`, `` $` ``, `$'`, and `$$` templates.
- **Pattern Helpers**: `escape` for literal metacharacter escaping and `wildcard_to_regex` for `*` / `?` wildcard conversion.

## Quick Example

```cpp
#include <keel/regex.h>

using namespace keel::regex;

auto compiled = Regex::compile("(?<word>\\w+)-(\\d+)");
if (compiled.is_ok()) {
    if (auto m = compiled->find("item-42")) {
        keel::String out = compiled->replace("item-42", "$<word>:$2");
        keel::unused(out);
    }
}
```

## Build & Test

Target: `keel_regex` (alias `keel::regex`), tests: `test_regex` and `test_header_purity`.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DKEEL_REGEX_BUILD_TESTS=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

## License

Zero-Clause BSD ([0BSD](LICENSE)).
