// SPDX-License-Identifier: EUPL-1.2
// Stands in for cdr2xhtml and for Inkscape, whichever its name says. Our "CDR" files have twelve
// bytes at the start and then the pages as SVG, with a line of --- between them. A file that has
// a line of !! is one that they cannot read.
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    const std::vector<std::string> arguments(argv + 1, argv + argc);
    const std::string self = argv[0];
    const bool isInkscape = self.find("inkscape") != std::string::npos;
    const std::vector<std::string> expected =
        isInkscape ? std::vector<std::string>{"--export-type=svg", "--export-plain-svg",
                                              "--export-filename=out.svg", "in.cdr"}
                   : std::vector<std::string>{"in.cdr"};
    if (arguments != expected) {
        std::fputs("ERROR: these are not its arguments\n", stderr);
        return 1;
    }
    std::ifstream in("in.cdr", std::ios::binary);
    in.ignore(12);
    std::vector<std::string> pages(1);
    for (std::string line; std::getline(in, line);) {
        if (line == "!!") {
            std::fputs(isInkscape ? "in.cdr:1: parser error : Start tag expected\n"
                                  : "ERROR: Unsupported file format (unsupported version) or file "
                                    "is encrypted!\n",
                       stderr);
            return isInkscape ? 0 : 1;
        }
        if (line == "---")
            pages.emplace_back();
        else
            pages.back() += line + '\n';
    }
    if (isInkscape) {
        std::fputs("a word on the side\n", stderr);
        std::ofstream("out.svg", std::ios::binary)
            << "<svg xmlns='http://www.w3.org/2000/svg' " << pages.front() << "</svg>\n";
        return 0;
    }
    std::puts("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<html "
              "xmlns=\"http://www.w3.org/1999/xhtml\" "
              "xmlns:svg=\"http://www.w3.org/2000/svg\">\n<body>");
    std::fputs("a word on the side\n", stderr);
    for (std::string& page : pages) {
        if (page.empty())
            continue;
        // Its elements all have the prefix.
        for (std::size_t at = 0; (at = page.find("<path", at)) != std::string::npos; at += 9)
            page.replace(at, 5, "<svg:path");
        std::printf("<!-- \n<?xml version=\"1.0\"?>\n -->\n<svg:svg "
                    "xmlns:svg=\"http://www.w3.org/2000/svg\" %s</svg:svg>\n",
                    page.c_str());
    }
    std::puts("</body>\n</html>");
    return 0;
}
