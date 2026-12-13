#include "Project.h"
#include "Dependencies.h"
#include "Diagnostics.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace viz {
namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string extensionOf(const std::string& path) { return lower(fs::path(path).extension().string()); }
bool hasFolder(const std::string& path) { return path.find_first_of("/\\") != std::string::npos; }
bool hasWildcard(const std::string& path) { return path.find_first_of("*?") != std::string::npos; }

// ---------------------------------------------------------------- the file's contents

struct Item { // one value, before its $(names) are replaced
    std::string text;
    SourceLoc loc;
};
using Items = std::vector<Item>;

struct Variable {
    Items items;
    bool onlyIfUnset = false; // NAME ?= value; an environment variable with this name wins
};

struct Target {
    std::string name;
    SourceLoc loc;
    Items bases; // target name : base, base
    std::map<std::string, Items> fields;
};

// The fields a target can have. A list adds to what the target's bases have; anything else replaces theirs.
struct FieldInfo {
    const char* name;
    bool list;
};
const FieldInfo kFields[] = {{"sources", true}, {"output", false}, {"depends", true}, {"libs", true},    {"imports", true},
                             {"flags", true},   {"copy", true},    {"args", true},    {"run_in", false}, {"command", false},
                             {"inputs", true}};

struct Project {
    fs::path folder; // the .vzp file's: what its paths are relative to
    std::map<std::string, Variable> variables;
    std::vector<Target> targets; // in the file's order
    Items defaultTarget;

    const Target* find(const std::string& name) const {
        for (auto& t : targets)
            if (t.name == name) return &t;
        return nullptr;
    }
};

// Reads the file:
//   NAME = value, value;      NAME ?= value;      default = target;
//   target name : base, base { field = value, value; ... };
// A value is a word, or text in "quotes" (with no escapes, so Windows paths are written as they are). Values are
// separated by commas or just spaces.
class Reader {
public:
    Reader(const std::string& text, Diagnostics& diag) : text_(text), diag_(diag) {}

    void read(Project& project) {
        if (text_.rfind("\xEF\xBB\xBF", 0) == 0) at_ = 3;
        for (skip(); !failed_ && at_ < text_.size(); skip()) {
            SourceLoc loc = here();
            std::string name = identifier();
            if (name.empty()) return fail(loc, "expected 'target', 'default' or a variable's name");
            skip();
            if (name == "target" && peek() != '=' && peek() != '?') {
                readTarget(project, loc);
                continue;
            }
            Variable v;
            v.onlyIfUnset = accept('?');
            if (!accept('=')) return fail(here(), "expected '=' after '" + name + "'");
            v.items = values();
            if (failed_) return;
            if (name == "default") {
                if (v.onlyIfUnset || v.items.size() != 1) return fail(loc, "'default' takes the name of one target");
                if (!project.defaultTarget.empty()) return fail(loc, "'default' is set twice");
                project.defaultTarget = v.items;
            } else if (!project.variables.emplace(name, std::move(v)).second)
                return fail(loc, "'" + name + "' is set twice");
        }
    }

private:
    void readTarget(Project& project, SourceLoc loc) {
        Target t;
        t.loc = loc;
        SourceLoc nameLoc = here();
        t.name = identifier();
        if (t.name.empty()) return fail(nameLoc, "expected the target's name");
        if (project.find(t.name)) return fail(nameLoc, "there are two targets called '" + t.name + "'");
        skip();
        if (accept(':')) {
            do {
                skip();
                SourceLoc baseLoc = here();
                std::string base = identifier();
                if (base.empty()) return fail(baseLoc, "expected the name of a target after ':'");
                t.bases.push_back({base, baseLoc});
                skip();
            } while (accept(','));
        }
        if (!accept('{')) return fail(here(), "expected '{' after 'target " + t.name + "'");
        for (skip(); !accept('}'); skip()) {
            if (failed_) return;
            SourceLoc fieldLoc = here();
            if (at_ >= text_.size()) return fail(fieldLoc, "target '" + t.name + "' has no closing '}'");
            std::string field = identifier();
            if (field.empty()) return fail(fieldLoc, "expected a field of target '" + t.name + "'");
            const FieldInfo* info = nullptr;
            std::string known;
            for (auto& f : kFields) {
                known += (known.empty() ? "" : ", ") + std::string(f.name);
                if (field == f.name) info = &f;
            }
            if (!info) return fail(fieldLoc, "a target has no field '" + field + "' (it can have " + known + ")");
            skip();
            if (!accept('=')) return fail(here(), "expected '=' after '" + field + "'");
            Items items = values();
            if (failed_) return;
            if (!info->list && field != "command" && items.size() != 1) return fail(fieldLoc, "'" + field + "' takes one value");
            if (!t.fields.emplace(field, std::move(items)).second) return fail(fieldLoc, "'" + field + "' is set twice");
        }
        skip();
        accept(';');
        project.targets.push_back(std::move(t));
    }

    // The values after '=', up to and including the ';'.
    Items values() {
        Items items;
        while (!failed_) {
            SourceLoc end = here();
            skip();
            if (accept(';')) break;
            if (accept(',')) continue;
            SourceLoc loc = here();
            if (at_ >= text_.size() || peek() == '{' || peek() == '}') {
                fail(end, "expected ';'");
                break;
            }
            std::string word;
            bool quoted = false;
            while (at_ < text_.size()) {
                char c = peek();
                if (c == '"') {
                    quoted = true;
                    size_t close = text_.find_first_of("\"\n", at_ + 1);
                    if (close == std::string::npos || text_[close] == '\n') {
                        fail(here(), "this text has no closing '\"'");
                        return items;
                    }
                    word += text_.substr(at_ + 1, close - at_ - 1);
                    while (at_ <= close) advance();
                    continue;
                }
                if (std::isspace(static_cast<unsigned char>(c)) || c == ',' || c == ';' || c == '{' || c == '}') break;
                word += c;
                advance();
            }
            if (!quoted && (word == "=" || word == "?=")) { // from the next line: NAME = value NAME = value;
                fail(loc, "unexpected '=': is there a ';' missing before this?");
                break;
            }
            items.push_back({word, loc});
        }
        return items;
    }

    std::string identifier() {
        std::string s;
        while (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_' || peek() == '-' || peek() == '.') {
            s += peek();
            advance();
        }
        return s;
    }
    void skip() { // spaces and comments
        while (at_ < text_.size()) {
            if (std::isspace(static_cast<unsigned char>(peek()))) advance();
            else if (text_.compare(at_, 2, "//") == 0) {
                while (at_ < text_.size() && peek() != '\n') advance();
            } else if (text_.compare(at_, 2, "/*") == 0) {
                SourceLoc start = here();
                size_t end = text_.find("*/", at_ + 2);
                if (end == std::string::npos) fail(start, "this comment has no closing '*/'");
                size_t stop = end == std::string::npos ? text_.size() : end + 2;
                while (at_ < stop) advance();
            } else break;
        }
    }
    char peek() const { return at_ < text_.size() ? text_[at_] : '\0'; }
    bool accept(char c) {
        if (at_ >= text_.size() || text_[at_] != c) return false;
        advance();
        return true;
    }
    void advance() {
        if (text_[at_++] == '\n') {
            ++line_;
            col_ = 1;
        } else ++col_;
    }
    SourceLoc here() const {
        SourceLoc loc;
        loc.line = line_;
        loc.col = col_;
        return loc;
    }
    void fail(SourceLoc loc, const std::string& message) {
        if (!failed_) diag_.error(loc, message);
        failed_ = true;
    }

    const std::string& text_;
    Diagnostics& diag_;
    size_t at_ = 0;
    int line_ = 1, col_ = 1;
    bool failed_ = false;
};

// Whether a file or folder name matches a pattern with * and ?.
bool matches(const std::string& name, const std::string& pattern, size_t n = 0, size_t p = 0) {
    for (; p < pattern.size(); ++p, ++n) {
        if (pattern[p] == '*') {
            for (size_t i = n; i <= name.size(); ++i)
                if (matches(name, pattern, i, p + 1)) return true;
            return false;
        }
        if (n >= name.size() || (pattern[p] != '?' && pattern[p] != name[n])) return false;
    }
    return n == name.size();
}

// The files that a full path with * or ? in its names stands for, in order.
std::vector<fs::path> glob(const fs::path& pattern) {
    std::error_code ec;
    std::vector<fs::path> found{pattern.root_path()};
    for (auto& part : pattern.relative_path()) {
        std::vector<fs::path> next;
        for (auto& dir : found) {
            if (!hasWildcard(part.string())) {
                if (fs::exists(dir / part, ec)) next.push_back(dir / part);
                continue;
            }
            std::vector<fs::path> inDir;
            for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                std::string entry = it->path().filename().string(), want = part.string();
#if defined(_WIN32)
                entry = lower(entry);
                want = lower(want);
#endif
                if (matches(entry, want)) inDir.push_back(it->path());
            }
            std::sort(inDir.begin(), inDir.end());
            next.insert(next.end(), inDir.begin(), inDir.end());
        }
        found = std::move(next);
    }
    std::erase_if(found, [&](const fs::path& p) { return !fs::is_regular_file(p, ec); });
    return found;
}

// ---------------------------------------------------------------- building

struct Failure {}; // thrown once an error has been printed

class Builder {
public:
    Builder(const Project& project, Diagnostics& diag, const ProjectHost& host) : project_(project), diag_(diag), host_(host) {}

    bool force = false;
    std::vector<std::string> options;     // from the command line, for the targets named there
    std::vector<std::string> programArgs; // after --, in place of the target's args
    bool hasProgramArgs = false;

    // The target to build when the command line names none: the file's default, or its first with something to build.
    const Target* defaultTarget() {
        if (!project_.defaultTarget.empty()) return &target(project_.defaultTarget[0]);
        for (auto& t : project_.targets)
            if (buildable(t)) return &t;
        return nullptr;
    }

    // Builds a target, after the ones it depends on. Returns 0, or the exit code of what failed (or of the program,
    // with --run). named: it's one the command line asked for, not just something another target depends on.
    int build(const Target& t, bool named) {
        if (!named && built_.count(t.name)) return 0;
        if (std::find(building_.begin(), building_.end(), t.name) != building_.end()) {
            std::string ring;
            for (auto& name : building_) ring += name + " -> ";
            fail(t.loc, "targets depend on each other: " + ring + t.name);
        }
        if (!buildable(t)) fail(t.loc, "target '" + t.name + "' has nothing to build: it has no sources, command or depends");
        building_.push_back(t.name);
        for (auto& d : items(t, "depends"))
            if (int code = build(target(d), false)) return code;
        building_.pop_back();
        built_.insert(t.name);
        if (!items(t, "command").empty()) return runCommands(t);
        if (!items(t, "sources").empty()) return compile(t, named);
        return 0; // it only groups the targets it depends on
    }

    // --targets: what can be built, with each target's flags.
    void list() {
        const Target* standard = defaultTarget();
        for (auto& t : project_.targets) {
            if (!buildable(t)) continue; // only a base for others
            std::string line = t.name;
            line.resize(std::max<size_t>(line.size() + 2, 24), ' ');
            for (auto& f : items(t, "flags")) line += f.text + " ";
            if (&t == standard) line += "(default)";
            line.erase(line.find_last_not_of(' ') + 1);
            std::printf("%s\n", line.c_str());
        }
    }

private:
    [[noreturn]] void fail(SourceLoc loc, const std::string& message) {
        diag_.error(loc, message);
        throw Failure{};
    }

    const Target& target(const Item& name) {
        const Target* t = project_.find(name.text);
        if (!t) fail(name.loc, "there's no target '" + name.text + "'");
        return *t;
    }

    bool buildable(const Target& t) {
        return !items(t, "sources").empty() || !items(t, "command").empty() || !items(t, "depends").empty();
    }

    // A field's values, with what the target's bases have.
    Items items(const Target& t, const std::string& field, int depth = 0) {
        if (depth > 50) fail(t.loc, "target '" + t.name + "' is based on itself");
        bool list = false;
        for (auto& f : kFields)
            if (field == f.name) list = f.list;
        Items all;
        for (auto& b : t.bases) {
            Items from = items(target(b), field, depth + 1);
            if (list) all.insert(all.end(), from.begin(), from.end());
            else if (!from.empty()) all = std::move(from);
        }
        auto own = t.fields.find(field);
        if (own == t.fields.end()) return all;
        if (!list) return own->second;
        all.insert(all.end(), own->second.begin(), own->second.end());
        return all;
    }

    using Names = std::map<std::string, std::string>; // $(source), $(output) and so on, in a target with a command

    // The value of $(name): one of `names`, VIZC, a variable of the file, or an environment variable.
    std::vector<std::string> lookUp(const std::string& name, SourceLoc loc, const Names& names, int depth) {
        if (depth > 50) fail(loc, "$(" + name + ") is made from itself");
        auto special = names.find(name);
        if (special != names.end()) return {special->second};
        if (name == "VIZC") {
            if (host_.vizcRoot.empty()) fail(loc, "$(VIZC): can't find VIZC's folder, the one that holds runtime and lib");
            return {host_.vizcRoot};
        }
        const char* env = std::getenv(name.c_str());
        if (env && !*env) env = nullptr;
        auto var = project_.variables.find(name);
        if (var != project_.variables.end() && !(var->second.onlyIfUnset && env)) {
            std::vector<std::string> all;
            for (auto& i : var->second.items)
                for (auto& s : expand(i, names, depth + 1)) all.push_back(s);
            return all;
        }
        if (!env) fail(loc, "$(" + name + ") isn't set: there's no variable or environment variable with that name");
        return {env};
    }

    // Replaces each $(name) in an item. A $(name) that's the whole item can stand for several values.
    std::vector<std::string> expand(const Item& item, const Names& names, int depth = 0) {
        const std::string& s = item.text;
        std::string out;
        for (size_t i = 0; i < s.size();) {
            if (s.compare(i, 2, "$(") != 0) {
                out += s[i++];
                continue;
            }
            size_t end = s.find(')', i);
            if (end == std::string::npos) fail(item.loc, "'$(' without a ')'");
            auto found = lookUp(s.substr(i + 2, end - i - 2), item.loc, names, depth);
            if (i == 0 && end + 1 == s.size()) return found;
            for (size_t v = 0; v < found.size(); ++v) out += (v ? " " : "") + found[v];
            i = end + 1;
        }
        return {out};
    }

    Items values(const Target& t, const std::string& field, const Names& names = {}) {
        Items all;
        for (auto& i : items(t, field))
            for (auto& s : expand(i, names)) all.push_back({s, i.loc});
        return all;
    }

    // Paths in the file are relative to its folder.
    std::string fullPath(const std::string& path) { return (project_.folder / path).lexically_normal().make_preferred().string(); }

    std::string onePath(const Target& t, const std::string& field, const Names& names = {}) {
        Items all = values(t, field, names);
        return all.empty() ? "" : fullPath(all[0].text);
    }

    // The files a field names, as full paths, with * and ? expanded.
    std::vector<std::string> files(const Target& t, const std::string& field) {
        std::vector<std::string> all;
        for (auto& v : values(t, field)) {
            std::string path = fullPath(v.text);
            std::error_code ec;
            if (hasWildcard(v.text))
                for (auto& f : glob(path)) all.push_back(f.string());
            else if (fs::exists(path, ec)) all.push_back(path);
            else fail(v.loc, "can't find '" + path + "' (" + field + " of target '" + t.name + "')");
        }
        return all;
    }

    std::vector<std::string> flags(const Target& t) {
        std::vector<std::string> all;
        for (auto& v : values(t, "flags")) {
            // "--profile --run" in one pair of quotes is two flags.
            size_t from = 0;
            for (size_t i = 1; i <= v.text.size(); ++i) {
                if (i < v.text.size() && (v.text[i] != '-' || v.text[i - 1] != ' ')) continue;
                std::string f = v.text.substr(from, i - from);
                f.erase(f.find_last_not_of(' ') + 1);
                from = i;
                if (f == "-o") fail(v.loc, "-o can't be one of a target's flags; set its output instead");
                if ((f.rfind("-I", 0) == 0 || f.rfind("-L", 0) == 0) && f.size() > 2) f = f.substr(0, 2) + fullPath(f.substr(2));
                all.push_back(f);
            }
        }
        return all;
    }

    // What a target with sources makes; empty for one that only groups others.
    std::string output(const Target& t) {
        std::string path = onePath(t, "output");
        if (!path.empty()) return path;
        auto sources = files(t, "sources");
        return sources.empty() ? "" : fs::path(sources[0]).replace_extension(".exe").string();
    }

    // The libraries a program links and the files put beside it: the target's own, and those of the libraries and groups
    // it depends on, directly or not.
    void gather(const Target& t, std::vector<std::string>& libs, std::vector<std::string>& copies, std::set<std::string>& seen) {
        auto add = [](std::vector<std::string>& to, const std::string& s) {
            if (std::find(to.begin(), to.end(), s) == to.end()) to.push_back(s);
        };
        for (auto& v : values(t, "libs")) {
            std::error_code ec;
            std::string path = fullPath(v.text);
            if (v.text.rfind("-l", 0) == 0) add(libs, v.text);
            else if (fs::is_regular_file(path, ec)) add(libs, path);
            else if (fs::is_regular_file(path + ".lib", ec)) add(libs, path + ".lib");
            else if (hasFolder(v.text)) fail(v.loc, "can't find the library '" + path + "' (libs of target '" + t.name + "')");
            else add(libs, "-l" + (extensionOf(v.text) == ".lib" ? v.text.substr(0, v.text.size() - 4) : v.text)); // the linker finds it
        }
        for (auto& f : files(t, "copy")) add(copies, f);
        for (auto& d : items(t, "depends")) {
            const Target& from = target(d);
            if (!seen.insert(from.name).second || !items(from, "command").empty()) continue;
            std::string made = output(from);
            if (!made.empty() && extensionOf(made) != ".lib") continue; // another program
            if (!made.empty()) add(libs, made);
            gather(from, libs, copies, seen);
        }
    }

    // Puts a file in a folder, unless it's there already: a running program keeps its DLLs open, and they can't be
    // overwritten then.
    void copyFile(const Target& t, const fs::path& from, const fs::path& folder) {
        fs::path to = folder / from.filename();
        std::error_code ec, failed;
        if (fs::equivalent(from, to, ec)) return;
        auto time = fs::last_write_time(from, ec);
        auto size = fs::file_size(from, ec);
        if (fs::exists(to, ec) && fs::last_write_time(to, ec) == time && fs::file_size(to, ec) == size) return;
        fs::copy_file(from, to, fs::copy_options::overwrite_existing, failed);
        if (failed) fail(t.loc, "can't copy '" + from.string() + "' to '" + to.string() + "': " + failed.message());
        fs::last_write_time(to, time, ec);
    }

    static void makeFolderOf(const std::string& file) {
        std::error_code ec;
        fs::create_directories(fs::path(file).parent_path(), ec);
    }

    // Has vizcomp build the target's sources into an exe, a static library or IR.
    int compile(const Target& t, bool named) {
        std::vector<std::string> args = files(t, "sources");
        if (args.empty()) fail(t.loc, "target '" + t.name + "'s sources match no files");
        const std::string out = output(t), kind = extensionOf(out);
        if (kind != ".exe" && kind != ".lib" && kind != ".ll")
            fail(t.loc, "target '" + t.name + "'s output has to be an .exe, .lib or .ll file, not '" + out + "'");
        args.insert(args.end(), {"-o", out});
        for (auto& i : values(t, "imports")) args.push_back("-I" + fullPath(i.text));

        std::vector<std::string> all = flags(t);
        if (named) all.insert(all.end(), options.begin(), options.end());
        bool run = false;
        for (auto& f : all) {
            if (lower(f) == "--run") run = named; // one that's only needed by another target is built, not run
            else args.push_back(f);
        }
        if (!force) args.push_back("--dependancy");
        makeFolderOf(out);
        if (kind == ".exe") { // a library's own libs and copies go to the programs that use it
            std::vector<std::string> libs, copies;
            std::set<std::string> seen{t.name};
            gather(t, libs, copies, seen);
            args.insert(args.end(), libs.begin(), libs.end());
            for (auto& f : copies) copyFile(t, f, fs::path(out).parent_path()); // first, so --run finds its DLLs
        }
        std::vector<std::string> programs;
        if (run) {
            args.push_back("--run");
            std::string folder = onePath(t, "run_in");
            if (!folder.empty()) args.insert(args.end(), {"--run-in", folder});
            if (!hasProgramArgs)
                for (auto& a : values(t, "args")) programs.push_back(a.text);
        }
        if (named && hasProgramArgs) programs = programArgs;
        if (!programs.empty()) {
            args.push_back("--");
            args.insert(args.end(), programs.begin(), programs.end());
        }
        return host_.run(host_.vizcomp.string(), args, "");
    }

    // Runs the target's command for each of its sources (or once, if it has none) whose output isn't up to date.
    int runCommands(const Target& t) {
        bool each = !items(t, "sources").empty();
        std::vector<std::string> sources = files(t, "sources"), inputs = files(t, "inputs");
        if (!each) sources.push_back("");
        if (items(t, "output").empty()) fail(t.loc, "target '" + t.name + "' needs an output: the file that its command makes");
        std::set<std::string> outputs;
        for (auto& source : sources) {
            Names names;
            if (each) {
                names["source"] = source;
                names["name"] = fs::path(source).filename().string();
                names["stem"] = fs::path(source).stem().string();
            }
            const std::string out = onePath(t, "output", names);
            if (!outputs.insert(out).second)
                fail(t.loc, "target '" + t.name + "' would make '" + out + "' from more than one source; use $(name) or $(stem) in its output");
            names["output"] = out;
            std::vector<std::string> command;
            for (auto& v : values(t, "command", names)) command.push_back(v.text);

            std::error_code ec;
            Dependencies deps;
            if (hasFolder(command[0])) { // otherwise it's found on PATH
                command[0] = fullPath(command[0]);
                if (!fs::exists(command[0], ec) && fs::exists(command[0] + ".exe", ec)) command[0] += ".exe";
                deps.input(command[0]);
            }
            for (auto& c : command) deps.option(c);
            if (each) deps.input(source);
            for (auto& i : inputs) {
                deps.option("input " + i);
                deps.input(i);
            }
            const std::string depFile = out + ".dep";
            const std::string why = force ? "--force" : deps.staleReason(depFile);
            if (why.empty()) continue;
            std::fprintf(stderr, "vizcomp: making %s: %s\n", out.c_str(), why.c_str());
            makeFolderOf(out);
            if (int code = host_.run(command[0], {command.begin() + 1, command.end()}, project_.folder.string())) {
                std::fprintf(stderr, "vizcomp: target '%s' failed: its command's exit code was %d\n", t.name.c_str(), code);
                return code;
            }
            if (!fs::exists(out, ec)) fail(t.loc, "target '" + t.name + "'s command didn't make '" + out + "'");
            deps.output(out);
            if (!deps.write(depFile)) std::fprintf(stderr, "vizcomp: warning: cannot write '%s'\n", depFile.c_str());
        }
        return 0;
    }

    const Project& project_;
    Diagnostics& diag_;
    const ProjectHost& host_;
    std::set<std::string> built_;
    std::vector<std::string> building_; // from the target asked for down to the one being built
};

} // namespace

int buildProject(const std::vector<std::string>& args, const ProjectHost& host) {
    auto usageError = [](const std::string& message) {
        std::fprintf(stderr, "vizcomp: %s\n", message.c_str());
        return 2;
    };
    std::string file;
    std::vector<std::string> names, options, programArgs;
    bool force = false, list = false, hasProgramArgs = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        const std::string option = a.rfind("--", 0) == 0 ? lower(a) : a;
        if (a == "--") {
            hasProgramArgs = true;
            programArgs.assign(args.begin() + static_cast<std::ptrdiff_t>(i) + 1, args.end());
            break;
        }
        if (option == "--force") force = true;
        else if (option == "--targets") list = true;
        else if (a == "-o") return usageError("-o can't be used with a .vzp file: its targets say what they make");
        else if (a == "-I" || option == "--clang" || option == "--runtime" || option == "--run-in") {
            if (i + 1 >= args.size()) return usageError(a + " needs a value");
            options.insert(options.end(), {a, args[i + 1]});
            ++i;
        } else if (a.rfind("-", 0) == 0) options.push_back(a);
        else if (extensionOf(a) == ".vzp") {
            if (!file.empty()) return usageError("only one .vzp file can be built at a time");
            file = a;
        } else if (extensionOf(a) == ".vc") return usageError("'" + a + "' can't be given with a .vzp file: its targets name their sources");
        else names.push_back(a);
    }

    std::ifstream in(file, std::ios::binary);
    if (!in) return usageError("cannot open '" + file + "'");
    std::stringstream stream;
    stream << in.rdbuf();
    const std::string text = stream.str();

    Diagnostics diag(file);
    Project project;
    project.folder = fs::absolute(file).lexically_normal().parent_path();
    Reader(text, diag).read(project);
    if (diag.errorCount()) return 1;
    try {
        Builder builder(project, diag, host);
        if (list) {
            builder.list();
            return 0;
        }
        std::vector<const Target*> chosen;
        for (auto& name : names) {
            chosen.push_back(project.find(name));
            if (chosen.back()) continue;
            return usageError("'" + file + "' has no target '" + name + "'; --targets lists the ones it has");
        }
        if (names.empty()) chosen.push_back(builder.defaultTarget());
        if (!chosen[0]) return usageError("'" + file + "' has no target to build");
        builder.force = force;
        builder.options = options;
        builder.programArgs = programArgs;
        builder.hasProgramArgs = hasProgramArgs;
        for (auto* t : chosen)
            if (int code = builder.build(*t, true)) return code;
    } catch (const Failure&) {
        return 1;
    }
    return 0;
}

} // namespace viz
