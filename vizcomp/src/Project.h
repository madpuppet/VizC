// .vzp project files: named targets, each with its sources, libraries, options and the targets it depends on.
//
//   vizcomp game.vzp run_release      builds what run_release depends on, then run_release itself
//
// Every target is built by a vizcomp process of its own, with the command line that the target describes, so a target
// does exactly what those options do without a project file.
#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace viz {

struct ProjectHost {
    std::filesystem::path vizcomp; // vizcomp's own program file
    std::string vizcRoot;          // $(VIZC): the folder that holds runtime and lib; empty if it wasn't found
    // Runs a program in a folder (empty: the current one), waits for it and returns its exit code.
    std::function<int(const std::string& exe, const std::vector<std::string>& args, const std::string& folder)> run;
};

// args: vizcomp's command line, which names a .vzp file. Returns vizcomp's exit code.
int buildProject(const std::vector<std::string>& args, const ProjectHost& host);

} // namespace viz
