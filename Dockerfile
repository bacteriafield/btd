# Fedora test box with btd and its translations:
#   docker build -t btd . && docker run --rm -it btd
FROM fedora:latest AS build
RUN dnf5 -yq install cmake gcc-c++ gettext json-c-devel libcurl-devel libdnf5-devel ninja-build
WORKDIR /src
COPY . .
RUN cmake -G Ninja -B /build -DCMAKE_INSTALL_PREFIX=/usr -DBUILD_TESTING=OFF && \
    cmake --build /build && \
    DESTDIR=/out cmake --install /build --strip

FROM fedora:latest
RUN dnf5 -yq install dnf5-plugins json-c && dnf5 clean all
COPY --from=build /out/ /
CMD ["bash"]
