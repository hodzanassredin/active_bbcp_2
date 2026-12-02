#!/bin/sh
# Опыт пункта 6а.6 docs/vactors-plan.md (ADR 0052): надзор за работой акторов
# ActorV на рабочих нитях ОС (Actor_devVWorkers). Трап рабочей нити ловит
# обработчик LinKernel.SetWorkerTrap, ответ «отказ» на главной нити —
# ActorV.Failed, дальше — стратегия родителя.
#
#   tools/iso.sh tools/vworkers-probe.sh             # amd64
#   tools/iso.sh tools/vworkers-probe.sh --world 32  # i386 (нужна build/BB32LIN)
#
# Строки — "VWORK phase=… ключ=значение"; код 0 — все ступени дошли до
# phase=done ok=1.
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

WORLD=64
while [ $# -gt 0 ]; do
	case "$1" in
		--world) WORLD="$2"; shift 2;;
		*) echo "vworkers-probe: неизвестный ключ $1" >&2; exit 2;;
	esac
done
MODS="Actor_devAtomic Actor_devThreadsLibc Actor_devVWorkers"
if [ "$WORLD" = 32 ]; then
	INSTALL="${BB32INSTALL:-$BB32DIR}"
	[ -x "$INSTALL/blackbox-console" ] || { echo "vworkers-probe: нет $INSTALL — tools/build32.sh" >&2; exit 2; }
	cmd="${TMPDIR:-/tmp}/vw32-$$.cmd"
	{
		echo 'DevCompiler.InitLogMarks'
		echo "DevLibrarian.EnableDevLib('$INSTALL', '$MOD_FILTER')"
		for m in ActorV $MODS; do echo "DevCompiler.CompileThis $m"; done
		echo 'DevLibrarian.DisableDevLib'
	} > "$cmd"
	(cd "$BB" && "$DEV0" < "$cmd") 2>&1 | grep -E 'error|not found' && exit 1
	rm -f "$cmd"
else
	"$BB/tools/go64.sh" ActorV $MODS >/dev/null || exit 1
fi

FAILED=0
one() {
	out=$(echo 'Actor_devVWorkers.Run' | (cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL" \
		timeout -k 5 120 ./blackbox-console "$@") 2>&1)
	printf '%s\n' "$out" | grep '^VWORK phase=run'
	printf '%s\n' "$out" | grep -q 'phase=done.*ok=1' || { FAILED=1; printf '%s\n' "$out" | tail -5; }
}
one --THREADS=1 --TRAP=0
one --THREADS=2 --TRAP=1000
one --THREADS=4 --TRAP=100
one --THREADS=4 --TRAP=1000 --BACKOFF=2
[ "$FAILED" = 0 ] && echo "vworkers-probe: готово" && exit 0
echo "vworkers-probe: есть неудачные ступени"; exit 1
