#!/usr/bin/env python3
"""Open2GPU: include lint for core/, tools/afrtest/src, layer/ and tools/layerprobe (CPU only, no compiler).

Every file must get the standard header of each standard name it uses from an #include
of its own or of a project header it includes (project headers are checked the same way).
What it may not do is rely on one standard header pulling in another: standard libraries
differ in that (a file that builds with one can fail with another, e.g. a CI runner's
older one), so this checks the rule directly instead of relying on whatever the local
compiler happens to accept.

Usage: tools/ci/include_lint.py [REPO_ROOT]     Exit: 0 clean, 1 findings.
SPDX-License-Identifier: MIT
"""
import os
import re
import sys

# standard header -> names whose use needs it (regex on code with comments and strings removed)
NEEDS = {
    "stdexcept": r"std::(runtime_error|invalid_argument|out_of_range|logic_error|range_error|overflow_error|"
                 r"underflow_error|domain_error|length_error)\b",
    "cstring": r"std::(memcpy|memset|memcmp|memmove|memchr|strlen|strcmp|strncmp|strerror|strchr|strrchr|strstr|"
               r"strncpy|strcpy)\b",
    "cstdint": r"(?<![\w:])(std::)?u?int(8|16|32|64)_t\b|(?<![\w:])(std::)?u?intptr_t\b|\bU?INT(8|16|32|64)_(MAX|MIN)\b",
    "cstddef": r"std::(size_t|ptrdiff_t|nullptr_t|byte)\b",
    "algorithm": r"std::(sort|stable_sort|min|max|minmax|clamp|fill|fill_n|find|find_if|count|count_if|lower_bound|"
                 r"upper_bound|reverse|unique|max_element|min_element|all_of|any_of|none_of|copy|copy_n|"
                 r"nth_element|remove|remove_if|equal|replace|transform|for_each|binary_search|partial_sort|"
                 r"rotate|shuffle|is_sorted)\b",
    "limits": r"std::numeric_limits\b",
    "string": r"std::(string|to_string|stoi|stol|stoll|stoul|stoull|stod|getline)\b",
    "string_view": r"std::string_view\b",
    "vector": r"std::vector\b",
    "array": r"std::array\b",
    "deque": r"std::deque\b",
    "map": r"std::(multi)?map\b",
    "set": r"std::(multi)?set\b",
    "unordered_map": r"std::unordered_(multi)?map\b",
    "unordered_set": r"std::unordered_(multi)?set\b",
    "optional": r"std::(optional|nullopt|make_optional)\b",
    "tuple": r"std::(tuple|tie|make_tuple|get<\d)\b",
    "utility": r"std::(pair|make_pair|move|forward|swap|exchange|declval)\b(?!_)",
    "memory": r"std::(unique_ptr|shared_ptr|weak_ptr|make_unique|make_shared)\b",
    "functional": r"std::(function|hash|ref|cref|bind)\b",
    "atomic": r"std::atomic\b|std::atomic_",
    "mutex": r"std::(mutex|recursive_mutex|lock_guard|unique_lock|scoped_lock|once_flag|call_once)\b",
    "condition_variable": r"std::condition_variable\b",
    "thread": r"std::(thread|this_thread)\b",
    "chrono": r"std::chrono\b",
    "random": r"std::(mt19937(_64)?|minstd_rand|random_device|uniform_int_distribution|uniform_real_distribution|"
              r"normal_distribution|bernoulli_distribution|exponential_distribution|discrete_distribution|"
              r"poisson_distribution|lognormal_distribution)\b",
    "numeric": r"std::(accumulate|iota|gcd|lcm|inner_product|partial_sum|reduce)\b",
    "cmath": r"std::(sqrt|cbrt|floor|ceil|fabs|round|lround|llround|exp|exp2|log|log2|log10|pow|sin|cos|tan|atan2|"
             r"isfinite|isnan|isinf|fmod|trunc|lrint|llrint|hypot|fmin|fmax|copysign)\b|\bM_PI\b",
    "cstdlib": r"std::(strtoull|strtoll|strtol|strtoul|strtod|strtof|atoi|atol|atof|getenv|exit|abort|llabs|labs|"
               r"system|malloc|calloc|realloc|free|qsort|_Exit)\b",
    "cstdio": r"std::(printf|fprintf|snprintf|sprintf|fopen|fclose|fgets|fputs|fflush|puts|sscanf|fscanf|fread|"
              r"fwrite|fseek|ftell|remove|rename|perror|FILE|vsnprintf|putchar|fputc)\b",
    "sstream": r"std::(ostringstream|istringstream|stringstream)\b",
    "fstream": r"std::(ofstream|ifstream|fstream)\b",
    "iostream": r"std::(cout|cerr|cin|clog)\b",
    "filesystem": r"std::filesystem\b",
    "cerrno": r"(?<![\w.>])errno\b|\bE(INTR|AGAIN|NOENT|INVAL|NOMEM|EXIST|BUSY|ACCES|PERM|NOTDIR|TIMEDOUT)\b",
    "cctype": r"std::(isdigit|isspace|isalpha|isalnum|isxdigit|isupper|islower|tolower|toupper|isprint)\b",
    "climits": r"\b(INT_MAX|INT_MIN|UINT_MAX|LONG_MAX|LLONG_MAX|ULLONG_MAX|CHAR_BIT|PATH_MAX)\b",
    "initializer_list": r"std::initializer_list\b",
    "iterator": r"std::(back_inserter|inserter|distance|advance|next|prev|begin|end|size|data|iterator_traits)\b",
    "type_traits": r"std::(is_same|is_integral|is_floating_point|enable_if|decay|remove_reference|underlying_type|"
                   r"conditional|is_trivially_copyable|is_signed|make_unsigned|make_signed)(_t|_v)?\b",
    "exception": r"std::(exception|exception_ptr|current_exception|rethrow_exception|terminate)\b",
    "new": r"std::(bad_alloc|nothrow)\b",
}
# The C headers count for their <c...> form and back.
ALIASES = {"string.h": "cstring", "stdint.h": "cstdint", "stdlib.h": "cstdlib", "stdio.h": "cstdio",
           "math.h": "cmath", "errno.h": "cerrno", "ctype.h": "cctype", "limits.h": "climits", "stddef.h": "cstddef"}
# A header that by the standard provides another one's names (only where the standard says so).
PROVIDES = {"stdexcept": {"exception"}, "cinttypes": {"cstdint"}, "inttypes.h": {"cstdint"}, "iostream": {"string"},
            "sstream": {"string"}, "fstream": {"string"}, "random": {"initializer_list"},
            "vector": {"initializer_list"}, "string": {"initializer_list"}, "map": {"initializer_list"},
            "algorithm": {"initializer_list"}, "utility": {"initializer_list"}, "array": {"initializer_list"},
            "deque": {"initializer_list"}, "set": {"initializer_list"}}
# Non-standard but widely used: POSIX headers that give errno names.
POSIX_ERRNO = {"errno.h"}


def strip(code):
    """Removes comments, string and char literals (keeps line structure)."""
    out, i, n = [], 0, len(code)
    while i < n:
        c = code[i]
        if code.startswith("//", i):
            j = code.find("\n", i)
            i = n if j < 0 else j
        elif code.startswith("/*", i):
            j = code.find("*/", i + 2)
            seg = code[i:(n if j < 0 else j + 2)]
            out.append("\n" * seg.count("\n"))
            i = n if j < 0 else j + 2
        elif c == 'R' and code.startswith('R"', i):
            m = re.match(r'R"([^(]*)\(', code[i:])
            if m:
                end = code.find(")" + m.group(1) + '"', i)
                seg = code[i:(n if end < 0 else end + len(m.group(1)) + 2)]
                out.append('""' + "\n" * seg.count("\n"))
                i = n if end < 0 else end + len(m.group(1)) + 2
            else:
                out.append(c)
                i += 1
        elif c in "\"'":
            if c == "'" and i > 0 and (code[i - 1].isalnum()):  # digit separator 1'000
                out.append(c)
                i += 1
                continue
            j = i + 1
            while j < n and code[j] != c:
                j += 2 if code[j] == "\\" else 1
            out.append(c + c)
            i = j + 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


INC = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.M)


def includes(text):
    got = set()
    for h in INC.findall(text):
        got.add(ALIASES.get(h, h))
        got |= PROVIDES.get(h, set())
    return got


QUOTED = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.M)
SEARCH = ("core", "core/link", "core/tests", "tools/afrtest/src", "layer/src", "layer/tests", "tools/layerprobe")


def resolve(root, f, name):
    for d in [os.path.dirname(f)] + [os.path.join(root, x) for x in SEARCH]:
        p = os.path.join(d, name)
        if os.path.exists(p):
            return os.path.normpath(p)
    return None


def available(root, f, seen=None):
    """Standard headers a file gets from its own #includes and those of the project headers it includes."""
    seen = set() if seen is None else seen
    if f in seen:
        return set()
    seen.add(f)
    text = open(f, encoding="utf-8").read()
    have = includes(text)
    for name in QUOTED.findall(text):
        p = resolve(root, f, name)
        if p and p.endswith(".h"):
            have |= available(root, p, seen)
    return have


def check(root):
    files = []
    for top in ("core", "tools/afrtest/src", "layer/src", "layer/tests", "tools/layerprobe"):
        for d, _, names in os.walk(os.path.join(root, top)):
            files += [os.path.join(d, x) for x in names if x.endswith((".cpp", ".h"))]
    findings = []
    for f in sorted(files):
        text = open(f, encoding="utf-8").read()
        have = available(root, f)
        code = strip(text)
        code = INC.sub("", code)
        for header, pat in NEEDS.items():
            if header in have:
                continue
            m = re.search(pat, code)
            if m:
                if header == "cerrno" and have & POSIX_ERRNO:
                    continue
                line = code[:m.start()].count("\n") + 1
                findings.append(f"{os.path.relpath(f, root)}:{line}: uses {m.group(0)!s} without #include <{header}>")
    return files, findings


def main():
    root = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
    root = os.path.abspath(root)
    files, findings = check(root)
    for x in findings:
        print("FAIL " + x)
    print(f"include lint: {len(files)} files, {len(NEEDS)} standard headers, {len(findings)} missing includes")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
