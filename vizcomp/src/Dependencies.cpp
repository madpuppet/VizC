#include "Dependencies.h"
#include <algorithm>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;

namespace viz {

static const char* kHeader = "vizcomp dependencies 1"; // change the number when the file's format changes
static const char* kEnd = "end";                       // the last line, so a file cut short isn't trusted

static std::string fullPath(const fs::path& path) {
    std::error_code ec;
    fs::path p = fs::absolute(path, ec);
    return (ec ? path : p).lexically_normal().string();
}

// A file's time and size as one word, or "missing".
static std::string stampOf(const std::string& path) {
    std::error_code ec;
    auto time = fs::last_write_time(path, ec);
    if (ec) return "missing";
    auto size = fs::is_regular_file(path, ec) ? fs::file_size(path, ec) : 0;
    return std::to_string(time.time_since_epoch().count()) + ":" + std::to_string(size);
}

void Dependencies::add(std::vector<File>& files, const fs::path& path) {
    std::string full = fullPath(path);
    for (auto& f : files)
        if (f.path == full) return; // the first stamp stands: it's from before the first read
    files.push_back({full, stampOf(full)});
}

void Dependencies::input(const fs::path& path) { add(inputs_, path); }
void Dependencies::output(const fs::path& path) { add(outputs_, path); }

void Dependencies::cSource(const fs::path& path) {
    size_t before = inputs_.size();
    input(path);
    if (inputs_.size() == before) return; // been here already
    std::ifstream in(path);
    for (std::string line; std::getline(in, line);) {
        size_t at = line.find_first_not_of(" \t");
        if (at == std::string::npos || line[at] != '#') continue;
        at = line.find_first_not_of(" \t", at + 1);
        if (at == std::string::npos || line.compare(at, 7, "include") != 0) continue;
        at = line.find_first_not_of(" \t", at + 7);
        if (at == std::string::npos || line[at] != '"') continue;
        size_t end = line.find('"', at + 1);
        if (end != std::string::npos) cSource(path.parent_path() / line.substr(at + 1, end - at - 1));
    }
}

bool Dependencies::write(const std::string& depFile) const {
    std::ofstream out(depFile);
    out << kHeader << "\n";
    for (auto& o : options_) out << "option " << o << "\n";
    for (auto& f : inputs_) out << "input " << f.stamp << " " << f.path << "\n";
    for (auto& f : outputs_) out << "output " << f.stamp << " " << f.path << "\n";
    out << kEnd << "\n";
    out.close();
    return !out.fail();
}

std::string Dependencies::staleReason(const std::string& depFile) const {
    std::ifstream in(depFile);
    if (!in) return "there's no " + fs::path(depFile).filename().string() + " from an earlier build";
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);) lines.push_back(line);
    if (lines.size() < 2 || lines.front() != kHeader || lines.back() != kEnd)
        return fs::path(depFile).filename().string() + " can't be used";

    std::vector<std::string> options;
    std::string changed; // the first file that isn't as it was
    for (size_t i = 1; i + 1 < lines.size(); ++i) {
        const std::string& line = lines[i];
        size_t kind = line.find(' ');
        if (kind == std::string::npos) return fs::path(depFile).filename().string() + " can't be used";
        if (line.compare(0, kind, "option") == 0) {
            options.push_back(line.substr(kind + 1));
            continue;
        }
        size_t stampEnd = line.find(' ', kind + 1);
        if (stampEnd == std::string::npos) return fs::path(depFile).filename().string() + " can't be used";
        if (!changed.empty()) continue;
        std::string was = line.substr(kind + 1, stampEnd - kind - 1), path = line.substr(stampEnd + 1);
        std::string now = stampOf(path);
        if (now != was) changed = path + (now == "missing" ? " is gone" : was == "missing" ? " is new" : " has changed");
    }
    if (options != options_) {
        auto firstOnlyIn = [](const std::vector<std::string>& a, const std::vector<std::string>& b) -> std::string {
            for (auto& s : a)
                if (std::find(b.begin(), b.end(), s) == b.end()) return s;
            return "";
        };
        std::string added = firstOnlyIn(options_, options), removed = firstOnlyIn(options, options_);
        if (!added.empty()) return "the last build didn't have " + added;
        if (!removed.empty()) return "the last build had " + removed;
        return "the options are in another order";
    }
    return changed;
}

} // namespace viz
