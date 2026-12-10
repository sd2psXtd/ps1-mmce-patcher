# Build environment: LLVM/Clang + lld (MIPS-I launcher and payload), host C
# compiler with sanitizers (tests), Python 3.
FROM debian:trixie-slim@sha256:d7e12182ce18b85b93007c1dedf31f2d29e01ccf3182cc4017c709b6259bc132
RUN apt-get update && apt-get install -y --no-install-recommends \
    clang llvm lld gcc g++ libc6-dev make python3 ca-certificates \
    && rm -rf /var/lib/apt/lists/*
# Mount the parent directory at /work (this repository and ps1-mmce beside it)
# and run from this repository's folder.
CMD ["sh", "-c", "python3 launcher/build.py && sh test.sh"]
