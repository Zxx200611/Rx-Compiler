# RxOJ gives BUILD one CPU and 1 GiB of memory. REIMU supplies the libc used by the IR.
BUILD = cmake -S . -B build/oj -DCMAKE_BUILD_TYPE=Release && \
    cmake --build build/oj --target rx-compiler --parallel 1 && : > {runtime}

# Required for semantic tests: exit 0 to accept {source}, 1 to reject it.
SEMANTIC = ./build/oj/rx-compiler {source}

# Required for IR tests: write RV32 LLVM IR to {output} (.ll).
IR = ./build/oj/rx-compiler --emit-ir {source} {output}

# Reserved for the direct RV32IM backend.
CODEGEN =

# Local test runner. RxOJ runs its own REIMU.
RUN = xmake run -P vendor/REIMU reimu --memory=256M --stack=1M \
    -f {output},{runtime} -o {stdout} -p {profile} 1>&2
