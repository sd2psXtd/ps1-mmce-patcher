# Build environment of build.sh and CI: LLVM with lld (the patcher and its resident, MIPS-I), GCC for mipsel (the
# game menu), a C compiler for this computer with sanitizers (tests), CMake, Make, Python 3.
# LLVM comes from apt.llvm.org: the patcher fits its places in RAM to a few bytes with the version it is developed
# with, and Debian's LLVM 19 cannot build it.
FROM debian:trixie-slim@sha256:d7e12182ce18b85b93007c1dedf31f2d29e01ccf3182cc4017c709b6259bc132
ARG LLVM_VERSION=23
RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates curl gnupg gcc g++ libc6-dev make cmake python3 \
        gcc-mipsel-linux-gnu binutils-mipsel-linux-gnu \
    && curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key | gpg --dearmor -o /usr/share/keyrings/llvm.gpg \
    && echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] https://apt.llvm.org/trixie/ llvm-toolchain-trixie-${LLVM_VERSION} main" \
        > /etc/apt/sources.list.d/llvm.list \
    && apt-get update && apt-get install -y --no-install-recommends \
        clang-${LLVM_VERSION} lld-${LLVM_VERSION} llvm-${LLVM_VERSION} \
    && rm -rf /var/lib/apt/lists/*
ENV LLVM_BIN=/usr/lib/llvm-${LLVM_VERSION}/bin
# The parent folder of the checkouts is /work, this repository one of its folders.
WORKDIR /work
CMD ["make", "all", "test", "check"]
