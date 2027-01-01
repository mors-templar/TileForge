# The presentation in a container, for machines without Ubuntu. Built and started
# by scripts/present.ps1. Once it is built it needs no network.
FROM ubuntu:24.04 AS build
RUN apt-get update && apt-get install -y --no-install-recommends g++ cmake make
COPY . /src
RUN cmake -S /src -B /build -DBUILD_TESTING=OFF && cmake --build /build -j"$(nproc)"

FROM ubuntu:24.04
COPY --from=build /build/tileforge /build/tileforge_present /usr/local/bin/
WORKDIR /app
COPY docs docs
ENTRYPOINT ["tileforge_present"]
