// What a build was made from, kept beside its output in <output>.dep: the options, every file that was read with its
// time and size, and every file that was written. The next build compares it with what's there now, and is skipped if it
// would only make the same output again.
#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace viz {

class Dependencies {
public:
    // Something other than a file's contents that the output depends on, such as "--debug".
    void option(const std::string& text) { options_.push_back(text); }
    // A file the build reads. Call it before reading: an edit made during the build then counts as a change. A path
    // that was tried but isn't there is recorded too, since a file appearing there would be used instead.
    void input(const std::filesystem::path& path);
    // The same for a C file, with the files it includes as #include "file".
    void cSource(const std::filesystem::path& path);
    // A file the build wrote.
    void output(const std::filesystem::path& path);

    // Writes the dependency file, once the outputs are complete.
    bool write(const std::string& depFile) const;
    // Why the build that depFile describes can't be used for these options; empty if it's up to date.
    std::string staleReason(const std::string& depFile) const;

private:
    struct File {
        std::string path, stamp;
    };
    static void add(std::vector<File>& files, const std::filesystem::path& path);

    std::vector<std::string> options_;
    std::vector<File> inputs_, outputs_;
};

} // namespace viz
