# Rx Compiler

This repository contains a C++ Rx compiler front end with parsing, semantic
checking, and LLVM IR generation. Direct RV32IM code generation is not implemented yet.

The compiler accepts one Rx source path and exits with 0 when it accepts the
program or 1 when it rejects the program. Diagnostics are written to stderr.
Use `rx-compiler --emit-ir source.rx output.ll` to write RV32 LLVM IR after
semantic checking. The IR uses the REIMU C library symbols for input, output,
and heap allocation.
