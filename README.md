# Rx Compiler

This repository contains a C++ Rx compiler front end with parsing, semantic
checking, and LLVM IR generation. Direct RV32IM code generation is not implemented yet.

The compiler accepts one Rx source path and exits with 0 when it accepts the
program or 1 when it rejects the program. Diagnostics are written to stderr.
Use `rx-compiler --emit-ir source.rx output.ll` to write RV32 LLVM IR after
semantic checking. The IR uses the REIMU C library symbols for input, output,
and heap allocation.

## RxOJ submission

Push the revision you want to test to a public Git repository. In RxOJ, enter
the repository URL and the pushed commit, select **C / C++** and **LLVM IR**,
then start the run. [RxOJ](https://rxoj.site)

The judge reads `BUILD`, `SEMANTIC` and `IR` from `config.mk`. CMake uses the
ANTLR 4.13.2 runtime installed in the C++ image and the parser sources in
`generated/`. Local builds can also compile the bundled ANTLR runtime.
The judge runs all semantic cases first, then lowers each emitted `.ll` with
Clang 22 for RV32IM/ILP32 and runs it in REIMU. The shared runtime file is
empty because REIMU supplies the libc calls used by the generated IR.
[Judge contract](https://github.com/ACMClassCourse-2025/rx-online-judge#compiler-contract)

## Local tests (Linux or WSL)

Semantic tests require CMake, a C++17 compiler, Make and Python 3. For IR
tests, install Clang 22 and build the bundled REIMU once with xmake and a
C++23 compiler. Run these commands from the repository root.

```sh
xmake f -y -P vendor/REIMU -m release -o target/reimu
xmake -y -P vendor/REIMU
```

```sh
make semantic
make ir
```

`make ir` runs the IR stage on the codegen fixtures and compares program
output byte for byte. To run just one group, use
`make ir FILTER=official:codegen:arrays`. Logs and generated IR are under
`target/tests/run-*/`.
