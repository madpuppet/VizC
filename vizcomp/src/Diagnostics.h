#pragma once
#include <string>
#include <vector>

namespace viz {

struct SourceLoc {
    int line = 1;
    int col = 1;
    int file = 0; // which file, as numbered by Diagnostics: 0 is the file being compiled, others are imports
};

// Reports errors in MSVC canonical format, "file(line,col): error: message",
// so Visual Studio's Error List can jump straight to the location.
class Diagnostics {
public:
    explicit Diagnostics(std::string fileName) : files_{std::move(fileName)} {}

    // Numbers another file (an import) so locations in it report its name; returns its number.
    int addFile(std::string fileName) {
        files_.push_back(std::move(fileName));
        return static_cast<int>(files_.size()) - 1;
    }

    void error(SourceLoc loc, const std::string& msg);
    void warning(SourceLoc loc, const std::string& msg);

    int errorCount() const { return errors_; }
    int warningCount() const { return warnings_; }
    const std::string& fileName(int file = 0) const { return files_[file < static_cast<int>(files_.size()) ? file : 0]; }

private:
    std::vector<std::string> files_;
    int errors_ = 0;
    int warnings_ = 0;
};

} // namespace viz
