#!/bin/sh
set -eu

MOD=kmalloc_bench
if [ -z "${KO:-}" ]; then
	case "$(uname -r)" in
	*-dirty) KO=/kmalloc_bench-dirty.ko ;;
	*) KO=/kmalloc_bench-clean.ko ;;
	esac
fi
[ -f "$KO" ] || KO=/kmalloc_bench.ko
LABEL=${LABEL:-qemu}
RUNS=${RUNS:-30}
LOOPS=${LOOPS:-10000}
SIZES=${SIZES:-"256 512 1024"}
OBJECTS=${OBJECTS:-"4096"}
THREADS=${THREADS:-"1 0"}
WARMUP_LOOPS=${WARMUP_LOOPS:-100}
BIND=${BIND:-1}
TOUCH=${TOUCH:-0}
RESCHED_INTERVAL=${RESCHED_INTERVAL:-256}
USE_PERF=${USE_PERF:-0}
PERF_EVENTS=${PERF_EVENTS:-task-clock,context-switches,cpu-migrations,cycles,instructions,cache-misses}
OUT_DIR=${OUT_DIR:-/tmp/kmalloc_bench-$LABEL}

mkdir -p "$OUT_DIR/perf" "$OUT_DIR/slabinfo"

SUMMARY="$OUT_DIR/summary.csv"
DMESG_LOG="$OUT_DIR/dmesg.log"

printf 'label,requested_threads,run,size,objects,loops,threads,warmup_loops,bind,touch,resched_interval,total_pairs,wall_ns,sum_worker_ns,max_worker_ns,ns_per_pair_wall_x100,ns_per_pair_worker_x100,pairs_per_sec,alloc_failures,setup_errors,perf_file\n' > "$SUMMARY"
: > "$DMESG_LOG"

extract_value()
{
	line=$1
	key=$2

	for field in $line; do
		case "$field" in
		$key=*)
			printf '%s\n' "${field#*=}"
			return 0
			;;
		esac
	done

	printf '\n'
}

snapshot_slabinfo()
{
	path=$1

	if [ -r /proc/slabinfo ]; then
		grep -E '(^#|kmalloc-(256|512|1024)|slab_sheaf)' /proc/slabinfo > "$path" || true
	fi
}

run_once()
{
	perf_file=$1
	size=$2
	objects=$3
	threads=$4

	rmmod "$MOD" >/dev/null 2>&1 || true
	dmesg -c >/dev/null 2>&1 || true

	if [ "$USE_PERF" = "1" ] && command -v perf >/dev/null 2>&1; then
		perf stat -x, -e "$PERF_EVENTS" -o "$perf_file" -- \
			sh -c 'insmod "$1" size="$2" objects="$3" loops="$4" threads="$5" warmup_loops="$6" bind="$7" touch="$8" resched_interval="$9"; rc=$?; rmmod kmalloc_bench >/dev/null 2>&1 || true; exit "$rc"' \
			sh "$KO" "$size" "$objects" "$LOOPS" "$threads" "$WARMUP_LOOPS" "$BIND" "$TOUCH" "$RESCHED_INTERVAL"
	else
		insmod "$KO" \
			size="$size" objects="$objects" loops="$LOOPS" \
			threads="$threads" warmup_loops="$WARMUP_LOOPS" \
			bind="$BIND" touch="$TOUCH" \
			resched_interval="$RESCHED_INTERVAL"
		rmmod "$MOD" >/dev/null 2>&1 || true
	fi
}

for size in $SIZES; do
	for objects in $OBJECTS; do
		for requested_threads in $THREADS; do
			run=1
			while [ "$run" -le "$RUNS" ]; do
				tag="size${size}_obj${objects}_thr${requested_threads}_run${run}"
				perf_file="$OUT_DIR/perf/${tag}.csv"
				before_slab="$OUT_DIR/slabinfo/${tag}.before"
				after_slab="$OUT_DIR/slabinfo/${tag}.after"

				echo "[$LABEL] $tag"
				snapshot_slabinfo "$before_slab"
				run_once "$perf_file" "$size" "$objects" "$requested_threads"
				snapshot_slabinfo "$after_slab"

				result_line=$(dmesg | grep "${MOD}: result " | tail -n 1 || true)
				if [ -z "$result_line" ]; then
					echo "missing ${MOD}: result line in dmesg" >&2
					exit 1
				fi

				printf '%s\n' "$result_line" >> "$DMESG_LOG"

				actual_threads=$(extract_value "$result_line" threads)
				total_pairs=$(extract_value "$result_line" total_pairs)
				wall_ns=$(extract_value "$result_line" wall_ns)
				sum_worker_ns=$(extract_value "$result_line" sum_worker_ns)
				max_worker_ns=$(extract_value "$result_line" max_worker_ns)
				ns_wall=$(extract_value "$result_line" ns_per_pair_wall_x100)
				ns_worker=$(extract_value "$result_line" ns_per_pair_worker_x100)
				pairs_per_sec=$(extract_value "$result_line" pairs_per_sec)
				failures=$(extract_value "$result_line" alloc_failures)
				setup_errors=$(extract_value "$result_line" setup_errors)

				printf '%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n' \
					"$LABEL" "$requested_threads" "$run" "$size" "$objects" "$LOOPS" \
					"$actual_threads" "$WARMUP_LOOPS" "$BIND" "$TOUCH" "$RESCHED_INTERVAL" \
					"$total_pairs" "$wall_ns" "$sum_worker_ns" "$max_worker_ns" \
					"$ns_wall" "$ns_worker" "$pairs_per_sec" "$failures" "$setup_errors" \
					"$perf_file" >> "$SUMMARY"

				run=$((run + 1))
			done
		done
	done
done

echo "wrote $SUMMARY"
echo "BEGIN_KMALLOC_BENCH_SUMMARY"
cat "$SUMMARY"
echo "END_KMALLOC_BENCH_SUMMARY"
