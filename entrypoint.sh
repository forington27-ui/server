#!/bin/sh
set -eu

web_port=${MC_WEB_PORT:-8080}
game_port=${MC_GAME_PORT:-${PORT:-25565}}
if [ -z "${MC_GAME_PORT:-}" ] && [ "$game_port" = "$web_port" ]; then
    game_port=25565
fi
view_distance=${MC_VIEW_DISTANCE:-16}
data_dir=${RAILWAY_VOLUME_MOUNT_PATH:-/data}
world_file=${MC_WORLD_FILE:-survival-world.txt}

check_port() {
    case $2 in
        ''|0*|*[!0-9]*|??????*)
            printf '%s must be a port between 1 and 65535.\n' "$1" >&2
            exit 1 ;;
    esac
    if [ "$2" -gt 65535 ]; then
        printf '%s must be a port between 1 and 65535.\n' "$1" >&2
        exit 1
    fi
}
check_port "Minecraft port" "$game_port"
check_port "Dashboard port" "$web_port"
if [ "$game_port" = "$web_port" ]; then
    printf '%s\n' 'MC_GAME_PORT and MC_WEB_PORT must be different.' >&2
    exit 1
fi

case $world_file in
    ''|[.-]*|*[!a-zA-Z0-9_.-]*) printf '%s\n' 'MC_WORLD_FILE must be a plain file name.' >&2; exit 1 ;;
esac

mkdir -p "$data_dir"
export MC_WEB_BIND=${MC_WEB_BIND:-0.0.0.0}
export MC_WEB_PORT="$web_port"
printf 'Railway ports: Minecraft TCP %s, dashboard HTTP %s\n' "$game_port" "$web_port"
exec python3 /app/dashboard.py pvp-server --survival --view-distance "$view_distance" 0.0.0.0 "$game_port" "$data_dir/$world_file"
