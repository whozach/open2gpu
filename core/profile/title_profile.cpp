// Open2GPU core: per-title profiles (docs/title-profiles.md). SPDX-License-Identifier: MIT
#include "profile/title_profile.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <system_error>
#include <utility>

namespace o2g::core::profile {

namespace fs = std::filesystem;

// ----------------------------------------------------------------- names
static constexpr const char* kApiNames[] = {"d3d9", "d3d10", "d3d11", "d3d12", "vulkan", "opengl"};
static constexpr const char* kAfrNames[] = {"allowed", "refused", "untested"};
static constexpr const char* kActionNames[] = {"copy", "recompute", "refuse"};
static constexpr const char* kClassNames[] = {"render-target", "depth-stencil", "uav-texture", "uav-buffer",
                                              "stream-out",    "texture",       "buffer",      "other"};
static_assert(sizeof(kClassNames) / sizeof(kClassNames[0]) == kClasses, "class names");
static constexpr const char* kWriteClassNames[] = {"constant", "vertex-index", "texture", "persistent"};
static_assert(sizeof(kWriteClassNames) / sizeof(kWriteClassNames[0]) == kWriteClasses, "write class names");

const char* name(Api a) { return kApiNames[int(a)]; }
const char* name(Afr a) { return kAfrNames[int(a)]; }
const char* name(Action a) { return kActionNames[int(a)]; }
const char* name(ResClass c) { return kClassNames[int(c)]; }
const char* name(WriteClass c) { return kWriteClassNames[int(c)]; }

template <typename E, size_t N>
static std::optional<E> lookupName(const char* const (&names)[N], std::string_view s) {
    for (size_t i = 0; i < N; ++i)
        if (s == names[i]) return E(i);
    return std::nullopt;
}
std::optional<Api> parseApi(std::string_view s) { return lookupName<Api>(kApiNames, s); }
std::optional<ResClass> parseClass(std::string_view s) { return lookupName<ResClass>(kClassNames, s); }

// ----------------------------------------------------------------- strict JSON
namespace {

struct JValue {
    enum Type { Null, Bool, Int, Num, Str, Arr, Obj } t = Null;
    bool b = false;
    int64_t i = 0;
    double d = 0;
    std::string s;
    std::vector<JValue> a;
    std::vector<std::pair<std::string, JValue>> o;
};

const char* typeName(JValue::Type t) {
    switch (t) {
        case JValue::Null: return "null";
        case JValue::Bool: return "a boolean";
        case JValue::Int: return "an integer";
        case JValue::Num: return "a number";
        case JValue::Str: return "a string";
        case JValue::Arr: return "an array";
        case JValue::Obj: return "an object";
    }
    return "?";
}

// Valid UTF-8 (no overlongs, no surrogates, <= U+10FFFF). Returns the offset of the first bad byte or npos.
size_t badUtf8(std::string_view s) {
    size_t i = 0, n = s.size();
    while (i < n) {
        unsigned char c = s[i];
        if (c < 0x80) { ++i; continue; }
        int len;
        uint32_t cp;
        if (c >= 0xC2 && c <= 0xDF) { len = 2; cp = c & 0x1F; }
        else if (c >= 0xE0 && c <= 0xEF) { len = 3; cp = c & 0x0F; }
        else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07; }
        else return i;
        if (i + len > n) return i;
        for (int k = 1; k < len; ++k) {
            unsigned char cc = s[i + k];
            if ((cc & 0xC0) != 0x80) return i;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if ((len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
            (cp >= 0xD800 && cp <= 0xDFFF))
            return i;
        i += len;
    }
    return std::string_view::npos;
}

void putUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) out += char(cp);
    else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F));
    } else {
        out += char(0xF0 | (cp >> 18)); out += char(0x80 | ((cp >> 12) & 0x3F));
        out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F));
    }
}

class Parser {
public:
    explicit Parser(std::string_view t) : t_(t) {}
    bool run(JValue& out) {
        ws();
        if (!value(out, 0, "$")) return false;
        ws();
        if (p_ != t_.size()) return fail("$", "text after the end of the document");
        return true;
    }
    std::string error;

private:
    std::string_view t_;
    size_t p_ = 0;

    bool fail(const std::string& path, const std::string& what) {
        if (error.empty()) error = path + ": " + what + " (byte " + std::to_string(p_) + ")";
        return false;
    }
    void ws() {
        while (p_ < t_.size() && (t_[p_] == ' ' || t_[p_] == '\t' || t_[p_] == '\n' || t_[p_] == '\r')) ++p_;
    }
    bool lit(const char* w) {
        size_t n = std::strlen(w);
        if (t_.substr(p_, n) != w) return false;
        p_ += n;
        return true;
    }
    bool value(JValue& v, int depth, const std::string& path) {
        if (p_ >= t_.size()) return fail(path, "unexpected end of the text");
        char c = t_[p_];
        if (c == '{') return object(v, depth + 1, path);
        if (c == '[') return array(v, depth + 1, path);
        if (c == '"') { v.t = JValue::Str; return string(v.s, path); }
        if (c == '-' || (c >= '0' && c <= '9')) return number(v, path);
        if (lit("true")) { v.t = JValue::Bool; v.b = true; return true; }
        if (lit("false")) { v.t = JValue::Bool; v.b = false; return true; }
        if (lit("null")) { v.t = JValue::Null; return true; }
        return fail(path, "not a JSON value");
    }
    bool object(JValue& v, int depth, const std::string& path) {
        if (depth > kMaxDepth) return fail(path, "nested too deep");
        v.t = JValue::Obj;
        ++p_;
        ws();
        if (p_ < t_.size() && t_[p_] == '}') { ++p_; return true; }
        std::set<std::string> keys;
        for (;;) {
            ws();
            if (p_ >= t_.size() || t_[p_] != '"') return fail(path, "expected a key");
            std::string k;
            if (!string(k, path)) return false;
            if (!keys.insert(k).second) return fail(path + "." + k, "duplicate key");
            if (keys.size() > 64) return fail(path, "too many keys");
            ws();
            if (p_ >= t_.size() || t_[p_] != ':') return fail(path + "." + k, "expected ':'");
            ++p_;
            ws();
            JValue child;
            if (!value(child, depth, path + "." + k)) return false;
            v.o.emplace_back(std::move(k), std::move(child));
            ws();
            if (p_ < t_.size() && t_[p_] == ',') { ++p_; continue; }
            if (p_ < t_.size() && t_[p_] == '}') { ++p_; return true; }
            return fail(path, "expected ',' or '}'");
        }
    }
    bool array(JValue& v, int depth, const std::string& path) {
        if (depth > kMaxDepth) return fail(path, "nested too deep");
        v.t = JValue::Arr;
        ++p_;
        ws();
        if (p_ < t_.size() && t_[p_] == ']') { ++p_; return true; }
        for (;;) {
            ws();
            if (v.a.size() >= kMaxTitles) return fail(path, "too many items");
            JValue child;
            if (!value(child, depth, path + "[" + std::to_string(v.a.size()) + "]")) return false;
            v.a.push_back(std::move(child));
            ws();
            if (p_ < t_.size() && t_[p_] == ',') { ++p_; continue; }
            if (p_ < t_.size() && t_[p_] == ']') { ++p_; return true; }
            return fail(path, "expected ',' or ']'");
        }
    }
    static int hex(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }
    bool hex4(uint32_t& cp) {
        if (p_ + 4 > t_.size()) return false;
        cp = 0;
        for (int k = 0; k < 4; ++k) {
            int h = hex(t_[p_ + k]);
            if (h < 0) return false;
            cp = cp * 16 + uint32_t(h);
        }
        p_ += 4;
        return true;
    }
    bool string(std::string& out, const std::string& path) {
        ++p_;  // opening quote
        for (;;) {
            if (p_ >= t_.size()) return fail(path, "unterminated string");
            unsigned char c = t_[p_];
            if (c == '"') { ++p_; return true; }
            if (c < 0x20) return fail(path, "control character in a string");
            if (c != '\\') { out += char(c); ++p_; continue; }
            ++p_;
            if (p_ >= t_.size()) return fail(path, "unterminated string");
            char e = t_[p_++];
            switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    uint32_t cp;
                    if (!hex4(cp)) return fail(path, "bad \\u escape");
                    if (cp >= 0xDC00 && cp <= 0xDFFF) return fail(path, "lone low surrogate");
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        uint32_t lo;
                        if (!(p_ + 1 < t_.size() && t_[p_] == '\\' && t_[p_ + 1] == 'u')) return fail(path, "lone high surrogate");
                        p_ += 2;
                        if (!hex4(lo) || lo < 0xDC00 || lo > 0xDFFF) return fail(path, "lone high surrogate");
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    putUtf8(out, cp);
                    break;
                }
                default: return fail(path, "bad escape");
            }
        }
    }
    bool number(JValue& v, const std::string& path) {
        size_t s = p_;
        bool isInt = true;
        if (t_[p_] == '-') ++p_;
        if (p_ >= t_.size() || !(t_[p_] >= '0' && t_[p_] <= '9')) return fail(path, "bad number");
        if (t_[p_] == '0') {
            ++p_;
            if (p_ < t_.size() && t_[p_] >= '0' && t_[p_] <= '9') return fail(path, "leading zero");
        } else {
            while (p_ < t_.size() && t_[p_] >= '0' && t_[p_] <= '9') ++p_;
        }
        if (p_ < t_.size() && t_[p_] == '.') {
            isInt = false;
            ++p_;
            if (p_ >= t_.size() || !(t_[p_] >= '0' && t_[p_] <= '9')) return fail(path, "bad number");
            while (p_ < t_.size() && t_[p_] >= '0' && t_[p_] <= '9') ++p_;
        }
        if (p_ < t_.size() && (t_[p_] == 'e' || t_[p_] == 'E')) {
            isInt = false;
            ++p_;
            if (p_ < t_.size() && (t_[p_] == '+' || t_[p_] == '-')) ++p_;
            if (p_ >= t_.size() || !(t_[p_] >= '0' && t_[p_] <= '9')) return fail(path, "bad number");
            while (p_ < t_.size() && t_[p_] >= '0' && t_[p_] <= '9') ++p_;
        }
        if (p_ - s > 32) return fail(path, "number too long");
        const char* b = t_.data() + s;
        const char* e = t_.data() + p_;
        if (isInt) {
            v.t = JValue::Int;
            auto r = std::from_chars(b, e, v.i);
            if (r.ec != std::errc() || r.ptr != e) return fail(path, "integer out of range");
        } else {
            v.t = JValue::Num;
            auto r = std::from_chars(b, e, v.d);
            if (r.ec != std::errc() || r.ptr != e || !std::isfinite(v.d)) return fail(path, "number out of range");
        }
        return true;
    }
};

// ----------------------------------------------------------------- field checks
uint32_t nextCp(std::string_view s, size_t& i) {  // s is valid UTF-8
    unsigned char c = s[i];
    if (c < 0x80) { ++i; return c; }
    int len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
    uint32_t cp = c & (len == 2 ? 0x1F : len == 3 ? 0x0F : 0x07);
    for (int k = 1; k < len; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
    i += len;
    return cp;
}

// Text a person reads: no control or format characters that hide or reorder text.
std::string textProblem(std::string_view s, size_t maxChars, bool allowEmpty) {
    if (badUtf8(s) != std::string_view::npos) return "not valid UTF-8";
    if (s.empty()) return allowEmpty ? "" : "must not be empty";
    size_t n = 0;
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = nextCp(s, i);
        ++n;
        if (cp < 0x20 || (cp >= 0x7F && cp <= 0x9F)) return "control character";
        if (cp == 0x200E || cp == 0x200F || (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069) ||
            cp == 0x2028 || cp == 0x2029 || cp == 0xFEFF || cp == 0x061C)
            return "direction or invisible format character";
    }
    if (n > maxChars) return "longer than " + std::to_string(maxChars) + " characters";
    if (s.front() == ' ' || s.back() == ' ') return "leading or trailing space";
    return "";
}

std::string idProblem(std::string_view s) {
    if (s.empty() || s.size() > 64) return "must be 1 to 64 characters";
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return "only a-z, 0-9 and '-'";
    if (s.front() == '-' || s.back() == '-') return "must not start or end with '-'";
    return "";
}

std::string exeProblem(std::string_view s) {
    std::string t = textProblem(s, 255, false);
    if (!t.empty()) return t;
    if (s.size() > 255) return "longer than 255 bytes";
    if (s == "." || s == "..") return "not a file name";
    for (char c : s)
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            return "a file name only (no path, drive or wildcard characters)";
    return "";
}

std::string runRefProblem(std::string_view s) {
    if (s.empty() || s.size() > 200) return "must be 1 to 200 characters";
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == '-' || c == '/'))
            return "only A-Z, a-z, 0-9, '.', '_', '-' and '/'";
    if (s.front() == '/' || s.back() == '/') return "a relative folder name (no leading or trailing '/')";
    size_t b = 0;
    for (;;) {
        size_t e = s.find('/', b);
        std::string_view seg = s.substr(b, e == std::string_view::npos ? std::string_view::npos : e - b);
        if (seg.empty() || seg == "." || seg == "..") return "no empty, '.' or '..' parts";
        if (e == std::string_view::npos) break;
        b = e + 1;
    }
    return "";
}

std::string dateProblem(std::string_view s) {
    if (s.empty()) return "";
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') return "must be \"\" or YYYY-MM-DD";
    for (int k : {0, 1, 2, 3, 5, 6, 8, 9})
        if (s[k] < '0' || s[k] > '9') return "must be \"\" or YYYY-MM-DD";
    int y = std::stoi(std::string(s.substr(0, 4))), m = std::stoi(std::string(s.substr(5, 2))),
        d = std::stoi(std::string(s.substr(8, 2)));
    static const int dim[] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (y < 2000 || y > 2099 || m < 1 || m > 12 || d < 1 || d > dim[m - 1]) return "not a date";
    if (m == 2 && d == 29 && !((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return "not a date";
    return "";
}

bool isHex64(std::string_view s) {
    if (s.size() != 64) return false;
    for (char c : s)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

// Object reader: exactly the listed keys, each present once.
struct Obj {
    const JValue& v;
    std::string path;
    std::string* err;
    bool keysExactly(std::initializer_list<const char*> keys) {
        if (v.t != JValue::Obj) return bad(path, std::string("must be an object, not ") + typeName(v.t));
        for (auto& kv : v.o) {
            bool known = false;
            for (const char* k : keys) known = known || kv.first == k;
            if (!known) return bad(path + "." + kv.first, "unknown key");
        }
        for (const char* k : keys)
            if (!get(k)) return bad(path + "." + k, "missing");
        return true;
    }
    const JValue* get(const char* k) const {
        for (auto& kv : v.o)
            if (kv.first == k) return &kv.second;
        return nullptr;
    }
    bool bad(const std::string& p, const std::string& what) {
        if (err->empty()) *err = p + ": " + what;
        return false;
    }
    bool str(const char* k, std::string& out) {
        const JValue* x = get(k);
        if (x->t != JValue::Str) return bad(path + "." + k, std::string("must be a string, not ") + typeName(x->t));
        out = x->s;
        return true;
    }
    bool integer(const char* k, uint64_t lo, uint64_t hi, uint64_t& out) {
        const JValue* x = get(k);
        if (x->t != JValue::Int) return bad(path + "." + k, std::string("must be an integer, not ") + typeName(x->t));
        if (x->i < 0 || uint64_t(x->i) < lo || uint64_t(x->i) > hi)
            return bad(path + "." + k, "out of range " + std::to_string(lo) + ".." + std::to_string(hi));
        out = uint64_t(x->i);
        return true;
    }
    bool number(const char* k, double lo, double hi, double& out) {
        const JValue* x = get(k);
        if (x->t != JValue::Int && x->t != JValue::Num)
            return bad(path + "." + k, std::string("must be a number, not ") + typeName(x->t));
        double d = x->t == JValue::Int ? double(x->i) : x->d;
        if (!(d >= lo && d <= hi)) return bad(path + "." + k, "out of range");
        out = d;
        return true;
    }
};

}  // namespace

// ----------------------------------------------------------------- validation of one title
std::string validate(const Title& t, const std::string& path) {
    auto f = [&](const std::string& field, const std::string& what) { return path + "." + field + ": " + what; };
    std::string p;
    if (!(p = idProblem(t.id)).empty()) return f("id", p);
    if (!(p = textProblem(t.name, 80, false)).empty()) return f("name", p);
    if (!(p = exeProblem(t.exe)).empty()) return f("match.exe", p);
    if (!(p = textProblem(t.reason, 400, true)).empty()) return f("reason", p);
    if (!(p = textProblem(t.notes, 400, true)).empty()) return f("notes", p);
    if (!(p = dateProblem(t.tested)).empty()) return f("tested", p);
    if (t.copyBudgetMib && !(*t.copyBudgetMib >= 0 && *t.copyBudgetMib <= kMaxBudgetMib))
        return f("copy_budget_mib", "out of range");
    bool anyRefuseRule = false, anyRule = false;
    for (auto& r : t.rules) {
        anyRule = anyRule || r.has_value();
        anyRefuseRule = anyRefuseRule || (r && *r == Action::Refuse);
    }
    if (t.evidence) {
        const Evidence& e = *t.evidence;
        std::string ep = "evidence.";
        if (e.simulated) return f(ep + "simulated", "built from SIMULATED runs: a rehearsal is never evidence");
        if (!(p = runRefProblem(e.run)).empty()) return f(ep + "run", p);
        if (e.detector != kDetector) return f(ep + "detector", std::string("must be \"") + kDetector + "\"");
        if (!isHex64(e.logSha256)) return f(ep + "log_sha256", "must be 64 lowercase hex digits");
        if (e.frames < 1) return f(ep + "frames", "must be at least 1");
        if (e.framesWithCross > e.frames) return f(ep + "frames_with_cross", "more than frames");
        if (!std::is_sorted(e.classesSeen.begin(), e.classesSeen.end()) ||
            std::adjacent_find(e.classesSeen.begin(), e.classesSeen.end()) != e.classesSeen.end())
            return f(ep + "classes_seen", "must be sorted and unique");
        bool none = e.resources == 0;
        if (none != e.classesSeen.empty() || none != (e.framesWithCross == 0) || (none && e.maxReads != 0) ||
            (none && e.maxCopyMib != 0))
            return f(ep + "resources", "disagrees with frames_with_cross, max_reads, max_copy_mib or classes_seen");
        if (e.classesSeen.size() > e.resources) return f(ep + "classes_seen", "more classes than resources");
        if (!(e.mibPerFrame >= 0 && e.mibPerFrame <= 1e6)) return f(ep + "mib_per_frame", "out of range");
        if (!(e.maxCopyMib >= 0 && e.maxCopyMib <= 1e6)) return f(ep + "max_copy_mib", "out of range");
        if (e.mibPerFrame > 0 && none) return f(ep + "mib_per_frame", "copies with no resource");
        if (e.unclearedFirstReads && *e.unclearedFirstReads > 1000000) return f(ep + "uncleared_first_reads", "out of range");
        if (e.mirroredWriteMib)
            for (size_t c = 0; c < kWriteClasses; ++c)
                if (!((*e.mirroredWriteMib)[c] >= 0 && (*e.mirroredWriteMib)[c] <= 1e6))
                    return f(ep + "mirrored_write_mib_per_frame." + kWriteClassNames[c], "out of range");
    }
    switch (t.afr) {
        case Afr::Allowed: {
            if (!t.evidence) return f("evidence", "\"allowed\" needs evidence from a detection run");
            const Evidence& e = *t.evidence;
            if (!t.reason.empty()) return f("reason", "must be empty when \"allowed\"");
            if (anyRefuseRule) return f("rules", "a \"refuse\" rule cannot be in an \"allowed\" entry");
            if (e.frames < kMinDetectFrames)
                return f("evidence.frames", "\"allowed\" needs at least " + std::to_string(kMinDetectFrames) + " detected frames");
            for (ResClass c : e.classesSeen)
                if (t.rule(c) != Action::Copy)
                    return f(std::string("rules.") + name(c), "the evidence saw this class cross GPUs: it must be \"copy\"");
            if (!e.classesSeen.empty()) {
                if (!t.copyBudgetMib) return f("copy_budget_mib", "\"allowed\" with copies needs a budget (null means 0)");
                if (e.maxCopyMib > *t.copyBudgetMib) return f("copy_budget_mib", "below the evidence's max_copy_mib");
            }
            break;
        }
        case Afr::Refused:
            if (t.reason.empty()) return f("reason", "\"refused\" needs a reason");
            break;
        case Afr::Untested:
            if (t.evidence) return f("evidence", "must be null when \"untested\"");
            if (anyRule) return f("rules", "must be empty when \"untested\"");
            break;
    }
    return "";
}

// ----------------------------------------------------------------- loader
static bool readTitle(const JValue& v, const std::string& path, Title& t, std::string& err) {
    Obj o{v, path, &err};
    if (!o.keysExactly({"id", "name", "match", "api", "afr", "reason", "copy_budget_mib", "rules", "evidence", "tested",
                        "notes"}))
        return false;
    std::string api, afr;
    if (!o.str("id", t.id) || !o.str("name", t.name) || !o.str("api", api) || !o.str("afr", afr) ||
        !o.str("reason", t.reason) || !o.str("tested", t.tested) || !o.str("notes", t.notes))
        return false;
    Obj m{*o.get("match"), path + ".match", &err};
    if (!m.keysExactly({"exe"}) || !m.str("exe", t.exe)) return false;
    auto a = parseApi(api);
    if (!a) return o.bad(path + ".api", "unknown API \"" + api.substr(0, 40) + "\"");
    t.api = *a;
    auto af = lookupName<Afr>(kAfrNames, afr);
    if (!af) return o.bad(path + ".afr", "must be allowed, refused or untested");
    t.afr = *af;
    const JValue* b = o.get("copy_budget_mib");
    if (b->t != JValue::Null) {
        double d;
        if (!o.number("copy_budget_mib", 0, kMaxBudgetMib, d)) return false;
        t.copyBudgetMib = d;
    }
    const JValue& rv = *o.get("rules");
    if (rv.t != JValue::Obj) return o.bad(path + ".rules", std::string("must be an object, not ") + typeName(rv.t));
    for (auto& kv : rv.o) {
        auto c = parseClass(kv.first);
        if (!c) return o.bad(path + ".rules." + kv.first, "unknown resource class");
        if (kv.second.t != JValue::Str) return o.bad(path + ".rules." + kv.first, "must be a string");
        auto act = lookupName<Action>(kActionNames, kv.second.s);
        if (!act) return o.bad(path + ".rules." + kv.first, "must be copy, recompute or refuse");
        t.rules[size_t(*c)] = *act;
    }
    const JValue& ev = *o.get("evidence");
    if (ev.t != JValue::Null) {
        Obj e{ev, path + ".evidence", &err};
        if (!e.keysExactly({"run", "detector", "log_sha256", "frames", "frames_with_cross", "resources", "max_reads",
                            "mib_per_frame", "max_copy_mib", "classes_seen", "uncleared_first_reads",
                            "mirrored_write_mib_per_frame", "simulated"}))
            return false;
        Evidence x;
        const JValue* sim = e.get("simulated");
        if (sim->t != JValue::Bool) return e.bad(e.path + ".simulated", "must be a boolean");
        x.simulated = sim->b;
        if (x.simulated) return e.bad(e.path + ".simulated", "built from SIMULATED runs: a rehearsal is never evidence");
        const uint64_t big = 1000000000ull;
        if (!e.str("run", x.run) || !e.str("detector", x.detector) || !e.str("log_sha256", x.logSha256) ||
            !e.integer("frames", 1, big, x.frames) || !e.integer("frames_with_cross", 0, big, x.framesWithCross) ||
            !e.integer("resources", 0, 1000000, x.resources) || !e.integer("max_reads", 0, 1000000, x.maxReads) ||
            !e.number("mib_per_frame", 0, 1e6, x.mibPerFrame) || !e.number("max_copy_mib", 0, 1e6, x.maxCopyMib))
            return false;
        const JValue& cs = *e.get("classes_seen");
        if (cs.t != JValue::Arr) return e.bad(e.path + ".classes_seen", "must be an array");
        for (size_t i = 0; i < cs.a.size(); ++i) {
            const JValue& c = cs.a[i];
            std::string cp = e.path + ".classes_seen[" + std::to_string(i) + "]";
            if (c.t != JValue::Str) return e.bad(cp, "must be a string");
            auto rc = parseClass(c.s);
            if (!rc) return e.bad(cp, "unknown resource class");
            x.classesSeen.push_back(*rc);
        }
        if (e.get("uncleared_first_reads")->t != JValue::Null) {
            uint64_t u;
            if (!e.integer("uncleared_first_reads", 0, 1000000, u)) return false;
            x.unclearedFirstReads = u;
        }
        const JValue& mw = *e.get("mirrored_write_mib_per_frame");
        if (mw.t != JValue::Null) {
            Obj m{mw, e.path + ".mirrored_write_mib_per_frame", &err};
            if (!m.keysExactly({"constant", "vertex-index", "texture", "persistent"})) return false;
            std::array<double, kWriteClasses> a{};
            for (size_t c = 0; c < kWriteClasses; ++c)
                if (!m.number(kWriteClassNames[c], 0, 1e6, a[c])) return false;
            x.mirroredWriteMib = a;
        }
        t.evidence = std::move(x);
    }
    std::string why = validate(t, path);
    if (!why.empty()) {
        err = why;
        return false;
    }
    return true;
}

static std::string lowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return out;
}

LoadResult parse(std::string_view text) {
    LoadResult r;
    if (text.size() > kMaxFileBytes) {
        r.error = "$: file larger than " + std::to_string(kMaxFileBytes) + " bytes";
        return r;
    }
    if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF") {
        r.error = "$: starts with a byte order mark";
        return r;
    }
    size_t bad = badUtf8(text);
    if (bad != std::string_view::npos) {
        r.error = "$: not valid UTF-8 at byte " + std::to_string(bad);
        return r;
    }
    JValue root;
    Parser ps(text);
    if (!ps.run(root)) {
        r.error = ps.error;
        return r;
    }
    Obj top{root, "$", &r.error};
    if (!top.keysExactly({"format", "version", "titles"})) return r;
    std::string fmt;
    if (!top.str("format", fmt)) return r;
    if (fmt != kFormat) {
        r.error = std::string("$.format: must be \"") + kFormat + "\"";
        return r;
    }
    uint64_t ver;
    if (!top.integer("version", 0, 1000000, ver)) return r;
    if (ver != uint64_t(kVersion)) {
        r.error = "$.version: version " + std::to_string(ver) + " is not supported (this build reads " +
                  std::to_string(kVersion) + ")";
        return r;
    }
    const JValue& ts = *top.get("titles");
    if (ts.t != JValue::Arr) {
        r.error = "$.titles: must be an array";
        return r;
    }
    std::set<std::string> ids;
    std::set<std::pair<std::string, int>> matches;
    for (size_t i = 0; i < ts.a.size(); ++i) {
        std::string path = "$.titles[" + std::to_string(i) + "]";
        Title t;
        if (!readTitle(ts.a[i], path, t, r.error)) {
            r.profiles.titles.clear();
            return r;
        }
        if (!ids.insert(t.id).second) {
            r.error = path + ".id: duplicate id \"" + t.id + "\"";
            r.profiles.titles.clear();
            return r;
        }
        if (!matches.insert({lowerAscii(t.exe), int(t.api)}).second) {
            r.error = path + ".match.exe: another entry has the same exe and api";
            r.profiles.titles.clear();
            return r;
        }
        r.profiles.titles.push_back(std::move(t));
    }
    r.ok = true;
    return r;
}

LoadResult load(const std::string& path) {
    LoadResult r;
    std::error_code ec;
    fs::path p = fs::u8path(path);
    auto st = fs::status(p, ec);
    if (ec || !fs::is_regular_file(st)) {
        r.error = "$: not a readable regular file";
        return r;
    }
    auto size = fs::file_size(p, ec);
    if (ec) {
        r.error = "$: cannot read the size";
        return r;
    }
    if (size > kMaxFileBytes) {
        r.error = "$: file larger than " + std::to_string(kMaxFileBytes) + " bytes";
        return r;
    }
    std::ifstream f(p, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (!f.good() && !f.eof()) {
        r.error = "$: read error";
        return r;
    }
    return parse(text);
}

// ----------------------------------------------------------------- writer
static void putStr(std::string& o, std::string_view s) {
    o += '"';
    for (char c : s) {
        if (c == '"') o += "\\\"";
        else if (c == '\\') o += "\\\\";
        else if (static_cast<unsigned char>(c) < 0x20) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", unsigned(static_cast<unsigned char>(c)));
            o += b;
        } else o += c;
    }
    o += '"';
}

static void putNum(std::string& o, double d) {
    char b[64];
    auto r = std::to_chars(b, b + sizeof b, d);
    o.append(b, r.ptr);
}

std::string serialize(const Profiles& p) {
    std::vector<const Title*> ts;
    for (auto& t : p.titles) ts.push_back(&t);
    std::sort(ts.begin(), ts.end(), [](const Title* a, const Title* b) { return a->id < b->id; });
    std::string o = "{\n  \"format\": ";
    putStr(o, kFormat);
    o += ",\n  \"version\": " + std::to_string(kVersion) + ",\n  \"titles\": [";
    for (size_t i = 0; i < ts.size(); ++i) {
        const Title& t = *ts[i];
        o += i ? ",\n    {\n" : "\n    {\n";
        auto field = [&](const char* k) { o += "      \""; o += k; o += "\": "; };
        field("id"); putStr(o, t.id); o += ",\n";
        field("name"); putStr(o, t.name); o += ",\n";
        field("match"); o += "{\"exe\": "; putStr(o, t.exe); o += "},\n";
        field("api"); putStr(o, name(t.api)); o += ",\n";
        field("afr"); putStr(o, name(t.afr)); o += ",\n";
        field("reason"); putStr(o, t.reason); o += ",\n";
        field("copy_budget_mib");
        if (t.copyBudgetMib) putNum(o, *t.copyBudgetMib);
        else o += "null";
        o += ",\n";
        field("rules"); o += "{";
        bool first = true;
        for (size_t c = 0; c < kClasses; ++c)
            if (t.rules[c]) {
                o += first ? "" : ", ";
                first = false;
                putStr(o, kClassNames[c]);
                o += ": ";
                putStr(o, name(*t.rules[c]));
            }
        o += "},\n";
        field("evidence");
        if (!t.evidence) o += "null";
        else {
            const Evidence& e = *t.evidence;
            o += "{\n        \"run\": "; putStr(o, e.run);
            o += ",\n        \"detector\": "; putStr(o, e.detector);
            o += ",\n        \"log_sha256\": "; putStr(o, e.logSha256);
            o += ",\n        \"frames\": " + std::to_string(e.frames);
            o += ",\n        \"frames_with_cross\": " + std::to_string(e.framesWithCross);
            o += ",\n        \"resources\": " + std::to_string(e.resources);
            o += ",\n        \"max_reads\": " + std::to_string(e.maxReads);
            o += ",\n        \"mib_per_frame\": "; putNum(o, e.mibPerFrame);
            o += ",\n        \"max_copy_mib\": "; putNum(o, e.maxCopyMib);
            o += ",\n        \"classes_seen\": [";
            for (size_t c = 0; c < e.classesSeen.size(); ++c) {
                if (c) o += ", ";
                putStr(o, name(e.classesSeen[c]));
            }
            o += "],\n        \"uncleared_first_reads\": ";
            o += e.unclearedFirstReads ? std::to_string(*e.unclearedFirstReads) : "null";
            o += ",\n        \"mirrored_write_mib_per_frame\": ";
            if (!e.mirroredWriteMib) o += "null";
            else {
                o += "{";
                for (size_t c = 0; c < kWriteClasses; ++c) {
                    o += c ? ", \"" : "\"";
                    o += kWriteClassNames[c];
                    o += "\": ";
                    putNum(o, (*e.mirroredWriteMib)[c]);
                }
                o += "}";
            }
            o += ",\n        \"simulated\": ";
            o += e.simulated ? "true" : "false";
            o += "\n      }";
        }
        o += ",\n";
        field("tested"); putStr(o, t.tested); o += ",\n";
        field("notes"); putStr(o, t.notes); o += "\n    }";
    }
    o += ts.empty() ? "]\n}\n" : "\n  ]\n}\n";
    return o;
}

// ----------------------------------------------------------------- decision
Decision decide(const Profiles& p, std::string_view exe, Api api) {
    Decision d;
    std::string key = lowerAscii(exe);
    for (auto& t : p.titles)
        if (t.api == api && lowerAscii(t.exe) == key) {
            d.title = &t;
            d.afr = t.afr == Afr::Allowed;
            d.why = d.afr ? "allowed by the title profile" : t.afr == Afr::Refused ? "refused: " + t.reason
                                                                                    : "untested: one GPU";
            return d;
        }
    d.why = "no title profile entry: one GPU";
    return d;
}

LoadResult loadFromEnv() {
    const char* p = std::getenv("O2G_TITLE_PROFILES");
    if (!p || !*p) {
        LoadResult r;
        r.error = "$: O2G_TITLE_PROFILES is not set";
        return r;
    }
    return load(p);
}

Decision decideFromEnv(std::string_view exe, Api api) {
    static_assert(std::string_view(kEnvPath) == "O2G_TITLE_PROFILES", "the name read above");
    LoadResult r = loadFromEnv();
    if (!r.ok) {
        Decision d;
        d.why = "no valid title profile file (" + r.error + "): one GPU";
        return d;
    }
    Decision d = decide(r.profiles, exe, api);
    d.title = nullptr;  // the profiles do not outlive this call
    return d;
}

// ----------------------------------------------------------------- detection logs
static bool readU64(std::string_view s, size_t& p, uint64_t& out) {
    size_t b = p;
    while (p < s.size() && s[p] >= '0' && s[p] <= '9') ++p;
    if (p == b || p - b > 19) return false;
    auto r = std::from_chars(s.data() + b, s.data() + p, out);
    return r.ec == std::errc();
}
static bool readDouble(std::string_view s, size_t& p, double& out) {
    size_t b = p;
    while (p < s.size() && (std::strchr("0123456789.eE+-", s[p]) != nullptr) && s[p] != '\0') ++p;
    if (p == b) return false;
    auto r = std::from_chars(s.data() + b, s.data() + p, out);
    if (r.ec != std::errc() || !std::isfinite(out) || out < 0) return false;
    p = size_t(r.ptr - s.data());
    return true;
}
static bool expect(std::string_view s, size_t& p, std::string_view w) {
    if (s.substr(p, w.size()) != w) return false;
    p += w.size();
    return true;
}

// "O2G: step F: GPU<g> reads <desc> (<kib> KiB) via <via> in frame <f>; last written on GPU<w> in frame <wf>"
static bool parseCrossLine(std::string_view line, Cross& c) {
    static constexpr std::string_view kTag = "O2G: step F: GPU";
    size_t p = line.find(kTag);
    if (p == std::string_view::npos) return false;
    p += kTag.size();
    if (p >= line.size() || line[p] < '0' || line[p] > '9') return false;
    c.gpu = line[p++] - '0';
    if (!expect(line, p, " reads ")) return false;
    size_t kibAt = line.find(" KiB) via ", p);
    if (kibAt == std::string_view::npos) return false;
    size_t open = line.rfind(" (", kibAt);
    if (open == std::string_view::npos || open < p) return false;
    std::string_view desc = line.substr(p, open - p);
    size_t q = open + 2;
    if (!readU64(line, q, c.kib) || q != kibAt) return false;
    q = kibAt + std::string_view(" KiB) via ").size();
    size_t inAt = line.find(" in frame ", q);
    if (inAt == std::string_view::npos) return false;
    c.via = std::string(line.substr(q, inAt - q));
    q = inAt + std::string_view(" in frame ").size();
    if (!readU64(line, q, c.frame)) return false;
    if (!expect(line, q, "; last written on GPU")) return false;
    if (q >= line.size() || line[q] < '0' || line[q] > '9') return false;
    c.writer = line[q++] - '0';
    if (!expect(line, q, " in frame ")) return false;
    if (!readU64(line, q, c.writtenFrame)) return false;
    // kind and bind flags from the description
    size_t sp = desc.find(' ');
    std::string_view kind = desc.substr(0, sp);
    if (kind == "texture1d" || kind == "texture2d" || kind == "texture3d" || kind == "buffer") c.kind = std::string(kind);
    else c.kind = "resource";
    size_t bp = desc.find("bind 0x");
    if (bp != std::string_view::npos) {
        bp += 7;
        size_t e = bp;
        while (e < desc.size() && std::isxdigit(static_cast<unsigned char>(desc[e]))) ++e;
        uint32_t v = 0;
        auto r = std::from_chars(desc.data() + bp, desc.data() + e, v, 16);
        if (r.ec == std::errc() && e > bp) {
            c.bind = v;
            c.hasBind = true;
        }
    }
    return true;
}

// "O2G: step F detection summary: <r> resources read on a GPU without their current contents; <fw> of <f>
//  frames had such reads; per frame avg <avg> reads (max <m>), <mib> MiB"
static bool parseSummaryLine(std::string_view line, Detection& d) {
    static constexpr std::string_view kTag = "O2G: step F detection summary: ";
    size_t p = line.find(kTag);
    if (p == std::string_view::npos) return false;
    p += kTag.size();
    uint64_t r, fw, f, m;
    double avg, mib;
    if (!readU64(line, p, r) || !expect(line, p, " resources read on a GPU without their current contents; ") ||
        !readU64(line, p, fw) || !expect(line, p, " of ") || !readU64(line, p, f) ||
        !expect(line, p, " frames had such reads; per frame avg ") || !readDouble(line, p, avg) ||
        !expect(line, p, " reads (max ") || !readU64(line, p, m) || !expect(line, p, "), ") ||
        !readDouble(line, p, mib) || !expect(line, p, " MiB"))
        return false;
    d.resources = r;
    d.framesWith = fw;
    d.frames = f;
    d.avgReads = avg;
    d.maxReads = m;
    d.mibPerFrame = mib;
    ++d.summaries;
    return true;
}

static bool parseClearLine(std::string_view line, Detection& d) {
    static constexpr std::string_view kTag = "O2G: step F clear check: ";
    size_t p = line.find(kTag) + kTag.size();
    uint64_t n;
    if (!readU64(line, p, n) || !expect(line, p, " render targets/UAVs first read without a prior clear")) return false;
    d.unclearedFirstReads = n;
    ++d.clearLines;
    return true;
}

static bool parseMirroredLine(std::string_view line, Detection& d) {
    static constexpr std::string_view kTag = "O2G: mirrored writes per frame: ";
    size_t p = line.find(kTag) + kTag.size();
    std::array<double, kWriteClasses> a{};
    for (size_t c = 0; c < kWriteClasses; ++c) {
        if (c && !expect(line, p, ", ")) return false;
        if (!expect(line, p, kWriteClassNames[c]) || !expect(line, p, " ") || !readDouble(line, p, a[c]) ||
            !expect(line, p, " MiB"))
            return false;
    }
    d.mirroredWriteMib = a;
    ++d.mirroredLines;
    return true;
}

// "O2G: step F work per frame: draws <a> (indirect <b>), dispatches <c> (indirect <d>); <n> frames"
static bool parseWorkLine(std::string_view line, Detection& d) {
    static constexpr std::string_view kTag = "O2G: step F work per frame: ";
    size_t p = line.find(kTag) + kTag.size();
    double a, b, c, e;
    uint64_t n;
    if (!expect(line, p, "draws ") || !readDouble(line, p, a) || !expect(line, p, " (indirect ") ||
        !readDouble(line, p, b) || !expect(line, p, "), dispatches ") || !readDouble(line, p, c) ||
        !expect(line, p, " (indirect ") || !readDouble(line, p, e) || !expect(line, p, "); ") ||
        !readU64(line, p, n) || !expect(line, p, " frames") || p != line.size())
        return false;
    // averages per frame: not negative, indirect a part of its total
    if (!(a >= 0 && b >= 0 && c >= 0 && e >= 0 && b <= a && e <= c)) return false;
    d.draws = a, d.drawsIndirect = b, d.dispatches = c, d.dispatchesIndirect = e, d.workFrames = n;
    ++d.workLines;
    return true;
}

// "O2G: step F first cross position: <n> frames, min <x>, median <x>, p90 <x>" or "...: 0 frames, none"
static bool parseCrossPosLine(std::string_view line, Detection& d) {
    static constexpr std::string_view kTag = "O2G: step F first cross position: ";
    size_t p = line.find(kTag) + kTag.size();
    uint64_t n;
    if (!readU64(line, p, n) || !expect(line, p, " frames, ")) return false;
    if (n == 0) {
        if (!expect(line, p, "none") || p != line.size()) return false;
        d.crossPosFrames = 0, d.crossPosMin = d.crossPosMedian = d.crossPosP90 = 0;
        ++d.crossPosLines;
        return true;
    }
    double mn, md, p90;
    if (!expect(line, p, "min ") || !readDouble(line, p, mn) || !expect(line, p, ", median ") ||
        !readDouble(line, p, md) || !expect(line, p, ", p90 ") || !readDouble(line, p, p90) || p != line.size())
        return false;
    if (!(mn >= 0 && mn <= md && md <= p90 && p90 <= 1)) return false;
    d.crossPosFrames = n, d.crossPosMin = mn, d.crossPosMedian = md, d.crossPosP90 = p90;
    ++d.crossPosLines;
    return true;
}

Detection parseDetectionLog(std::string_view text) {
    Detection d;
    size_t b = 0;
    while (b < text.size()) {
        size_t e = text.find('\n', b);
        if (e == std::string_view::npos) e = text.size();
        std::string_view line = text.substr(b, e - b);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.find("O2G: step F detection on") != std::string_view::npos) {
            d.on = true;
            if (line.find("logical owners") != std::string_view::npos) d.logical = true;
        }
        if (line.find("O2G: step F owners: logical") != std::string_view::npos) d.logical = true;
        if (line.find("O2G: step F clear check: ") != std::string_view::npos) {
            if (!parseClearLine(line, d)) ++d.brokenCounterLines;
        } else if (line.find("O2G: mirrored writes per frame: ") != std::string_view::npos) {
            if (!parseMirroredLine(line, d)) ++d.brokenCounterLines;
        } else if (line.find("O2G: step F work per frame: ") != std::string_view::npos) {
            if (!parseWorkLine(line, d)) ++d.brokenCounterLines;
        } else if (line.find("O2G: step F first cross position: ") != std::string_view::npos) {
            if (!parseCrossPosLine(line, d)) ++d.brokenCounterLines;
        }
        Cross c;
        if (parseCrossLine(line, c)) d.crosses.push_back(std::move(c));
        else if (line.find("O2G: step F detection summary: ") != std::string_view::npos) {
            if (!parseSummaryLine(line, d)) ++d.brokenSummaries;  // makes the log unusable
        }
        b = e + 1;
    }
    return d;
}

ResClass classify(const Cross& c) {
    // D3D11_BIND_*: 0x10 stream output, 0x20 render target, 0x40 depth stencil, 0x80 unordered access
    bool tex = c.kind.rfind("texture", 0) == 0, buf = c.kind == "buffer";
    if (!c.hasBind || (!tex && !buf)) return ResClass::Other;
    if (c.bind & 0x40) return ResClass::DepthStencil;
    if (c.bind & 0x20) return ResClass::RenderTarget;
    if (tex && (c.bind & 0x80)) return ResClass::UavTexture;
    if (buf && (c.bind & 0x10)) return ResClass::StreamOut;
    if (buf && (c.bind & 0x80)) return ResClass::UavBuffer;
    return tex ? ResClass::Texture : ResClass::Buffer;
}

BuildResult buildTitle(const BuildInput& in, const Detection& d) {
    BuildResult r;
    auto fail = [&](const std::string& why) {
        r.error = why;
        return r;
    };
    if (in.simulated) return fail("SIMULATED run: a rehearsal is never evidence; no profile entry written");
    if (d.logical)
        return fail("logical owners on one GPU (O2G_AFR=logical): step F counts for diagnosis only; a profile entry "
                    "needs a two-GPU AFR run");
    if (!d.on && d.summaries == 0) return fail("no step F output (run without O2G_DETECT=1, or not in AFR mode)");
    if (d.brokenSummaries) return fail("a step F summary line could not be read");
    if (d.brokenCounterLines)
        return fail("a clear-check, mirrored-writes, work-per-frame or first-cross-position line could not be read");
    if (d.clearLines > 1 || d.mirroredLines > 1 || d.workLines > 1 || d.crossPosLines > 1)
        return fail("more than one clear-check, mirrored-writes, work-per-frame or first-cross-position line");
    if (d.summaries == 0) return fail("detection was on but there is no summary line (the run did not end normally)");
    if (d.summaries > 1) return fail(std::to_string(d.summaries) + " summary lines: one run, one process per folder");
    if (d.frames < kMinDetectFrames)
        return fail("only " + std::to_string(d.frames) + " frames detected; at least " + std::to_string(kMinDetectFrames) + " needed");
    if (d.crosses.size() != d.resources)
        return fail(std::to_string(d.crosses.size()) + " crossing lines but the summary counts " +
                    std::to_string(d.resources) + " resources (log cut or mixed)");
    if (d.framesWith > d.frames) return fail("summary: more frames with reads than frames");
    if ((d.resources == 0) != (d.framesWith == 0)) return fail("summary: resources and frames with reads disagree");
    Title& t = r.title;
    t.id = in.id;
    t.name = in.name;
    t.exe = in.exe;
    t.api = in.api;
    t.copyBudgetMib = in.budgetMib;
    t.tested = in.tested;
    t.notes = in.notes;
    Evidence e;
    e.run = in.runRef;
    e.logSha256 = in.logSha256;
    e.frames = d.frames;
    e.framesWithCross = d.framesWith;
    e.resources = d.resources;
    e.maxReads = d.maxReads;
    e.mibPerFrame = d.mibPerFrame;
    if (d.clearLines) e.unclearedFirstReads = d.unclearedFirstReads;
    if (d.mirroredLines) e.mirroredWriteMib = d.mirroredWriteMib;
    std::array<bool, kClasses> seen{};
    uint64_t kib = 0;
    for (auto& c : d.crosses) {
        seen[size_t(classify(c))] = true;
        kib += c.kib + 1;  // the log rounds bytes down to KiB: count each resource up to the next KiB
    }
    e.maxCopyMib = d.resources ? std::ceil(double(kib) / 1024.0 * 1000.0) / 1000.0 : 0.0;
    for (size_t c = 0; c < kClasses; ++c) {
        if (seen[c]) e.classesSeen.push_back(ResClass(c));
        t.rules[c] = seen[c] ? Action::Copy : Action::Recompute;  // not seen crossing in this run: each GPU writes its own
    }
    double budget = in.budgetMib.value_or(0.0);
    if (e.classesSeen.empty() || e.maxCopyMib <= budget) {
        t.afr = Afr::Allowed;
    } else {
        t.afr = Afr::Refused;
        char b[200];
        std::snprintf(b, sizeof b,
                      "step F: %llu resource(s) cross GPUs; copying them needs up to %.3f MiB per frame, over the "
                      "budget of %.3f MiB",
                      static_cast<unsigned long long>(e.resources), e.maxCopyMib, budget);
        t.reason = b;
    }
    t.evidence = std::move(e);
    std::string why = validate(t, "title");
    if (!why.empty()) return fail("the built entry is not valid: " + why);
    r.ok = true;
    return r;
}

// ----------------------------------------------------------------- run folders
static bool truthyJsonValue(std::string_view s, size_t p) {
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\n' || s[p] == '\r')) ++p;
    if (p >= s.size()) return true;  // cut file: fail closed
    if (s.compare(p, 5, "false") == 0 || s.compare(p, 4, "null") == 0) return false;
    if (s[p] == '0' && !(p + 1 < s.size() && (s[p + 1] == '.' || (s[p + 1] >= '0' && s[p + 1] <= '9')))) return false;
    if (s[p] == '"') {
        size_t e = s.find('"', p + 1);
        std::string v = lowerAscii(s.substr(p + 1, e == std::string_view::npos ? 0 : e - p - 1));
        while (!v.empty() && v.back() == ' ') v.pop_back();
        while (!v.empty() && v.front() == ' ') v.erase(v.begin());
        return !(v.empty() || v == "false" || v == "no" || v == "0");
    }
    return true;  // true, 1, any other value: simulated (fail closed)
}

static bool jsonSaysSimulated(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::string text;
    text.resize(1 << 22);
    f.read(&text[0], std::streamsize(text.size()));
    text.resize(size_t(f.gcount()));
    for (size_t at = text.find("\"simulated\""); at != std::string::npos; at = text.find("\"simulated\"", at + 1)) {
        size_t p = at + 11;
        while (p < text.size() && (text[p] == ' ' || text[p] == '\t' || text[p] == '\n' || text[p] == '\r')) ++p;
        if (p < text.size() && text[p] == ':' && truthyJsonValue(text, p + 1)) return true;
    }
    return false;
}

std::vector<std::string> simulatedReasons(const std::string& runDir, const std::string& root) {
    std::vector<std::string> out;
    std::error_code ec;
    fs::path run = fs::absolute(fs::u8path(runDir), ec).lexically_normal();
    fs::path top = fs::absolute(fs::u8path(root.empty() ? runDir : root), ec).lexically_normal();
    auto strip = [](fs::path p) {
        std::string s = p.generic_u8string();
        while (s.size() > 1 && s.back() == '/') s.pop_back();
        return fs::u8path(s);
    };
    run = strip(run);
    top = strip(top);
    for (fs::path d = run;; d = d.parent_path()) {  // the folder and its parents up to root
        if (fs::exists(fs::symlink_status(d / "SIMULATED", ec))) out.push_back((d / "SIMULATED").u8string());
        if (d == top || d == d.parent_path() || d.u8string().rfind(top.u8string(), 0) != 0) break;
    }
    if (fs::is_directory(run, ec)) {
        fs::recursive_directory_iterator it(run, fs::directory_options::skip_permission_denied, ec), end;
        size_t seen = 0;
        for (; !ec && it != end && seen < 200000; it.increment(ec), ++seen) {
            const fs::path& p = it->path();
            std::string fn = p.filename().u8string();
            if (fn == "SIMULATED") {
                std::string s = p.u8string();
                if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
            } else if ((fn == "summary.json" || fn == "run.json" || fn == "run-meta.json") && it->is_regular_file(ec) &&
                       jsonSaysSimulated(p)) {
                out.push_back(p.u8string());
            }
            if (out.size() >= 50) break;
        }
        if (ec) out.push_back("(cannot list " + run.u8string() + ": treated as simulated)");
    }
    return out;
}

DetectionLogs readDetectionLogs(const std::string& runDir) {
    DetectionLogs r;
    std::error_code ec;
    fs::path run = fs::u8path(runDir);
    if (!fs::is_directory(run, ec)) {
        r.error = "not a folder: " + runDir;
        return r;
    }
    std::vector<std::pair<std::string, fs::path>> found;
    fs::recursive_directory_iterator it(run, fs::directory_options::none, ec), end;
    size_t seen = 0;
    for (; !ec && it != end; it.increment(ec)) {
        if (++seen > 200000) {
            r.error = "too many files below " + runDir;
            return r;
        }
        const fs::path& p = it->path();
        if (p.extension() != ".log" || !it->is_regular_file(ec)) continue;
        found.emplace_back(p.lexically_relative(run).generic_u8string(), p);
    }
    if (ec) {
        r.error = "cannot list " + runDir;
        return r;
    }
    std::sort(found.begin(), found.end());
    std::string hashIn;
    for (auto& [rel, p] : found) {
        auto size = fs::file_size(p, ec);
        if (ec || size > (64u << 20)) {
            r.error = rel + ": unreadable or larger than 64 MiB";
            return r;
        }
        std::ifstream f(p, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (text.find("O2G: step F") == std::string::npos) continue;
        r.files.push_back(rel);
        hashIn += rel + "\n" + std::to_string(text.size()) + "\n" + text;
        r.text += text;
        if (!text.empty() && text.back() != '\n') r.text += '\n';
        if (r.files.size() > 256) {
            r.error = "more than 256 step F logs";
            return r;
        }
    }
    r.sha256 = sha256Hex(hashIn);
    return r;
}

// ----------------------------------------------------------------- SHA-256 (FIPS 180-4)
std::string sha256Hex(std::string_view data) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
    std::string msg(data);
    uint64_t bits = uint64_t(data.size()) * 8;
    msg += char(0x80);
    while (msg.size() % 64 != 56) msg += char(0);
    for (int i = 7; i >= 0; --i) msg += char((bits >> (i * 8)) & 0xFF);
    for (size_t off = 0; off < msg.size(); off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = (uint32_t(uint8_t(msg[off + 4 * i])) << 24) | (uint32_t(uint8_t(msg[off + 4 * i + 1])) << 16) |
                   (uint32_t(uint8_t(msg[off + 4 * i + 2])) << 8) | uint32_t(uint8_t(msg[off + 4 * i + 3]));
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = hh + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + mj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    char out[65];
    for (int i = 0; i < 8; ++i) std::snprintf(out + i * 8, 9, "%08x", h[i]);
    return std::string(out, 64);
}

}  // namespace o2g::core::profile
