# The image runs the same executable the release archives carry, built from
# the same source with the same CMake release flags.
#
#   docker run --rm ghcr.io/abolfazlrwm/hyperfinder:latest --count --ext log .
#
# The runtime stage is scratch: the binary is linked statically against musl,
# so the image ships no packages at all - nothing for a vulnerability scanner
# to flag, and nothing to update but the binary itself. The build stage is
# throwaway; only its output is copied out.
#
# CLI11 is fetched over git during the build, so the build stage needs git
# with a working CA bundle (alpine ships one with the git package).

FROM alpine:3.21 AS build

RUN apk add --no-cache build-base cmake ninja git

WORKDIR /src
COPY . .

# Tests are not built in the image (they run in CI on every push, against
# every platform); this only needs the core and the executable, so doctest is
# not even fetched. -static gives a self-contained binary that runs on an
# empty base.
RUN cmake -S . -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DHYPERFINDER_BUILD_TESTS=OFF \
        -DCMAKE_EXE_LINKER_FLAGS="-static" \
    && cmake --build build --parallel && strip build/hyperfinder

FROM scratch

COPY --from=build /src/build/hyperfinder /usr/local/bin/hyperfinder
COPY --from=build /src/README.md /usr/local/share/doc/hyperfinder/README.md
COPY --from=build /src/LICENSE /usr/local/share/doc/hyperfinder/LICENSE
COPY --from=build /src/docs/hyperfinder.1 /usr/local/share/man/man1/hyperfinder.1
COPY --from=build /src/docs/completions/ /usr/local/share/completions/

# An unprivileged numeric UID; a scratch image has no passwd file to name it.
USER 65534:65534
ENTRYPOINT ["/usr/local/bin/hyperfinder"]
