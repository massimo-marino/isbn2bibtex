# isbn2bibtex — C++23 port with a GoogleTest suite and gcov coverage

`isbn2bibtex` turns ISBN-10 / ISBN-13 / DOI codes into BibTeX entries (Open Library, Google Books and
Crossref for ISBNs; for DOIs a ready-made BibTeX entry from doi.org through content negotiation
(`Accept: application/x-bibtex`), then doi.org CSL JSON, Crossref and OpenAlex as fall-backs). This repository contains the program, a unit-test suite written with
GoogleTest, and everything needed to measure code coverage with `gcov`.

**Target platform:** Ubuntu 24.04 LTS or later, g++ ≥ 13, C++23. No other platform is supported.

Results of the last run (Ubuntu 24.04.5, g++ 13.3, 361 tests, all passing, also clean under ASan + UBSan):

| Metric | Result |
|---|---|
| Lines | **98.5 %** (971 / 986) |
| Functions | **100 %** (100 / 100) |
| Branches, exception edges excluded | **92.0 %** (1828 / 1988) |
| Branches, raw gcov (includes hidden `throw` edges of every `std::string`/`std::format` call) | 68.6 % |

The only lines gcov still reports as unexecuted are the closing `}` of a few functions (`=====` in the gcov
output: compiler-generated exception clean-up, unreachable without a throwing destructor) and the declaration
line of one lambda whose body *is* executed. Every statement of the program is exercised.

---

## 1. Layout

```
CMakeLists.txt            build, tests, coverage and sanitizer options
src/isbn2bibtex.hpp       library interface (namespace i2b)
src/isbn2bibtex.cpp       all program logic
src/main.cpp              4-line entry point
src/Makefile              Makefile for building the C++ app isbn2bibtex
src/README-cpp.md         README for the C++ implementation of isbn2bibtex
scripts/coverage.sh       runs the tests and produces the gcov report
tests/
  fake_server.{hpp,cpp}   in-process HTTP server on 127.0.0.1, TempDir and EnvGuard helpers
  test_strings.cpp        trim, quotes, UTF-8, percent-encoding
  test_code_parsing.cpp   ISBN/DOI parsing and check digits
  test_text_bibtex.cpp    HTML/markup cleaning, ASCII folding, cite keys, BibTeX rendering
  test_parsers.cpp        response parsers (Open Library, Google Books, CSL-JSON, Crossref, OpenAlex, doi.org BibTeX entries, cite-key handling)
  test_http.cpp           libcurl layer, retries, endpoint override, source order and fallback (incl. the DOI `x-bibtex` request)
  test_cli.cpp            option parsing, files, run(), clipboard, error guards
  test_robustness.cpp     deterministic fuzzing and large-input crash guards
  test_e2e.cpp            runs the real binary (covers main.cpp)
```

The original single `isbn2bibtex.cpp` kept everything in an anonymous namespace, which cannot be unit tested.
It is now a static library (`isbn2bibtex_lib`) plus a tiny `main()`; the behaviour of the program is unchanged
except for the fixes listed in section 6.

## 2. Prerequisites (Ubuntu 24.04+)

```bash
sudo apt update
sudo apt install -y build-essential cmake libcurl4-openssl-dev nlohmann-json3-dev \
                    libgtest-dev lcov
# optional, only for the gcovr report variant:
sudo apt install -y gcovr
```

`gcov` comes with `g++`. `lcov` (HTML report) and `gcovr` are optional front-ends for gcov. To use the
clipboard feature of the program itself install one of `wl-copy`, `xclip` or `xsel`; the tests do not need
any of them (they use fake scripts).

## 3. Build the program

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
./build/isbn2bibtex --help
./build/isbn2bibtex 978-0-13-110362-7 --save-to-file refs
```

## 4. Build and run the tests

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j"$(nproc)"

ctest --test-dir build --output-on-failure -j"$(nproc)"   # every GoogleTest case is one CTest test
# or run the GoogleTest binary directly:
./build/isbn2bibtex_tests
./build/isbn2bibtex_tests --gtest_filter='ParseCode.*'     # a subset
./build/isbn2bibtex_tests --gtest_list_tests               # list everything
```

The tests need **no internet access**: libcurl talks to a fake server on `127.0.0.1`. The program's
`ISBN2BIBTEX_ENDPOINT_OVERRIDE` testing hook redirects all four web services to it. The suite takes about 2 s in a Release build under `ctest -j` and about 15–20 s as a single Debug run;
most of that is the deliberate multi-megabyte stack-overflow guards.

### Sanitizers (recommended for the UB tests)

```bash
cmake -S . -B build-asan -DENABLE_SANITIZERS=ON -DCMAKE_BUILD_TYPE=Debug
cmake --build build-asan -j"$(nproc)"
ctest --test-dir build-asan --output-on-failure -j"$(nproc)"
```

This builds the library, the tests and the CLI with `-fsanitize=address,undefined`
(`-fno-sanitize-recover`), so any out-of-bounds access, signed overflow, invalid shift, misaligned access,
leak or use-after-free fails the test that caused it.

## 5. Code coverage with gcov

### One command

```bash
cmake -S . -B build-cov -DENABLE_COVERAGE=ON      # forces -O0 -g --coverage
cmake --build build-cov -j"$(nproc)"
cmake --build build-cov --target coverage         # = scripts/coverage.sh build-cov .
```

It deletes stale `.gcda` files, runs all tests, runs `gcov --branch-probabilities` on the library and on
`main.cpp`, and prints a summary and the list of unexecuted lines. Output goes to `build-cov/coverage/`:

* `*.gcov` — annotated sources (`#####` = line never executed, `=====` = exception-only path)
* `summary.txt` — line and branch percentages
* `html/index.html` — browsable report (when `lcov`/`genhtml` are installed)

### Manual gcov, step by step

```bash
find build-cov -name '*.gcda' -delete                   # always start from zero
ctest --test-dir build-cov -j"$(nproc)"                 # writes the .gcda files
mkdir -p build-cov/coverage && cd build-cov/coverage
gcov --branch-probabilities --demangled-names \
     -o ../CMakeFiles/isbn2bibtex_lib.dir/src ../CMakeFiles/isbn2bibtex_lib.dir/src/isbn2bibtex.cpp.gcno
gcov -o ../CMakeFiles/isbn2bibtex.dir/src ../CMakeFiles/isbn2bibtex.dir/src/main.cpp.gcno
grep -n '#####' isbn2bibtex.cpp.gcov                    # lines never executed
```

The CLI binary (`isbn2bibtex`) and the test binary share the same instrumented library object, so the
end-to-end tests that run the real binary add to the same `.gcda` data.

### Branch coverage without exception edges (gcovr)

gcov counts a hidden branch for every call that may throw, which is why the raw branch figure is lower.
To see the figure for real decisions only:

```bash
gcovr -r . build-cov --filter 'src/' --exclude-throw-branches --exclude-unreachable-branches \
      --print-summary --html-details build-cov/coverage/gcovr.html
```

## 6. Defects found while writing the tests (and fixed)

The tests were written to hit edge cases, possible crashes and undefined behaviour. They found the
following problems in the original code; each has a regression test whose comment says what it guards.

| # | Problem in the original | Effect | Fix |
|---|---|---|---|
| 1 | `std::regex` (libstdc++) recurses once per character: tag stripping (`<[^>]+>`), bare-DOI check (`\S+`), page-dash normalisation, `doi\s*:` | **Segmentation fault** with ≈100 000 characters (a `<` in an API title, a long DOI line, a long run of dashes) — confirmed with a small program | all regexes replaced by linear-time scanners (`strip_tags`, `is_bare_doi`, `normalize_page_dashes`, `first_year`, `doi_prefix_length`, `isbn_prefix`) |
| 2 | `--delay 1e300` → `std::chrono::duration<double>` → integer conversion out of range | **Undefined behaviour** in `sleep_for` | `--delay` limited to 0…86400 s; `clamp_delay()` also protects `fetch()` against NaN/negative/huge values |
| 3 | `std::vector(argv + 1, argv + argc)` with `argc == 0` (legal with `execve`) | **UB** (invalid iterator range) | `args_from_argv()` |
| 4 | `std::filesystem::absolute()` throws when the working directory was deleted | exception reached `main` → "unexpected error" | `same_file()` uses the `error_code` overloads |
| 5 | `same_file("new.txt", "./new.txt")` is `false` for files that do not exist yet (`weakly_canonical` keeps relative paths relative) | the "log/bib/input must be different files" check could be bypassed | paths are made absolute first |
| 6 | Exceptions that do not derive from `std::exception` escaped `main` | `std::terminate` / SIGABRT | `guarded_run()` has a `catch (...)` |
| 7 | url, doi, year, isbn, issn, pages were written to BibTeX unsanitised | one `{` in a DOI/URL gave an unbalanced, uncompilable entry | `strip_braces()` on verbatim fields |
| 8 | DOI containing NUL / control characters (`doi:10.1000/a%00b`) | NUL byte written to the `.bib` file | rejected as malformed DOI |
| 9 | CSL year: `get<long>()` on unsigned values > INT64_MAX wraps; string years copied verbatim | wrong/negative years, brace injection | only integers 1…9999 or `first_year()` of a string |
| 10 | `ISBN 1338299190` parsed as declared "13" + `38299190` | valid ISBN-10 starting with 10/13 rejected when written as `ISBN <digits>` | digits only declare a length when no digit follows |
| 11 | `&#xD800;` (surrogate) was encoded as invalid UTF-8 | invalid bytes in output | surrogates are left unescaped |
| 12 | `--help=x`, `--version=x` accepted silently | — | usage error |
| 13 | `truthy("")` was `true` (`json::empty()` is always false for strings) | empty-string records treated as present | explicit string check |
| 14 | `cite_key()` copied the raw year into the key (found by the fuzz test) | braces/slashes in a cite key | only alphanumerics kept |
| 15 | unlimited HTTP body size, `size * n` overflow in the curl callback | memory exhaustion by a hostile server | 16 MiB cap, overflow check |
| 16 | `replace_all(s, "", x)` | infinite loop | returns the input unchanged |

Inherited behaviour that was **kept** and is pinned down by characterisation tests (named
`KnownLimitation…` or commented as "quirk"): text such as `x < y and y > z` is treated as a tag; a `#` inside
a code starts a comment in `--read-from-file` files; `join()` skips a leading empty element.

## 7. What the tests cover, by category

* **Edge cases** — empty/one-character/all-whitespace strings, boundary code points (U+007F, U+0080, U+07FF,
  U+0800, U+FFFF, U+10000, U+10FFFF, the surrogate gap), DOI registrant length 3/4/9/10, ISBN-10 `X`,
  check digit remainder 10 and 11, table boundaries of the ASCII-folding table (U+00BF…U+0180), `--retry`
  at `LONG_MAX`, `--delay` at 0 and 86400, empty `--read-from-file`, BOM handling, files without a final
  newline, response bodies of exactly the size limit.
* **Possible crashes** — 1–3 MB inputs for every text helper (stack-overflow guards), 200 000 levels of JSON
  nesting, hostile server answers (garbage, wrong JSON types, hang-ups, redirect loops, oversized bodies),
  deleted working directory, clipboard tool that exits early (SIGPIPE), `argc == 0`, non-`std` exceptions.
* **Undefined behaviour** — `char` passed negative to `isspace`/`tolower`, reads past the end of truncated
  UTF-8 / percent escapes / `E2 80` dash prefixes, `front()` of an empty array, `substr` with underflowing
  length, integer overflow (`size * n`, year wrap-around, `static_cast<int>(LONG_MAX)`), floating-point to
  integer conversion (`sleep_for`), out-of-range enum in a `switch`, format-string injection through data.
  Run the suite with `-DENABLE_SANITIZERS=ON` so that ASan/UBSan can report these.
* **Fuzzing** — `tests/test_robustness.cpp` runs 20 000 deterministic random inputs (fixed seed) through every
  parser and renderer and checks invariants: accepted ISBNs have a valid check digit, rendered entries have
  balanced braces, ASCII folding yields ASCII, the new scanners match a reference implementation of the old
  regex semantics.

## 8. Troubleshooting

* `libgcov profiling error … different checksum` — stale `.gcda` files after a rebuild; run
  `find build-cov -name '*.gcda' -delete` (the coverage script does this).
* `Could NOT find GTest` — `sudo apt install libgtest-dev`; Ubuntu ships the compiled libraries with it.
* A test that checks the clipboard fails — make sure `/bin/sh` and `/bin/cat` exist (standard on Ubuntu).
* Port exhaustion is not a concern: the fake server binds to an ephemeral port (`:0`) per test.
