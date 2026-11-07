# Pinned build container for Aurora OS (1.0d, D-1.0-4).
#
#   docker build -t aurora-build .            (or: podman build -t aurora-build .)
#   docker run --rm -v "$PWD":/src -w /src aurora-build sh -c "make deps && python3 tools/build.py release --no-sign"
#   docker run --rm -v "$PWD":/src -w /src aurora-build python3 tools/repro_test.py
#
# NOT VERIFIED HERE: the development host (Windows 11) has neither Docker
# nor Podman, so this file has never been built or run. Its pins were
# looked up on 2026-11-07 (see docs/release.md): the base image digest from
# Docker Hub's registry, the LLVM digest from the GitHub release's asset
# metadata (the 2 GB archive itself was not downloaded), the zlib digest by
# downloading the archive. Whether a container build is byte-identical to a
# Windows-host build is not known.
#
# Every tool whose output reaches an image is pinned to the versions in
# tools/aurora_env.py (LLVM_PIN, PYTHON_PIN, ZLIB_PIN):
#   Python 3.12.10   the official image, by digest
#   zlib 1.3.1       built from source and preloaded, because Debian
#                    bookworm's zlib1g is 1.2.13 and Python's zlib module
#                    compresses the initramfs
#   LLVM 23.1.5      the upstream release tarball, by SHA-256
# Everything else (make, git, QEMU for the test suites) comes from a dated
# Debian snapshot, so `apt-get` resolves to the same packages every time.

FROM python:3.12.10-slim-bookworm@sha256:fd95fa221297a88e1cf49c55ec1828edd7c5a428187e67b5d1805692d11588db

ENV DEBIAN_FRONTEND=noninteractive \
    LC_ALL=C.UTF-8 \
    TZ=UTC \
    PYTHONDONTWRITEBYTECODE=1

# Debian packages from snapshot.debian.org at a fixed date.
RUN printf '%s\n' \
        'deb [check-valid-until=no] http://snapshot.debian.org/archive/debian/20261101T000000Z bookworm main' \
        'deb [check-valid-until=no] http://snapshot.debian.org/archive/debian-security/20261101T000000Z bookworm-security main' \
        > /etc/apt/sources.list \
    && rm -f /etc/apt/sources.list.d/* \
    && apt-get -o Acquire::Check-Valid-Until=false update \
    && apt-get install -y --no-install-recommends \
        ca-certificates curl xz-utils make git openssh-client \
        libc6-dev libgcc-12-dev qemu-system-x86 \
    && rm -rf /var/lib/apt/lists/*

# LLVM 23.1.5 (clang, ld.lld, llvm-ar): the upstream release, verified.
ARG LLVM_URL=https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.5/LLVM-23.1.5-Linux-X64.tar.xz
ARG LLVM_SHA256=f72edb0b36580ece7f52e23858f00c18fad4e87395ea7ad05d7e55c39f8fc78a
RUN curl -fsSL -o /tmp/llvm.tar.xz "$LLVM_URL" \
    && echo "$LLVM_SHA256  /tmp/llvm.tar.xz" | sha256sum -c - \
    && mkdir -p /opt/llvm \
    && tar -xJf /tmp/llvm.tar.xz -C /opt/llvm --strip-components=1 \
    && rm /tmp/llvm.tar.xz
ENV PATH=/opt/llvm/bin:$PATH \
    AURORA_HOST_CC=/opt/llvm/bin/clang

# zlib 1.3.1, the version the Windows host's Python 3.12.10 bundles.
ARG ZLIB_URL=https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
ARG ZLIB_SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
RUN curl -fsSL -o /tmp/zlib.tar.gz "$ZLIB_URL" \
    && echo "$ZLIB_SHA256  /tmp/zlib.tar.gz" | sha256sum -c - \
    && mkdir /tmp/zlib && tar -xzf /tmp/zlib.tar.gz -C /tmp/zlib --strip-components=1 \
    && cd /tmp/zlib && CC=clang ./configure --prefix=/opt/zlib --shared && make -j"$(nproc)" install \
    && rm -rf /tmp/zlib /tmp/zlib.tar.gz
ENV LD_LIBRARY_PATH=/opt/zlib/lib

# Fails the image build if any pinned version is not what the build will see.
RUN python3 -c "import sys; sys.path.insert(0, '/tmp'); import zlib, platform; \
assert platform.python_version() == '3.12.10', platform.python_version(); \
assert zlib.ZLIB_RUNTIME_VERSION == '1.3.1', zlib.ZLIB_RUNTIME_VERSION" \
    && clang --version | grep -q 'clang version 23.1.5' \
    && ld.lld --version | grep -q 'LLD 23.1.5'

# The bind-mounted checkout belongs to another uid; let git read it.
RUN git config --system --add safe.directory /src
WORKDIR /src
CMD ["make", "help"]
