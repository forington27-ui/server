FROM debian:bookworm-slim AS build
RUN apt-get update \
    && apt-get install -y --no-install-recommends gcc libc6-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY server.c registry_data.h survival.h survival_game.h survival_lighting.h survival_stream.h survival_iron.h survival_fluids.h survival_trade.h survival_dimensions.h survival_portals.h dashboard_control.h ./
RUN cc -std=c11 -O2 -Wall -Wextra -Wpedantic -pthread server.c -lm -o pvp-server

FROM debian:bookworm-slim
RUN apt-get update \
    && apt-get install -y --no-install-recommends python3 \
    && rm -rf /var/lib/apt/lists/*
COPY --from=build /src/pvp-server /usr/local/bin/pvp-server
COPY --chmod=755 entrypoint.sh /usr/local/bin/minecraft-entrypoint
COPY dashboard.py /app/dashboard.py
COPY dashboard_ui /app/dashboard_ui
EXPOSE 25565/tcp 8080/tcp
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/minecraft-entrypoint"]
