// The one-file release (tools/release.py): the launcher with the release's zip after it. Started, it puts the files in
// a folder next to itself and opens the launcher there; from then on that folder is a release like any other.
#pragma once

#include <string>
#include <vector>

namespace launcher
{
    // false: this is an ordinary launcher, go on. true: done here, `exitCode` is the process's.
    bool selfExtract(const std::vector<std::string> &args, int &exitCode);
}
