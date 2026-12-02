#!/bin/sh
# Опыт шага 8 docs/vactors-plan.md: акторы без указателей на рабочих нитях ОС
# (Actor_devThreadsProbe). Компилирует модуль опыта и гоняет ступени:
# нитей 1, 2, 4, 8 × доля писем на чужую нить 0, 10, 50 % при сборке мусора
# в главной нити; затем трап в рабочих нитях (обработчик LinKernel.SetWorkerTrap),
# NEW на рабочей нити (трап ядра), трап без обработчика (выход 3), цена
# вызовов (pthread_self, атомарные операции) и горячего NEW.
#
#   tools/iso.sh tools/threads-probe.sh             # amd64, по 2 с на ступень
#   tools/iso.sh tools/threads-probe.sh --ms 5000
#   tools/iso.sh tools/threads-probe.sh --world 32  # i386 (нужна build/BB32LIN)
#
# Строки результата — "THREADS phase=… ключ=значение"; код 0 — все ступени
# дошли до phase=done ok=1.
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

MS=2000; WORLD=64
while [ $# -gt 0 ]; do
	case "$1" in
		--ms) MS="$2"; shift 2;;
		--world) WORLD="$2"; shift 2;;
		*) echo "threads-probe: неизвестный ключ $1" >&2; exit 2;;
	esac
done
MODS="Actor_devAtomic Actor_devThreadsLibc Actor_devThreadsProbe"
if [ "$WORLD" = 32 ]; then
	INSTALL="${BB32INSTALL:-$BB32DIR}"
	[ -x "$INSTALL/blackbox-console" ] || { echo "threads-probe: нет $INSTALL — tools/build32.sh" >&2; exit 2; }
	cmd="${TMPDIR:-/tmp}/tp32-$$.cmd"
	{
		echo 'DevCompiler.InitLogMarks'
		echo "DevLibrarian.EnableDevLib('$INSTALL', '$MOD_FILTER')"
		for m in $MODS; do echo "DevCompiler.CompileThis $m"; done
		echo 'DevLibrarian.DisableDevLib'
	} > "$cmd"
	(cd "$BB" && "$DEV0" < "$cmd") 2>&1 | grep -E 'error|not found' && exit 1
	rm -f "$cmd"
else
	"$BB/tools/go64.sh" $MODS >/dev/null || exit 1
fi

FAILED=0
one() {
	out=$(echo 'Actor_devThreadsProbe.Run' | (cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL" \
		timeout -k 5 120 ./blackbox-console --MS="$MS" "$@") 2>&1)
	printf '%s\n' "$out" | grep '^THREADS phase=run'
	printf '%s\n' "$out" | grep -q 'phase=done.*ok=1' || { FAILED=1; printf '%s\n' "$out" | tail -5; }
}
for r in 0 10 50; do
	for t in 1 2 4 8; do one --THREADS=$t --REMOTE=$r --GC=1; done
done
one --THREADS=8 --REMOTE=0 --GC=0
one --THREADS=4 --REMOTE=50 --TRAP=1000
# NEW на рабочей нити: трап ядра Kernel.foreignThread (ADR 0047), куча цела.
for n in 100 1000 100000; do one --THREADS=4 --REMOTE=50 --NEWW=$n; done
# Без обработчика рабочих нитей: строка отчёта без кучи и выход 3, не порча.
dead() {
	out=$(echo 'Actor_devThreadsProbe.Run' | (cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL" \
		timeout -k 5 120 ./blackbox-console --MS="$MS" --GUARD=0 "$@") 2>&1); code=$?
	line=$(printf '%s\n' "$out" | grep '^TRAP in worker thread')
	echo "THREADS phase=noguard $* code=$code report=\"$line\""
	[ "$code" = 3 ] && [ -n "$line" ] && printf '%s' "$line" | grep -q "$WANT" || FAILED=1
}
WANT='err=77\|err=203'; dead --THREADS=4 --REMOTE=50 --TRAP=1000
WANT='err=124'; dead --THREADS=4 --REMOTE=50 --NEWW=100
echo 'Actor_devThreadsProbe.Cost' | (cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL" ./blackbox-console) 2>&1 | grep '^THREADS'
echo 'Actor_devThreadsProbe.NewCost' | (cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL" ./blackbox-console) 2>&1 | grep '^THREADS'
[ "$FAILED" = 0 ] && echo "threads-probe: готово" && exit 0
echo "threads-probe: есть неудачные ступени"; exit 1
