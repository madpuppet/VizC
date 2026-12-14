// See IrToC.h. Every LLVM value becomes a C variable, every block a label, and unsigned types are used throughout, with
// casts to signed ones where an instruction is signed. Arrays are wrapped in structs, so they can be assigned.
#include "IrToC.h"
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <vector>

namespace {

struct Tok {
    enum K { Word, Global, Local, Str, CStr, Punct, Meta, End } k = End;
    std::string s;
};

[[noreturn]] void bad(const std::string& what) { throw std::runtime_error("IR to C: " + what); }

std::vector<Tok> lex(const std::string& l) {
    std::vector<Tok> v;
    size_t i = 0;
    auto name = [&](size_t& p) {
        std::string s;
        if (p < l.size() && l[p] == '"') { // a quoted name keeps its opening quote, so @"main" isn't @main
            size_t e = l.find('"', p + 1);
            s = "\"" + l.substr(p + 1, e - p - 1);
            p = e + 1;
        } else
            while (p < l.size() && (std::isalnum((unsigned char)l[p]) || std::strchr("._$-+", l[p]))) s += l[p++];
        return s;
    };
    while (i < l.size()) {
        char c = l[i];
        if (std::isspace((unsigned char)c) || c == '#') { ++i; continue; }
        if (c == '@' || c == '%') {
            ++i;
            std::string n = name(i);
            v.push_back({c == '@' ? Tok::Global : Tok::Local, n});
        } else if (c == '!') {
            ++i;
            v.push_back({Tok::Meta, name(i)});
        } else if (c == '"' || (c == 'c' && i + 1 < l.size() && l[i + 1] == '"')) {
            bool cs = c == 'c';
            if (cs) ++i;
            size_t e = l.find('"', i + 1);
            v.push_back({cs ? Tok::CStr : Tok::Str, l.substr(i + 1, e - i - 1)});
            i = e + 1;
        } else if (std::isalnum((unsigned char)c) || std::strchr("-_.$", c)) {
            v.push_back({Tok::Word, name(i)});
        } else {
            v.push_back({Tok::Punct, std::string(1, c)});
            ++i;
        }
    }
    return v;
}

struct Ty {
    enum K { Void, Int, F32, F64, Ptr, Named, Arr, Lit } k = Void;
    int bits = 0;
    uint64_t n = 0;
    std::string name;             // Named
    std::vector<const Ty*> elems; // Lit: its fields; Arr: one
    std::string c;                // the C type
};

std::string mangle(const std::string& s) {
    std::string o;
    for (char ch : s) {
        if (std::isalnum((unsigned char)ch)) o += ch;
        else if (ch == '_') o += "__";
        else if (ch == '.') o += "_";
        else {
            char b[8];
            std::snprintf(b, sizeof b, "_x%02x", (unsigned char)ch);
            o += b;
        }
    }
    return o;
}

struct Param {
    const Ty* t = nullptr;
    std::string val;
    bool sret = false;
    const Ty* sretTy = nullptr;
};
struct Fn {
    const Ty* ret = nullptr;
    std::vector<Param> params;
    bool isStatic = false;
};

class Gen {
public:
    explicit Gen(const std::string& ir) { split(ir); }
    std::string run();

private:
    // ---- types
    std::map<std::string, std::unique_ptr<Ty>> pool_;
    std::map<std::string, const Ty*> named_; // a named struct's body (a Lit)
    std::set<std::string> defined_;
    std::string types_, protos_, globals_, funcs_;

    const Ty* intern(Ty t) {
        auto& p = pool_[t.c];
        if (!p) p = std::make_unique<Ty>(std::move(t));
        return p.get();
    }
    const Ty* simple(Ty::K k, int bits, const std::string& c) {
        Ty t;
        t.k = k;
        t.bits = bits;
        t.c = c;
        return intern(t);
    }
    const Ty* intTy(int b) { return simple(Ty::Int, b, b == 1 ? "bit" : "u" + std::to_string(b)); }
    const Ty* ptrTy() { return simple(Ty::Ptr, 32, "P"); }
    const Ty* litTy(std::vector<const Ty*> elems) {
        Ty l;
        l.k = Ty::Lit;
        std::string key;
        for (auto* e : elems) key += "_" + e->c;
        for (auto& ch : key) if (ch == ' ') ch = '_';
        l.c = "struct L" + std::to_string(elems.size()) + key;
        l.elems = std::move(elems);
        return intern(l);
    }
    static bool aggregate(const Ty* t) { return t->k == Ty::Named || t->k == Ty::Arr || t->k == Ty::Lit; }

    void define(const Ty* t) { // writes t's definition, after those it contains
        if (!aggregate(t) || !defined_.insert(t->c).second) return;
        if (t->k == Ty::Arr) {
            define(t->elems[0]);
            types_ += t->c + " { " + t->elems[0]->c + " a[" + std::to_string(t->n) + "]; };\n";
            return;
        }
        std::string s = t->c + " {";
        auto& fs = fields(t);
        for (size_t i = 0; i < fs.size(); ++i) {
            define(fs[i]);
            s += " " + fs[i]->c + " f" + std::to_string(i) + ";";
        }
        types_ += s + " };\n";
    }
    const std::vector<const Ty*>& fields(const Ty* t) {
        if (t->k != Ty::Named) return t->elems;
        auto it = named_.find(t->name);
        if (it == named_.end()) bad("no type %" + t->name);
        return it->second->elems;
    }

    // ---- the token cursor, over one logical line
    std::vector<std::vector<Tok>> lines_;
    const std::vector<Tok>* line_ = nullptr;
    size_t p_ = 0;
    const Tok& peek(size_t n = 0) {
        static const Tok end;
        return p_ + n < line_->size() ? (*line_)[p_ + n] : end;
    }
    bool is(const char* s) { return (peek().k == Tok::Word || peek().k == Tok::Punct) && peek().s == s; }
    bool accept(const char* s) {
        if (!is(s)) return false;
        ++p_;
        return true;
    }
    void expect(const char* s) {
        if (!accept(s)) bad(std::string("expected ") + s + ", got '" + peek().s + "'");
    }
    std::string take() {
        std::string s = peek().s;
        ++p_;
        return s;
    }
    void at(size_t line) {
        line_ = &lines_[line];
        p_ = 0;
    }

    void split(const std::string& ir) { // into lines, joining those with a bracket open (but not functions' bodies)
        std::string joined;
        int depth = 0;
        for (size_t i = 0; i < ir.size();) {
            size_t e = ir.find('\n', i);
            if (e == std::string::npos) e = ir.size();
            const std::string l = ir.substr(i, e - i);
            i = e + 1;
            const bool def = joined.empty() && l.rfind("define ", 0) == 0;
            bool quoted = false;
            for (char c : l) {
                if (c == '"') quoted = !quoted;
                if (!quoted) {
                    if (c == ';') break;
                    if (c == '(' || c == '[' || (c == '{' && !def)) ++depth;
                    if ((c == ')' || c == ']' || (c == '}' && !def)) && depth > 0) --depth;
                }
                joined += c;
            }
            joined += ' ';
            if (depth > 0) continue;
            const size_t start = joined.find_first_not_of(" \t\r");
            if (start != std::string::npos && joined[start] != '#') { // #dbg_declare(...)
                auto t = lex(joined);
                if (!t.empty()) lines_.push_back(std::move(t));
            }
            joined.clear();
        }
    }

    const Ty* type() {
        const Tok t = peek();
        if (t.k == Tok::Local) {
            ++p_;
            Ty n;
            n.k = Ty::Named;
            n.name = t.s;
            n.c = "struct S_" + mangle(t.s);
            return intern(n);
        }
        if (accept("[")) {
            Ty a;
            a.k = Ty::Arr;
            a.n = std::stoull(take());
            expect("x");
            a.elems.push_back(type());
            expect("]");
            std::string e = a.elems[0]->c;
            for (auto& ch : e) if (ch == ' ') ch = '_';
            a.c = "struct A" + std::to_string(a.n) + "_" + e;
            return intern(a);
        }
        if (accept("{")) {
            std::vector<const Ty*> elems;
            while (!accept("}")) {
                elems.push_back(type());
                accept(",");
            }
            return litTy(elems);
        }
        if (t.k == Tok::Word) {
            ++p_;
            if (t.s == "void") return simple(Ty::Void, 0, "void");
            if (t.s == "ptr") return ptrTy();
            if (t.s == "float") return simple(Ty::F32, 32, "float");
            if (t.s == "double") return simple(Ty::F64, 64, "double");
            if (t.s[0] == 'i' && t.s.size() > 1 && std::isdigit((unsigned char)t.s[1])) return intTy(std::stoi(t.s.substr(1)));
        }
        bad("unknown type '" + t.s + "'");
    }

    // ---- values
    std::map<std::string, Fn> fns_;
    static std::string local(const std::string& n) { return "v_" + mangle(n); }
    static std::string global(const std::string& n) { return "g_" + mangle(n); }
    static std::string asmName(const std::string& n) { return " __asm__(\"" + (n == "main" ? "vizc_main" : n[0] == '"' ? n.substr(1) : n) + "\")"; }
    static std::string number(int64_t v, int bits) {
        char b[40];
        const uint64_t u = bits >= 64 ? (uint64_t)v : (uint64_t)v & ((1ull << bits) - 1);
        std::snprintf(b, sizeof b, bits > 32 ? "%lluull" : "%lluu", (unsigned long long)u);
        return bits < 32 && bits > 1 ? "(u" + std::to_string(bits) + ")" + b : b;
    }
    static std::string floating(const Ty* t, const std::string& s) {
        double d;
        if (s.rfind("0x", 0) == 0) {
            const uint64_t u = std::stoull(s.substr(2), nullptr, 16);
            std::memcpy(&d, &u, 8);
        } else d = std::stod(s);
        if (d != d) return "__builtin_nan(\"\")";
        if (d > 1.7976931348623157e308) return "__builtin_inf()";
        if (d < -1.7976931348623157e308) return "(-__builtin_inf())";
        char b[64];
        std::snprintf(b, sizeof b, "%a%s", d, t->k == Ty::F32 ? "f" : "");
        return b;
    }

    // After getelementptr: T, ptr base, iN i, ... (in brackets if it's a constant). Addresses are 32 bits, so only the
    // low half of an i64 index matters.
    std::string gep(bool constant) {
        while (is("inbounds") || is("nuw") || is("nusw")) ++p_;
        if (constant) expect("(");
        const Ty* t = type();
        define(t);
        expect(",");
        const std::string base = value(type());
        std::string e = "((" + t->c + "*)" + base + ")";
        bool first = true;
        while (is(",") && peek(1).k != Tok::Meta) {
            ++p_;
            const Ty* it = type();
            if (first) e += "[(s32)" + value(it) + "]";
            else if (t->k == Ty::Arr) {
                e += ".a[(s32)" + value(it) + "]";
                t = t->elems[0];
            } else { // a field's number
                const std::string n = take();
                e += ".f" + n;
                t = fields(t).at(std::stoul(n));
            }
            first = false;
        }
        if (constant) expect(")");
        return "(P)&" + e;
    }

    std::string value(const Ty* t, bool init = false) { // init: inside a global's initialiser
        const Tok k = peek();
        ++p_;
        if (k.k == Tok::Local) return local(k.s);
        if (k.k == Tok::Global) return (fns_.count(k.s) ? "((P)" : "((P)&") + global(k.s) + ")";
        if (k.k == Tok::CStr) {
            std::string o = "{ \"";
            for (size_t i = 0; i < k.s.size(); ++i) {
                unsigned char c = (unsigned char)k.s[i];
                if (c == '\\') {
                    c = (unsigned char)std::stoi(k.s.substr(i + 1, 2), nullptr, 16);
                    i += 2;
                }
                if (c >= 32 && c < 127 && c != '"' && c != '\\' && c != '?') o += (char)c;
                else {
                    char b[8];
                    std::snprintf(b, sizeof b, "\\%03o", c);
                    o += b;
                }
            }
            return o + "\" }";
        }
        auto wrap = [&](const std::string& s) {
            define(t);
            return init ? s : "((" + t->c + ")" + s + ")";
        };
        if (k.s == "zeroinitializer" || k.s == "undef" || k.s == "poison") return aggregate(t) ? wrap("{ }") : "0";
        if (k.s == "null" || k.s == "false") return "0";
        if (k.s == "true") return "1";
        if (k.s == "getelementptr") return "(" + gep(true) + ")";
        if (k.s == "inttoptr" || k.s == "ptrtoint") {
            expect("(");
            const std::string v = value(type());
            expect("to");
            const Ty* to = type();
            expect(")");
            return "((" + to->c + ")(u32)" + v + ")";
        }
        if (k.s == "[" || k.s == "{") {
            const char* close = k.s == "[" ? "]" : "}";
            std::string s = k.s == "[" ? "{ {" : "{";
            while (!accept(close)) {
                const Ty* e = type();
                s += " " + value(e, true) + ",";
                accept(",");
            }
            return wrap(s + (k.s == "[" ? " } }" : " }"));
        }
        if (t->k == Ty::F32 || t->k == Ty::F64) return floating(t, k.s);
        if (t->k == Ty::Int) return number(k.s[0] == '-' ? std::stoll(k.s) : (int64_t)std::stoull(k.s), t->bits);
        bad("unknown value '" + k.s + "'");
    }

    // ---- functions
    void attributes(Param* p = nullptr) {
        static const std::set<std::string> words = {"noundef", "zeroext", "signext", "noalias", "writable", "dead_on_unwind",
            "nonnull", "readonly", "nocapture", "dso_local", "internal", "linkonce_odr", "dllimport", "private", "align", "sret"};
        while (peek().k == Tok::Word && words.count(peek().s)) {
            const std::string w = take();
            if (w == "align") ++p_;
            if (w == "sret") {
                expect("(");
                const Ty* t = type();
                expect(")");
                if (p) {
                    p->sret = true;
                    p->sretTy = t;
                }
            }
        }
    }
    std::vector<Param> params(bool values) { // (T attributes x, ...)
        std::vector<Param> v;
        expect("(");
        while (!accept(")")) {
            Param p;
            p.t = type();
            attributes(&p);
            if (!is(",") && !is(")")) p.val = values ? value(p.t) : local(take());
            v.push_back(p);
            accept(",");
        }
        return v;
    }
    Fn header(std::string& name) { // after declare or define
        Fn f;
        f.isStatic = is("internal") || is("linkonce_odr"); // one file so far, so nothing else shares it
        attributes();
        f.ret = type();
        name = take();
        f.params = params(false);
        return f;
    }
    // A struct built at an address the caller passes is a C function that returns the struct.
    static const Ty* cReturn(const Ty* ret, const std::vector<Param>& ps) { return !ps.empty() && ps[0].sret ? ps[0].sretTy : ret; }
    std::string signature(const Fn& f, const std::string& name, bool names) {
        const Ty* r = cReturn(f.ret, f.params);
        define(r);
        std::string s;
        for (auto& p : f.params)
            if (!p.sret) s += (s.empty() ? "" : ", ") + p.t->c + (names ? " " + p.val : "");
        return (f.isStatic ? "static " : "") + r->c + " " + name + "(" + (s.empty() ? "void" : s) + ")";
    }

    struct Phi {
        std::string var;
        const Ty* t;
        std::map<std::string, std::string> from;
    };
    std::vector<std::pair<std::string, std::string>> decls_; // the function's variables: type, name
    std::map<std::string, std::vector<Phi>> phis_;           // by block
    std::string block_, code_;
    bool sret_ = false;

    void stmt(const std::string& s) { code_ += "    " + s + "\n"; }
    std::string def(const std::string& name, const Ty* t) {
        define(t);
        decls_.push_back({t->c, local(name)});
        return local(name) + " = ";
    }
    std::string jump(const std::string& label) { // the target's phis take their values for this block first
        std::string s = "{ ";
        if (auto it = phis_.find(label); it != phis_.end())
            for (auto& p : it->second) s += p.var + "_p = " + p.from.at(block_) + "; ";
        return s + "goto L_" + mangle(label) + "; }";
    }
    static std::string asSigned(const Ty* t, const std::string& v) {
        return t->bits == 1 ? "(-(s32)" + v + ")" : "(s" + std::to_string(t->bits) + ")" + v;
    }
    void call(const std::string& res);
    void instruction();
    void function(size_t& i);
    std::map<std::string, std::string> meta_; // a !n's text, for line numbers
    std::string lineOf(const std::vector<Tok>& l);
};

void Gen::call(const std::string& res) {
    attributes();
    const Ty* ret = type();
    const Tok callee = peek();
    ++p_;
    if (callee.k == Tok::Global && callee.s.rfind("llvm.dbg.", 0) == 0) return;
    const std::vector<Param> a = params(true);
    if (callee.k == Tok::Global && callee.s.rfind("llvm.", 0) == 0) {
        if (callee.s.rfind("llvm.mem", 0) == 0)
            stmt("__builtin_" + callee.s.substr(5, callee.s.find('.', 5) - 5) + "(" + a[0].val + ", " + a[1].val + ", (u32)" + a[2].val + ");");
        else if (callee.s == "llvm.debugtrap") stmt("__asm__ volatile(\"illegal\");");
        else bad("no " + callee.s);
        return;
    }
    const Ty* r = cReturn(ret, a);
    define(r);
    std::string types, vals;
    for (auto& p : a) {
        if (p.sret) continue;
        types += (types.empty() ? "" : ", ") + p.t->c;
        vals += (vals.empty() ? "" : ", ") + p.val;
    }
    const std::string f = callee.k == Tok::Global ? global(callee.s)
                                                  : "((" + r->c + "(*)(" + (types.empty() ? "void" : types) + "))" + local(callee.s) + ")";
    const std::string s = f + "(" + vals + ");";
    if (!a.empty() && a[0].sret) stmt("*(" + r->c + "*)" + a[0].val + " = " + s);
    else if (!res.empty()) stmt(def(res, ret) + s);
    else stmt(s);
}

// What another thread mustn't come between: on one CPU, it's enough that no other task runs. Anything that fits a register
// is read or written by one instruction.
static std::string atomically(const std::string& s, bool several) {
    const std::string order = "__asm__ volatile(\"\" : : : \"memory\");"; // GCC keeps what's before it before it
    return several ? "vizc_forbid(); " + s + " vizc_permit();" : order + " " + s + " " + order;
}

void Gen::instruction() {
    static const std::map<std::string, std::string> binary = {
        {"add", "+"}, {"sub", "-"}, {"mul", "*"}, {"and", "&"}, {"or", "|"}, {"xor", "^"}, {"shl", "<<"}, {"lshr", ">>"},
        {"udiv", "/"}, {"urem", "%"}, {"fadd", "+"}, {"fsub", "-"}, {"fmul", "*"}, {"fdiv", "/"}, {"sdiv", "/"}, {"srem", "%"}, {"ashr", ">>"}};
    static const std::map<std::string, std::string> compare = {
        {"eq", "=="}, {"ne", "!="}, {"lt", "<"}, {"le", "<="}, {"gt", ">"}, {"ge", ">="}};
    std::string res;
    if (peek().k == Tok::Local) {
        res = take();
        expect("=");
    }
    auto two = [&](const Ty* t) {
        std::string x = value(t);
        expect(",");
        return std::make_pair(x, value(t));
    };
    const std::string op = take();
    if (auto sign = binary.find(op); sign != binary.end()) {
        while (is("nsw") || is("nuw") || is("exact")) ++p_;
        const Ty* t = type();
        auto [x, y] = two(t);
        std::string e;
        if (op == "sdiv" || op == "srem" || op == "ashr") e = "(" + t->c + ")(" + asSigned(t, x) + " " + sign->second + " " + asSigned(t, y) + ")";
        else if (t->k == Ty::Int && t->bits < 32) e = "(" + t->c + ")((u32)" + x + " " + sign->second + " " + y + ")" + (t->bits == 1 ? " & 1" : "");
        else e = x + " " + sign->second + " " + y;
        stmt(def(res, t) + e + ";");
    } else if (op == "fneg") {
        const Ty* t = type();
        const std::string x = value(t);
        stmt(def(res, t) + "-" + x + ";");
    } else if (op == "icmp") {
        const std::string c = take();
        const Ty* t = type();
        auto [x, y] = two(t);
        if (c[0] == 's') x = asSigned(t, x), y = asSigned(t, y);
        stmt(def(res, intTy(1)) + x + " " + compare.at(c.size() == 3 ? c.substr(1) : c) + " " + y + ";");
    } else if (op == "fcmp") {
        const std::string c = take();
        auto [x, y] = two(type());
        std::string e;
        if (c == "ord") e = "(" + x + " == " + x + " && " + y + " == " + y + ")";
        else if (c == "uno") e = "(" + x + " != " + x + " || " + y + " != " + y + ")";
        else if (c == "one") e = "(" + x + " < " + y + " || " + x + " > " + y + ")";
        else if (c[0] == 'o' || c == "une") e = x + " " + compare.at(c.substr(1)) + " " + y;
        else if (c == "ult") e = "!(" + x + " >= " + y + ")";
        else if (c == "ule") e = "!(" + x + " > " + y + ")";
        else if (c == "ugt") e = "!(" + x + " <= " + y + ")";
        else if (c == "uge") e = "!(" + x + " < " + y + ")";
        else bad("no fcmp " + c);
        stmt(def(res, intTy(1)) + e + ";");
    } else if (op == "alloca") {
        const Ty* t = type();
        define(t);
        decls_.push_back({t->c, local(res) + "_m"});
        stmt(def(res, ptrTy()) + "(P)&" + local(res) + "_m;");
    } else if (op == "load" || op == "store") {
        std::string qualifier;
        bool atomic = false;
        while (is("volatile") || is("atomic")) {
            atomic |= take() == "atomic";
            qualifier = "volatile ";
        }
        const Ty* t = type();
        define(t);
        std::string v = op == "store" ? value(t) : "";
        expect(",");
        const std::string m = "*(" + qualifier + t->c + "*)" + value(type());
        const std::string s = op == "store" ? m + " = " + v + ";" : def(res, t) + m + ";";
        stmt(atomic ? atomically(s, t->bits > 32) : s);
    } else if (op == "getelementptr") {
        const std::string e = gep(false);
        stmt(def(res, ptrTy()) + e + ";");
    } else if (op == "br") {
        if (accept("label")) {
            stmt(jump(take()));
            return;
        }
        const std::string c = value(type());
        expect(",");
        expect("label");
        const std::string a = take();
        expect(",");
        expect("label");
        stmt("if (" + c + ") " + jump(a) + " else " + jump(take()));
    } else if (op == "switch") {
        const std::string v = value(type());
        expect(",");
        expect("label");
        const std::string other = take();
        std::string s = "switch (" + v + ") {";
        expect("[");
        while (!accept("]")) {
            const std::string k = value(type());
            expect(",");
            expect("label");
            s += " case " + k + ": " + jump(take());
        }
        stmt(s + " default: " + jump(other) + " }");
    } else if (op == "ret") {
        const Ty* t = type();
        stmt(t->k != Ty::Void ? "return " + value(t) + ";" : sret_ ? "return retval;" : "return;");
    } else if (op == "call") call(res);
    else if (op == "tail") {
        expect("call");
        call(res);
    } else if (op == "unreachable") stmt("__builtin_unreachable();");
    else if (op == "phi") {
        const Ty* t = type();
        stmt(def(res, t) + local(res) + "_p;");
        decls_.push_back({t->c, local(res) + "_p"});
    } else if (op == "select") {
        const std::string c = value(type());
        expect(",");
        const Ty* t = type();
        const std::string a = value(t);
        expect(",");
        const std::string b = value(type());
        stmt(def(res, t) + c + " ? " + a + " : " + b + ";");
    } else if (op == "extractvalue") {
        const Ty* t = type();
        std::string v = value(t);
        while (is(",") && peek(1).k == Tok::Word) {
            ++p_;
            const std::string n = take();
            v += t->k == Ty::Arr ? ".a[" + n + "]" : ".f" + n;
            t = t->k == Ty::Arr ? t->elems[0] : fields(t).at(std::stoul(n));
        }
        stmt(def(res, t) + v + ";");
    } else if (op == "insertvalue") {
        const Ty* t = type();
        const std::string v = value(t);
        expect(",");
        const std::string e = value(type());
        expect(",");
        const std::string n = take();
        stmt(def(res, t) + v + "; " + local(res) + (t->k == Ty::Arr ? ".a[" + n + "]" : ".f" + n) + " = " + e + ";");
    } else if (op == "atomicrmw") {
        static const std::map<std::string, std::string> ops = {{"add", "+"}, {"sub", "-"}, {"and", "&"}, {"or", "|"}, {"xor", "^"}};
        const std::string how = take(), p = value(type());
        expect(",");
        const Ty* t = type();
        const std::string v = value(t), m = "*(" + t->c + "*)" + p;
        stmt(atomically(def(res, t) + m + "; " + m + " = " + (how == "xchg" ? v : local(res) + " " + ops.at(how) + " " + v) + ";", true));
    } else if (op == "cmpxchg") {
        const std::string p = value(type());
        expect(",");
        const Ty* t = type();
        const std::string want = value(t);
        expect(",");
        const std::string v = value(type()), d = local(res), m = "*(" + t->c + "*)" + p;
        def(res, litTy({t, intTy(1)}));
        stmt(atomically(d + ".f0 = " + m + "; " + d + ".f1 = " + d + ".f0 == " + want + "; if (" + d + ".f1) " + m + " = " + v + ";", true));
    } else { // conversions
        const Ty* f = type();
        std::string v = value(f);
        expect("to");
        const Ty* t = type();
        const std::string c = "(" + t->c + ")";
        if (op == "sext" || op == "sitofp") v = c + asSigned(f, v);
        else if (op == "trunc" && t->bits == 1) v += " & 1";
        else if (op == "zext" || op == "trunc" || op == "fpext" || op == "fptrunc" || op == "uitofp") v = c + v;
        else if (op == "fptosi") v = c + (t->bits == 64 ? "(s64)" : "(s32)") + v;
        else if (op == "fptoui") v = c + (t->bits == 64 ? "(u64)" : "(u32)") + v;
        else if (op == "ptrtoint" || op == "inttoptr") v = c + "(u32)" + v;
        else if (op == "bitcast") v = "((union { " + f->c + " f; " + t->c + " t; }){ " + v + " }).t";
        else bad("no instruction " + op);
        stmt(def(res, t) + v + ";");
    }
}

// The #line for an instruction's !dbg, or "".
std::string Gen::lineOf(const std::vector<Tok>& l) {
    auto field = [&](const std::string& n, const std::string& key) -> std::string {
        const std::string& t = meta_[n];
        size_t p = t.find(" " + key + ": ");
        if (p == std::string::npos) p = t.find("(" + key + ": ");
        if (p == std::string::npos) return "";
        p += key.size() + 3;
        return t.substr(p, t.find_first_of(",)", p) - p);
    };
    for (size_t i = 0; i + 1 < l.size(); ++i) {
        if (l[i].k != Tok::Meta || l[i].s != "dbg") continue;
        const std::string n = l[i + 1].s, line = field(n, "line");
        std::string scope = field(n, "scope"), file;
        for (int d = 0; d < 50 && !scope.empty() && file.empty(); ++d) {
            file = field(scope.substr(1), "file");
            if (file.empty()) scope = field(scope.substr(1), "scope");
        }
        if (file.empty() || line.empty() || line == "0") return "";
        return "#line " + line + " " + field(file.substr(1), "filename") + "\n";
    }
    return "";
}

void Gen::function(size_t& i) { // lines_[i] is the define
    at(i);
    ++p_;
    std::string name;
    const Fn f = header(name);
    sret_ = !f.params.empty() && f.params[0].sret;
    decls_.clear();
    phis_.clear();
    code_.clear();
    size_t end = i + 1;
    auto label = [](const std::vector<Tok>& l) { return l.size() == 2 && l[1].k == Tok::Punct && l[1].s == ":"; };
    for (; !(lines_[end].size() == 1 && lines_[end][0].s == "}"); ++end) { // the phis first, as the jumps to them fill them in
        auto& l = lines_[end];
        if (label(l)) block_ = l[0].s;
        else if (l.size() > 3 && l[2].k == Tok::Word && l[2].s == "phi") {
            at(end);
            p_ = 3;
            Phi p{local(l[0].s), type(), {}};
            do {
                expect("[");
                const std::string v = value(p.t);
                expect(",");
                p.from[take()] = v;
                expect("]");
            } while (is(",") && peek(1).k == Tok::Punct && accept(","));
            phis_[block_].push_back(p);
        }
    }
    std::string last;
    for (size_t k = i + 1; k < end; ++k) {
        auto& l = lines_[k];
        if (label(l)) {
            block_ = l[0].s;
            code_ += "L_" + mangle(block_) + ":;\n";
            continue;
        }
        const std::string line = meta_.empty() ? "" : lineOf(l);
        if (!line.empty() && line != last) code_ += last = line;
        at(k);
        instruction();
    }
    funcs_ += signature(f, global(name), true) + " {\n";
    if (sret_) funcs_ += "    " + f.params[0].sretTy->c + " retval; P " + f.params[0].val + " = (P)&retval;\n";
    for (auto& [t, n] : decls_) funcs_ += "    " + t + " " + n + ";\n";
    funcs_ += code_ + "}\n\n";
    i = end;
}

std::string Gen::run() {
    for (size_t i = 0; i < lines_.size(); ++i) { // names first
        auto& l = lines_[i];
        at(i);
        if (l[0].k == Tok::Local && l.size() > 3 && l[2].s == "type") {
            p_ = 3;
            named_[l[0].s] = type();
        } else if (l[0].k == Tok::Word && (l[0].s == "declare" || l[0].s == "define")) {
            ++p_;
            if (l[2].k == Tok::Global && l[2].s.rfind("llvm.", 0) == 0) continue;
            std::string n;
            Fn f = header(n);
            if (l[0].s == "define" || !fns_.count(n)) fns_[n] = f;
        } else if (l[0].k == Tok::Meta && l.size() > 2) {
            std::string t;
            for (size_t k = 2; k < l.size(); ++k) {
                if (l[k].k == Tok::Punct && (l[k].s == ":" || l[k].s == ",")) t += l[k].s + " ";
                else t += l[k].k == Tok::Meta ? "!" + l[k].s : l[k].k == Tok::Str ? "\"" + l[k].s + "\"" : l[k].s;
            }
            meta_[l[0].s] = t;
        }
    }
    for (auto& [n, f] : fns_) protos_ += signature(f, global(n), false) + (f.isStatic ? "" : asmName(n)) + ";\n";
    std::string values;
    for (size_t i = 0; i < lines_.size(); ++i) {
        auto& l = lines_[i];
        if (l[0].k == Tok::Global) {
            at(i);
            const std::string n = take();
            expect("=");
            bool isStatic = false, external = false;
            for (; !is("global") && !is("constant"); ++p_) {
                isStatic |= is("private") || is("internal") || is("linkonce_odr");
                external |= is("external");
            }
            const bool constant = take() == "constant";
            const Ty* t = type();
            define(t);
            const std::string d = (constant ? "const " : "") + t->c + " " + global(n);
            globals_ += (isStatic ? "static " + d : "extern " + d + asmName(n)) + ";\n";
            if (!external) values += (isStatic ? "static " : "") + d + " = " + value(t, true) + ";\n";
        } else if (l[0].k == Tok::Word && l[0].s == "define") function(i);
    }
    return "/* Generated by vizcomp */\n"
           "typedef unsigned char u8; typedef signed char s8; typedef unsigned short u16; typedef short s16;\n"
           "typedef unsigned int u32; typedef int s32; typedef unsigned long long u64; typedef long long s64;\n"
           "typedef u8 bit; typedef u8* P;\n"
           "void vizc_forbid(void); void vizc_permit(void);\n" +
           types_ + "\n" + protos_ + "\n" + globals_ + "\n" + values + "\n" + funcs_;
}

} // namespace

std::string irToC(const std::string& ir) { return Gen(ir).run(); }
