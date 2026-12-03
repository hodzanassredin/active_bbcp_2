#!/bin/sh
# Проверка tools/gdb/bb.py на деле (ядро active; amd64 или, с --world 32, i386): blackbox-console под gdb, остановка на трапе BB,
# имена процедур и строки исходника, нити исполнителя, core. Руководство — docs/debugging-gdb.md.
#   tools/gdb-probe.sh            # amd64; exit 0 — все проверки прошли
#   tools/gdb-probe.sh --world 32 # i386 (build/BB32LIN-active; tools/build32.sh --kernel active)
# Нужны gdb с Python и собранный tools/build64.sh --kernel active (модуль Actor_devGdbProbe).
set -e
BB_KERNEL=active
export BB_KERNEL
. "$(dirname "$0")/env.sh"
if [ "${1:-}" = --world ] && [ "${2:-}" = 32 ]; then
	INSTALL="${BB32INSTALL:-$BB32DIR}"; INTERP="$INSTALL/blackbox-console"
	[ -f "$INSTALL/Actor_dev/Code/GdbProbe.ocf" ] || "$BB/tools/iso.sh" "$BB/tools/compile32.sh" Actor_devGdbProbe >/dev/null 2>&1 || true
else
	[ -f "$INSTALL/Actor_dev/Code/GdbProbe.ocf" ] || "$BB/tools/iso.sh" "$BB/tools/unit.sh" Actor_devGdbProbe --compile Actor_devGdbProbe >/dev/null 2>&1 || true
fi
command -v gdb >/dev/null || { echo "gdb-probe: нет gdb" >&2; exit 2; }
[ -x "$INTERP" ] || { echo "gdb-probe: нет $INTERP — tools/build64.sh --kernel active" >&2; exit 2; }
[ -f "$INSTALL/Actor_dev/Code/GdbProbe.ocf" ] ||
		{ echo "gdb-probe: нет Actor_devGdbProbe в установке: скомпилируйте Actor_dev/Mod/GdbProbe.cp (tools/unit.sh --compile)" >&2; exit 2; }
W="$BB/.work/gdb-probe"; rm -rf "$W"; mkdir -p "$W"
BBPY="$BB/tools/gdb/bb.py"
fail=0
check() { # имя образец файл
	if grep -q -- "$2" "$3"; then echo "ok   $1"; else echo "FAIL $1 (нет «$2»)"; fail=1; fi
}
gdbrun() { # входной файл, остальное — команды gdb
	in=$1; shift
	set -- "$@"
	(cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL" timeout 120 gdb -q -batch \
		-ex 'handle SIGINT SIGPIPE SIGTERM nostop noprint pass' \
		-ex 'handle SIGSEGV SIGFPE SIGBUS SIGILL stop print pass' \
		-ex "source $BBPY" -ex "run < $in" "$@" --args "$INTERP") 2>&1
}
echo 'Actor_devGdbProbe.Halt' > "$W/halt.txt"
echo 'Actor_devGdbProbe.Nil' > "$W/nil.txt"
echo 'Actor_devGdbProbe.Workers' > "$W/w.txt"

gdbrun "$W/halt.txt" -ex 'bb-trapno' -ex 'bb-bt 6' > "$W/halt.out" || true
check "HALT: SIGILL остановил gdb" "SIGILL" "$W/halt.out"
check "HALT: номер трапа 77" "номер трапа: 77" "$W/halt.out"
check "HALT: кадр Deep2 со строкой" "Actor_devGdbProbe.Deep2+0x.*GdbProbe.cp:[0-9]" "$W/halt.out"
check "HALT: цепочка до Halt" "Actor_devGdbProbe.Halt+" "$W/halt.out"

gdbrun "$W/nil.txt" -ex 'bb-where $pc' > "$W/nil.out" || true
check "NIL: SIGSEGV остановил gdb" "SIGSEGV" "$W/nil.out"
check "NIL: bb-where назвал Deep2" "Actor_devGdbProbe.Deep2" "$W/nil.out"

gdbrun "$W/w.txt" -ex 'bb-threads' -ex "gcore $W/bb.core" -ex kill > "$W/w.out" || true
check "WORKERS: трап на рабочей нити, ActorV.WorkerMain" "ActorV.WorkerMain+" "$W/w.out"
check "WORKERS: Crash" "Actor_devGdbProbe.Crash+" "$W/w.out"
check "WORKERS: core записан" "Saved corefile" "$W/w.out"
if [ -f "$W/bb.core" ]; then
	(cd "$INSTALL" && gdb -q -batch -ex "source $BBPY" -ex 'bb-threads' "$INTERP" "$W/bb.core") > "$W/core.out" 2>&1 || true
	check "CORE: стек рабочей нити из файла" "Actor_devGdbProbe.Crash+" "$W/core.out"
fi
rm -rf "$W"
[ $fail -eq 0 ] && echo "gdb-probe: всё в порядке" || { echo "gdb-probe: есть ошибки" >&2; exit 1; }
