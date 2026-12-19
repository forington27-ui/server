FROM debian:bookworm-slim AS build
RUN apt-get update \
    && apt-get install -y --no-install-recommends gcc libc6-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY server.c survival.h survival_game.h survival_lighting.h survival_stream.h ./
RUN cc -std=c11 -O2 -Wall -Wextra -Wpedantic -pthread server.c -lm -o pvp-server

FROM debian:bookworm-slim
COPY --from=build /src/pvp-server /usr/local/bin/pvp-server
COPY --chmod=755 entrypoint.sh /usr/local/bin/minecraft-entrypoint
EXPOSE 25565/tcp
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/minecraft-entrypoint"]
