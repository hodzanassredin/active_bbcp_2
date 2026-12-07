#!/bin/sh
# Повторяемый замер скорости исполнителя ActorV и зёрен ActorVGrain «до и после» (ADR 0121).
#
#   tools/bench-actors.sh <копия-до> <копия-после> [повторов] [файл-итога]
#
# Обе копии — рабочие каталоги репозитория с собранным ядром active (tools/build64.sh --kernel active).
# Каждый повтор гоняет Actor_devVPar и Actor_devVGrainPar (строки BENCH) в обеих копиях, порядок чередуется
# (до, после / после, до): уход частоты и чужая нагрузка делятся поровну. Итог — медиана и разброс
# (мин–макс) по каждой строке BENCH, отношение «после / до». Запускать в тишине: load average не выше 3.
set -u
[ $# -ge 2 ] || { echo "usage: tools/bench-actors.sh <до> <после> [повторов] [файл]" >&2; exit 2; }
A="$(cd "$1" && pwd)"; B="$(cd "$2" && pwd)"; REPS="${3:-15}"; OUT="${4:-/tmp/bench-actors.$$}"
mkdir -p "$OUT"
# BENCH_ONLY=VPar | VGrainPar — гонять один модуль (по умолчанию оба).
run() { # <копия> <файл>
	: > "$2"
	[ "${BENCH_ONLY:-VPar}" = VGrainPar ] || \
	( cd "$1" && BB_KERNEL=active tools/iso.sh tools/unit.sh Actor_devVPar --marks "proc slow" --timeout 800 \
		--compile "ActorVOs ActorV Actor_devVStressUtil" 2>&1 | grep '^BENCH' >> "$2" )
	[ "${BENCH_ONLY:-VGrainPar}" = VPar ] || \
	( cd "$1" && BB_KERNEL=active tools/iso.sh tools/unit.sh Actor_devVGrainPar --marks "proc slow" --timeout 800 \
		--compile "ActorVOs ActorV ActorVGrain Actor_devVStressUtil" 2>&1 | grep '^BENCH' >> "$2" )
}
i=1
while [ "$i" -le "$REPS" ]; do
	if [ $((i % 2)) -eq 1 ]; then run "$A" "$OUT/a$i.txt"; run "$B" "$OUT/b$i.txt"
	else run "$B" "$OUT/b$i.txt"; run "$A" "$OUT/a$i.txt"; fi
	i=$((i + 1))
done
python3 - "$OUT" "$REPS" <<'PY'
import sys, re, statistics
out, reps = sys.argv[1], int(sys.argv[2])
def load(p):
    d = {}
    for i in range(1, reps + 1):
        try: lines = open(f"{out}/{p}{i}.txt", encoding="utf-8").read().splitlines()
        except OSError: continue
        for l in lines:
            m = re.match(r"BENCH (.+?) N=(\d+) \S+?=(\d+)", l)
            if m: d.setdefault((m.group(1), int(m.group(2))), []).append(int(m.group(3)))
    return d
a, b = load("a"), load("b")
print(f"{'серия':38} {'N':>2} {'до (мед, мин-макс)':>26} {'после (мед, мин-макс)':>26} {'после/до':>9}")
for k in a:
    if k not in b: continue
    ma, mb = statistics.median(a[k]), statistics.median(b[k])
    print(f"{k[0]:38} {k[1]:>2} {ma:>8.0f} {min(a[k]):>7}-{max(a[k]):<8} {mb:>8.0f} {min(b[k]):>7}-{max(b[k]):<8} {mb/ma:>9.2f}")
PY
echo "сырые строки: $OUT"
