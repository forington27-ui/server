#!/bin/sh
set -eu

port=${PORT:-25565}
view_distance=${MC_VIEW_DISTANCE:-16}
data_dir=${RAILWAY_VOLUME_MOUNT_PATH:-/data}
world_file=${MC_WORLD_FILE:-survival-world.txt}

case $world_file in
    ''|[.-]*|*[!a-zA-Z0-9_.-]*) printf '%s\n' 'MC_WORLD_FILE must be a plain file name.' >&2; exit 1 ;;
esac

mkdir -p "$data_dir"
export MC_WEB_BIND=${MC_WEB_BIND:-0.0.0.0}
exec python3 /app/dashboard.py pvp-server --survival --view-distance "$view_distance" 0.0.0.0 "$port" "$data_dir/$world_file"
