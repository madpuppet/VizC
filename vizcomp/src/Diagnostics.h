#pragma once
#include <string>

namespace viz {

struct SourceLoc {
    int line = 1;
    int col = 1;
};

// Reports errors in MSVC canonical format, "file(line,col): error: message",
// so Visual Studio's Error List can jump straight to the location.
class Diagnostics {
public:
    explicit Diagnostics(std::string fileName) : file_(std::move(fileName)) {}

    void error(SourceLoc loc, const std::string& msg);
    void warning(SourceLoc loc, const std::string& msg);

    int errorCount() const { return errors_; }
    int warningCount() const { return warnings_; }
    const std::string& fileName() const { return file_; }

private:
    std::string file_;
    int errors_ = 0;
    int warnings_ = 0;
};

} // namespace viz
