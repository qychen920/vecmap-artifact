#!/usr/bin/env bash
# Run the experiments of Figures 11 to 14 as a normal user.
#
#   ae/run.sh [--dry-run] [--force] SYSTEM [WORKLOAD|all] [POINT|all]
#
#   SYSTEM    mmap     origin code on the unpatched kernel
#             mmap-fl  origin code on the patched kernel ("mmap + FL")
#             vecmap   modified code (M-Interp: origin code) with the LLVM
#                      pass, patched kernel
#   WORKLOAD  graph-rw | M-Interp    Figure 11
#             graph-db | embed-lookup     Figure 12
#             client-threads              Figure 13 (graph-db)
#             adaptive-policy             Figure 14 (embed-lookup)
#             all = the four workloads of Figures 11 and 12  (default)
#   POINT     Figures 11, 12: in-memory ratio in percent, 12.5 | 25 | 50 | 75
#             Figure 13:      client threads, 22 | 44 | 88 | 176 | 352
#             Figure 14:      policy, adaptive | always (mmap-fl has no policy)
#             (default: all)
#
#   --dry-run  print what would run; needs no data, kernel or device
#   --force    repeat runs that already have a result
#
# Results go to $AE_RESULTS/<system>/<workload>/<point>/, and into the figures in
# figures/measured/. Finished runs are skipped, so an interrupted series
# continues with the same command.
set -euo pipefail
source "$(dirname "$0")/lib.sh"

DRY_RUN=0 FORCE=0
while [[ ${1:-} == -* ]]; do
  case "$1" in
    --dry-run) DRY_RUN=1 ;;
    --force) FORCE=1 ;;
    -h|--help) sed -n '2,26p' "$0"; exit 0 ;;
    *) die "unknown option $1" ;;
  esac
  shift
done
[[ $# -ge 1 && $# -le 3 ]] || { sed -n '4,20p' "$0" >&2; exit 2; }
SYSTEM=$(canonical_system "$1") || die "unknown system $1"
WORKLOADS=("${2:-all}") POINT=${3:-all}
[[ ${WORKLOADS[0]} != all ]] || WORKLOADS=("${AE_WORKLOADS[@]}")
[[ " ${AE_WORKLOADS[*]} ${AE_SWEEPS[*]} " == *" ${WORKLOADS[0]} "* ]] || die "unknown workload ${WORKLOADS[0]}"
case "${WORKLOADS[0]}" in
  client-threads) POINTS=("${AE_CLIENT_THREADS[@]}") ;;
  adaptive-policy)
    [[ $SYSTEM != mmap ]] || die "Figure 14 has no mmap runs"
    POINTS=("${AE_POLICIES[@]}")
    if ! uses_device "$SYSTEM"; then POINTS=(none); fi ;;
  *) POINTS=("${AE_RATIOS[@]}") ;;
esac
if [[ $POINT != all ]]; then
  [[ " ${POINTS[*]} " == *" $POINT "* ]] || die "unknown point $POINT; choose from: ${POINTS[*]}"
  POINTS=("$POINT")
fi
load_config
VARIANT=$(variant_for "$SYSTEM")
read -r MANAGER < <(systemd_scope_args)

# ---- helpers ---------------------------------------------------------------

# Draw the figures again with the new result. A problem here does not stop the runs.
draw_figures() {
  local python=$AE_ROOT/.venv/bin/python
  [[ -n $AE_FIGURE_DATA && -d $AE_FIGURE_DATA ]] || return 0
  if [[ ! -x $python ]]; then
    say "no .venv; 'make figures' draws the figures"
  elif "$python" "$AE_ROOT/figures/src/scripts/make_figures.py" --data "$AE_FIGURE_DATA" \
      --output "$(dirname "$AE_FIGURE_DATA")" >/dev/null; then
    say "figures drawn in $(dirname "$AE_FIGURE_DATA")"
  else
    say "WARNING: the figures were not drawn"
  fi
}

SCOPES=() PIDS=()
cleanup() {
  local item
  disown -a 2>/dev/null || true  # no "Killed" messages from the shell
  for item in "${SCOPES[@]}"; do
    systemctl "$MANAGER" kill --signal=KILL "$item" 2>/dev/null || true
  done
  for item in "${PIDS[@]}"; do kill "$item" 2>/dev/null || true; done
  for item in "${SCOPES[@]}"; do
    while systemctl "$MANAGER" --quiet is-active "$item"; do sleep 0.2; done
  done
  SCOPES=() PIDS=()
}
trap cleanup EXIT
trap 'exit 130' INT TERM

now() { date +%s.%N; }
meta() { printf '%s=%s\n' "$1" "$2" >> "$RUN_DIR/run_meta.txt"; }

# scope_command NAME CPUS MEMORY COMMAND... : sets SCOPE and SCOPE_COMMAND.
# MEMORY is memory.high in bytes, or "none".
scope_command() {
  local name=$1 cpus=$2 memory=$3; shift 3
  SCOPE=vecmap-ae-$name-$$.scope
  SCOPE_COMMAND=(systemd-run "$MANAGER" --scope --quiet --collect "--unit=$SCOPE" -p "AllowedCPUs=$cpus")
  [[ $memory == none ]] || SCOPE_COMMAND+=(-p "MemoryHigh=$memory")
  SCOPE_COMMAND+=(-- python3 "$AE_DIR/scope_exec.py" --cpus "$cpus" --record "$RUN_DIR/$name.cgroup")
  [[ $memory == none ]] || SCOPE_COMMAND+=(--memory-high "$memory")
  SCOPE_COMMAND+=(-- "$@")
}

show() { printf '  %s:' "$1"; shift; printf ' %q' "$@"; printf '\n'; }

drop_caches() {
  # Without this step a run reads from DRAM and its result means nothing.
  # shellcheck disable=SC2086
  $AE_DROP_CACHES || die "could not drop the page cache with: $AE_DROP_CACHES"
}

start_sampler() {  # SCOPE_NAME
  python3 "$AE_DIR/sampler.py" --record "$RUN_DIR/$1.cgroup" --data "$DATA_PATH" \
    --disks "$AE_DISKS" --out "$RUN_DIR/samples.csv" &
  PIDS+=($!)
}

# wait_for DESCRIPTION SERVER_PID COMMAND... : until COMMAND succeeds.
wait_for() {
  local what=$1 pid=$2 deadline=$((SECONDS + AE_READY_TIMEOUT)); shift 2
  until "$@" >/dev/null 2>&1; do
    kill -0 "$pid" 2>/dev/null || die "$what stopped early; see $RUN_DIR/server.log"
    (( SECONDS < deadline )) || die "$what was not ready after $AE_READY_TIMEOUT s"
    sleep 1
  done
}

# VMAP_ENV: what the user library of the LLVM pass reads. The statistics show
# after the run that the inserted calls were executed.
set_vmap_env() {
  VMAP_ENV=("VMAP_POLICY=$POLICY")
  if [[ $SYSTEM == vecmap ]]; then
    VMAP_ENV+=("VMAP_DEVICE=$AE_DEVICE" "VMAP_STATS_FILE=$RUN_DIR/vmap.stats")
  fi
}

port_open() { [[ -n $(ss -Hltn "sport = :$1") ]]; }
require_free_port() { ! port_open "$1" || die "port $1 is in use; is another run active?"; }

# timed PREFIX COMMAND... : run the workload with its output in PREFIX{stdout,
# stderr}.log, and record its start and end time.
timed() {
  local status=0 logs=$RUN_DIR/$1; shift
  meta start_epoch "$(now)"
  "$@" > "${logs}stdout.log" 2> "${logs}stderr.log" || status=$?
  meta end_epoch "$(now)"
  meta exit_status "$status"
  [[ $status -eq 0 ]] || die "the workload failed with status $status; see the logs in $RUN_DIR"
}

# ---- workloads --------------------------------------------------------------
# Each function sets DATA_PATH, builds the command lines and, unless this is a
# dry run, executes them.

single_process() {  # CPUS COMMAND...
  local cpus=$1; shift
  scope_command workload "$cpus" "$MEMORY" "$@"
  if [[ $DRY_RUN == 1 ]]; then show command "${SCOPE_COMMAND[@]}"; return; fi
  drop_caches
  SCOPES+=("$SCOPE")
  start_sampler workload
  timed "" "${SCOPE_COMMAND[@]}"
}

run_graph_rw() {
  DATA_PATH=$AE_GRAPH_RW_CACHE.0
  single_process "$AE_GRAPH_RW_CPUS" env "${VMAP_ENV[@]}" "$AE_BIN/deepwalk-$VARIANT" \
    -g "$AE_GRAPH_RW_DATA" -c "$AE_GRAPH_RW_CACHE" -v "$AE_GRAPH_RW_VERTICES" \
    -w "$AE_GRAPH_RW_WALKERS" -s unweighted -r 0.1 -l 20 -t "$AE_GRAPH_RW_THREADS"
}

run_M_Interp() {
  DATA_PATH=$AE_M_INTERP_BTF
  single_process "$AE_M_INTERP_CPUS" env "${VMAP_ENV[@]}" "$AE_BIN/graphics-workload-$VARIANT" \
    --btf "$AE_M_INTERP_BTF" --input "$AE_M_INTERP_INPUT" \
    --num "$AE_M_INTERP_IMAGES" --start 0 --threads "$AE_M_INTERP_THREADS" \
    --no-save --output "$RUN_DIR"
}

run_graph_db() {
  local port=9090 server_pid
  DATA_PATH=$AE_GRAPH_DB_STORE
  scope_command server "$AE_GRAPH_DB_SERVER_CPUS" "$MEMORY" \
    env TZ=UTC "OMP_NUM_THREADS=$SERVER_THREADS" "LIVEGRAPH_NUM_CLIENTS=$SERVER_THREADS" \
    "${VMAP_ENV[@]}" \
    "$AE_BIN/snb_server-$VARIANT" "$AE_GRAPH_DB_STORE" dummy "$port"
  local server_scope=$SCOPE server=("${SCOPE_COMMAND[@]}")
  scope_command client "$AE_GRAPH_DB_CLIENT_CPUS" none \
    env TZ=UTC "LIVEGRAPH_NUM_CLIENTS=$SERVER_THREADS" java "-Xms$AE_GRAPH_DB_JAVA_HEAP" "-Xmx$AE_GRAPH_DB_JAVA_HEAP" \
    -cp "$AE_BIN/livegraph-client.jar" com.ldbc.driver.Client \
    -P "$RUN_DIR/client.properties" --results_dir "$RUN_DIR/client"
  if [[ $DRY_RUN == 1 ]]; then show server "${server[@]}"; show client "${SCOPE_COMMAND[@]}"; return; fi

  require_free_port "$port"
  mkdir "$RUN_DIR/client"
  sed -e "s|@SNB@|$AE_GRAPH_DB_SNB|" -e "s|@THREADS@|$CLIENT_THREADS|" \
    -e "s|@QUERIES@|$AE_GRAPH_DB_QUERIES|" "$AE_DIR/livegraph-query3.properties.in" \
    > "$RUN_DIR/client.properties"
  drop_caches
  SCOPES+=("$server_scope")
  start_sampler server
  "${server[@]}" > "$RUN_DIR/server.log" 2>&1 &
  server_pid=$!
  PIDS+=("$server_pid")
  wait_for "the LiveGraph server" "$server_pid" port_open "$port"
  sleep 10  # as in the published runs
  SCOPES+=("$SCOPE")
  timed client. "${SCOPE_COMMAND[@]}"
}

run_embed_lookup() {
  local port=6333 server_pid url=http://127.0.0.1:6333
  DATA_PATH=$AE_EMBED_LOOKUP_STORE
  # The limit is applied after loading, as in the published runs.
  scope_command server "$AE_EMBED_LOOKUP_SERVER_CPUS" none \
    env RUN_MODE=production "${VMAP_ENV[@]}" \
    "$AE_BIN/qdrant-$VARIANT" --config-path "$RUN_DIR/qdrant.yaml" --disable-telemetry
  local server_scope=$SCOPE server=("${SCOPE_COMMAND[@]}")
  local limit=(systemctl "$MANAGER" set-property --runtime "$server_scope" "MemoryHigh=$MEMORY")
  # --force-low-space: the client's free-space check is meant for the import.
  scope_command client "$AE_EMBED_LOOKUP_CLIENT_CPUS" none "$AE_BIN/qdrant-client" \
    --data-root "$AE_EMBED_LOOKUP_QUERY_DIR" --qdrant-root "$AE_EMBED_LOOKUP_STORE" \
    --collection "$AE_EMBED_LOOKUP_COLLECTION" --base-url "$url" --no-start --skip-create --force-low-space \
    --query --queries "$AE_EMBED_LOOKUP_QUERIES" --warmup 0 --duration-sec 0 \
    --concurrency "$AE_EMBED_LOOKUP_CLIENT_THREADS" --topk 10 --ef 128
  if [[ $DRY_RUN == 1 ]]; then
    show server "${server[@]}"
    [[ $MEMORY == none ]] || show limit "${limit[@]}"
    show client "${SCOPE_COMMAND[@]}"
    return
  fi

  require_free_port "$port"
  sed -e "s|@STORE@|$AE_EMBED_LOOKUP_STORE|" -e "s|@THREADS@|$AE_EMBED_LOOKUP_SERVER_THREADS|" \
    "$AE_DIR/qdrant.yaml.in" > "$RUN_DIR/qdrant.yaml"
  SCOPES+=("$server_scope")
  # Qdrant looks for its optional config/ and static/ directories here.
  (cd "$RUN_DIR" && exec "${server[@]}") > "$RUN_DIR/server.log" 2>&1 &
  server_pid=$!
  PIDS+=("$server_pid")
  wait_for "Qdrant" "$server_pid" curl -fsS "$url/collections/$AE_EMBED_LOOKUP_COLLECTION"
  if [[ $MEMORY != none ]]; then
    "${limit[@]}"
    local actual expected=$((MEMORY / $(getconf PAGESIZE) * $(getconf PAGESIZE)))
    actual=$(cat "$(cat "$RUN_DIR/server.cgroup")/memory.high")
    [[ $actual == "$expected" ]] || die "memory.high of the server is $actual, expected $expected"
  fi
  drop_caches
  start_sampler server
  SCOPES+=("$SCOPE")
  if [[ $PHASES == 1 ]]; then
    timed client. "${SCOPE_COMMAND[@]}"
    return
  fi
  # Figure 14: the same queries twice on one server; the second time their
  # pages are in memory.
  local phase
  for phase in 1 2; do
    export QDRANT_QPS_PROGRESS_CSV=$RUN_DIR/phase$phase.qps.csv QDRANT_QPS_PROGRESS_INTERVAL_SEC=1
    timed "phase$phase." "${SCOPE_COMMAND[@]}"
  done
}

# ---- main -------------------------------------------------------------------

if [[ $DRY_RUN == 0 ]]; then
  for workload in "${WORKLOADS[@]}"; do
    "$AE_DIR/check.sh" --quiet "$SYSTEM" "$workload" ||
      die "ae/check.sh $SYSTEM $workload reports problems"
  done
  # One run at a time on the machine, whoever starts it.
  exec 9< "$AE_DATA"
  flock --nonblock 9 || die "another ae/run.sh is active on $AE_DATA"
fi

for workload in "${WORKLOADS[@]}"; do
  base=$(base_workload "$workload")
  prefix=AE_$(tr 'a-z-' 'A-Z_' <<< "$base")
  limits=${prefix}_MEMORY
  read -r -a limits <<< "${!limits}"
  [[ ${#limits[@]} -eq ${#AE_RATIOS[@]} ]] || die "${prefix}_MEMORY needs ${#AE_RATIOS[@]} values"
  for point in "${POINTS[@]}"; do
    CLIENT_THREADS=$AE_GRAPH_DB_CLIENT_THREADS SERVER_THREADS=$AE_GRAPH_DB_SERVER_THREADS
    POLICY=adaptive PHASES=1
    case "$workload" in
      client-threads)
        # 12.5 % in memory, two server threads for each client thread.
        CLIENT_THREADS=$point SERVER_THREADS=$((2 * point)) MEMORY=${limits[0]} ;;
      adaptive-policy)
        MEMORY=none PHASES=2
        if [[ $point != none ]]; then POLICY=$point; fi ;;
      *)
        for i in "${!AE_RATIOS[@]}"; do
          if [[ ${AE_RATIOS[i]} == "$point" ]]; then MEMORY=${limits[i]}; fi
        done ;;
    esac
    RUN_DIR=$AE_RESULTS/$SYSTEM/$workload/$point
    set_vmap_env
    say "$SYSTEM $workload $point (memory.high $MEMORY)"
    if [[ $DRY_RUN == 0 ]]; then
      if [[ -f $RUN_DIR/result.json && $FORCE == 0 ]]; then
        say "already done: $RUN_DIR (use --force to repeat)"; continue
      fi
      rm -rf "$RUN_DIR"
      mkdir -p "$RUN_DIR"
      meta system "$SYSTEM"
      meta workload "$workload"
      meta point "$point"
      meta memory_high "$MEMORY"
      meta kernel "$(uname -r)"
      meta kernel_build "$(uname -v)"
      queries=${prefix}_QUERIES
      meta queries "${!queries:-}"
      if uses_device "$SYSTEM"; then
        meta driver "$(cat /sys/module/vmapk_driver/version)"
      fi
    fi
    "run_${base//-/_}"
    if [[ $DRY_RUN == 0 ]]; then
      cleanup
      python3 "$AE_DIR/collect.py" "$RUN_DIR" ${AE_FIGURE_DATA:+"$AE_FIGURE_DATA"}
      draw_figures
    fi
  done
done
