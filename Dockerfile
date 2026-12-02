# The image runs the same executable the release archives carry, built from
# the same source with the same CMake release flags. Two stages keep the
# runtime image at the size of a base system plus one binary.
#
#   docker run --rm ghcr.io/abolfazlrwm/hyperfinder:latest --count --ext log .
#
# CLI11 and doctest are fetched over git during the build, so the build stage
# needs git with a working CA trust store (the debian images have one).

FROM debian:bookworm-slim AS build

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build git ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

# Tests are not built in the image (they run in CI on every push, against
# every platform); this only needs the core and the executable, so doctest is
# not even fetched.
RUN cmake -S . -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DHYPERFINDER_BUILD_TESTS=OFF \
    && cmake --build build --parallel

FROM debian:bookworm-slim

RUN apt-get update \
    && apt-get install -y --no-install-recommends ca-certificates \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --no-create-home --shell /usr/sbin/nologin finder

COPY --from=build /src/build/hyperfinder /usr/local/bin/hyperfinder

# The container runs as an unprivileged user and can only read what it is
# given; scanning a volume mounted read-only is the intended use.
USER finder
ENTRYPOINT ["/usr/local/bin/hyperfinder"]
