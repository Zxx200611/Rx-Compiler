#include "IR.hpp"

#include <fstream>
#include <iostream>
#include <iterator>
#include <exception>
#include <string>

int main(int argc, char** argv) {
    bool irMode = argc == 4 && std::string(argv[1]) == "--emit-ir";
    if (argc != 2 && !irMode) return 2;
    const char* path = irMode ? argv[2] : argv[1];
    std::ifstream in(path, std::ios::binary);
    if (!in) return 2;
    std::string source((std::istreambuf_iterator<char>(in)), {});
    try {
        auto parsed = rxast::parseSource(source, path);
        auto checked = parsed ? rxast::checkProgram(*parsed.program)
                              : rxast::SemanticResult{std::move(parsed.diagnostics)};
        for (const auto& d : checked.diagnostics)
            std::cerr << path << ':' << d.span.begin.line << ':' << d.span.begin.column + 1 << ": " << d.message << '\n';
        if (checked && irMode) {
            std::ofstream out(argv[3], std::ios::binary);
            if (!out) return 2;
            out << rxast::generateIR(*parsed.program, checked.info);
            if (!out) return 2;
        }
        return checked ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << "compiler internal error: " << e.what() << '\n';
        return 2;
    }
}
