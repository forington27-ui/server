#!/bin/sh
set -eu

port=${PORT:-25565}
view_distance=${MC_VIEW_DISTANCE:-16}
data_dir=${RAILWAY_VOLUME_MOUNT_PATH:-/data}

mkdir -p "$data_dir"
exec pvp-server --survival --view-distance "$view_distance" 0.0.0.0 "$port" "$data_dir/survival-world.txt"
