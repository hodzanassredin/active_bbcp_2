#!/bin/sh
# Порчи кучи для рабочих нитей ОС (ADR 0065): каждая — временная правка ядра в копии дерева;
# тест System_devThreadHeap обязан на ней стать красным. Без порчи (--mut none) — зелёный.
#
#   tools/threadheap-mut.sh                    # все порчи, мир amd64
#   tools/threadheap-mut.sh --world 32         # то же на i386
#   tools/threadheap-mut.sh --mut b            # одна порча
#   tools/threadheap-mut.sh --mut none         # контроль: без порчи тест зелёный
#
# Порчи:
#   a  стек рабочей нити не просматривается при сборке
#   b  нить не останавливается на время сборки (обработчик не ждёт конца сборки)
#   c  NEW без замка кучи
#   g  стек, на котором остановилась нить, не берётся из реестра стеков задач
#   d  хвост запаса памяти нити не закрывается свободным блоком перед сборкой (запас — шаг 2)
#
# Копия дерева и мир — в .work/mut-<порча>-<мир>; уборка — по --keep. Весь прогон идёт в tools/iso.sh.
set -u
. "$(dirname "$0")/env.sh"

W=64; MUTS="a b c g d"; KEEP=0
while [ $# -gt 0 ]; do
	case "$1" in
		--world) W="$2"; shift 2;;
		--mut) MUTS="$2"; shift 2;;
		--keep) KEEP=1; shift;;
		*) echo "threadheap-mut: неизвестный ключ $1" >&2; exit 2;;
	esac
done

one() {
	m="$1"
	dir="$BB/.work/mut-$m-$W"
	rm -rf "$dir"; mkdir -p "$dir/tree"
	(cd "$BB" && tar cf - --exclude=.git --exclude=.work --exclude=build .) | tar xf - -C "$dir/tree"
	mkdir -p "$dir/tree/.work"
	for t in go i386 i386dev gtk4-bin venv mpi; do
		[ -e "$BB/.work/$t" ] && ln -s "$(readlink -f "$BB/.work/$t")" "$dir/tree/.work/$t"
	done
	if [ "$m" != none ]; then
		python3 - "$m" "$dir/tree" <<'PY' || { echo "threadheap-mut: порча $m не наложилась" >&2; return 2; }
import sys
m, tree = sys.argv[1], sys.argv[2]
muts = {
 'a': [("ELSIF (k > 0) & (thr[k].sp # 0) & (thr[k].sp <= thr[k].base) & (thr[k].base - thr[k].sp <= maxStackScan) THEN\n\t\t\t\t\t\tScanStack(thr[k].sp, thr[k].base)",
        "ELSIF (k > 0) & (thr[k].sp # 0) & (thr[k].sp <= thr[k].base) & (thr[k].base - thr[k].sp <= maxStackScan) THEN\n\t\t\t\t\t\t(* порча a *)")],
 'b': [("WHILE gcActive # 0 DO Yield END;\n\t\tthr[i].stopped := 2", "thr[i].stopped := 2")],
 'c': [("locked := mtOn;", "locked := FALSE;")],
 'g': [("ScanStack(thr[k].sp, st.hi);\n\t\t\t\t\t\tcovered[nc] := st; INC(nc)", "covered[nc] := st; INC(nc)")],
 'd': [("(* TLAB: закрыть хвост *)", "(* порча d *)")],
}
for f in ('System/Mod64/Kernel.cp', 'System/Mod/Kernel.cp'):
    p = tree + '/' + f
    s = open(p).read()
    for old, new in muts[m]:
        if old not in s:
            sys.exit('нет места порчи %s в %s' % (m, f))
        s = s.replace(old, new)
    open(p, 'w').write(s)
PY
	fi
	if [ "$W" = 64 ]; then
		BB64INSTALL="$dir/world" "$BB/tools/iso.sh" "$dir/tree/tools/build64.sh" --console-only --no-help >"$dir/build.log" 2>&1 \
			|| { echo "threadheap-mut: сборка мира не удалась ($dir/build.log)" >&2; return 2; }
		BB64INSTALL="$dir/world" "$BB/tools/iso.sh" "$dir/tree/tools/unit.sh" System_devThreadHeap --marks proc --timeout 600 >"$dir/run.log" 2>&1
		rc=$?
	else
		BB32INSTALL="$dir/world" "$BB/tools/iso.sh" "$dir/tree/tools/build32.sh" >"$dir/build.log" 2>&1 \
			|| { echo "threadheap-mut: сборка мира не удалась ($dir/build.log)" >&2; return 2; }
		BB32INSTALL="$dir/world" "$BB/tools/iso.sh" "$dir/tree/tools/test32.sh" System_devThreadHeap >"$dir/run.log" 2>&1
		rc=$?
	fi
	fails=$(grep -c '^FAIL' "$dir/run.log")
	if [ "$m" = none ]; then
		if [ $rc -eq 0 ]; then echo "PASS  none: без порчи зелёный"; r=0; else echo "BAD   none: без порчи красный (см. $dir/run.log)"; r=1; fi
	else
		if [ $rc -ne 0 ]; then echo "RED   $m: тест красный (код $rc, FAIL $fails) — порча поймана"; r=0
		else echo "GREEN $m: порча НЕ поймана (см. $dir/run.log)"; r=1; fi
	fi
	[ $KEEP -eq 1 ] || { [ $r -eq 0 ] && rm -rf "$dir"; }
	return $r
}

bad=0
for m in $MUTS; do one "$m" || bad=$((bad + 1)); done
echo "== threadheap-mut (мир $W): провалов $bad"
[ $bad -eq 0 ]
