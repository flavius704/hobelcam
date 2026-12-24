// SPDX-License-Identifier: EUPL-1.2
// Stands in for dwg2dxf from LibreDWG. Our "DWG" files say what it does: after the first seven
// bytes comes a DXF file, but lines with ! in front are printed, and !! ends it with a failure.
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    const std::vector<std::string> arguments(argv + 1, argv + argc);
    const bool isOther = std::string(argv[0]).find("other") != std::string::npos;
    if (arguments == std::vector<std::string>{"--help"}) {
        // The one that comes with libdxfrw does not know this option and fails.
        std::puts(isOther ? "Usage: dwg2dxf <input> [-b] <-version> <output>"
                          : "\nUsage: dwg2dxf [OPTION]... DWGFILES...\nConverts DWG files to DXF."
                            "\n\nLibreDWG online manual: <https://www.gnu.org/software/libredwg/>");
        return isOther ? 1 : 0;
    }
    if (arguments != std::vector<std::string>{"-y", "-o", "out.dxf", "in.dwg"}) {
        std::fputs("ERROR: these are not its arguments\n", stderr);
        return 1;
    }
    std::ifstream in("in.dwg", std::ios::binary);
    in.ignore(7);
    std::ofstream out;
    for (std::string line; std::getline(in, line);) {
        if (line == "!!")
            return 1;
        if (line.starts_with('!')) {
            std::fprintf(stderr, "%s\n", line.c_str() + 1);
            continue;
        }
        if (!out.is_open())
            out.open("out.dxf", std::ios::binary);
        out << line << '\n';
    }
    return 0;
}
