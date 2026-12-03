#!/bin/sh
# Выборочный профилировщик консольного BlackBox на Linux (DevProfiler__Lin, ADR 0082): свёрнутые стеки для flamegraph.
#
#   tools/profile.sh 'UnitRunner.Run System_devTasks proc slow noquit'
#   tools/profile.sh --kernel active -o /tmp/vv.folded -u 500 -d 24 -l 'ActorV MyMod' 'Cmd1' 'Cmd2'
#
# Команды исполняются в blackbox-console между DevProfiler__Lin.Begin и End: SIGPROF каждые -u мкс
# процессорного времени (по умолчанию 1000) прерывает любую нить ОС процесса, обработчик берёт pc и
# цепочку кадров (глубина -d, по умолчанию 24) и считает их в таблице стеков. Команда не должна
# завершать процесс (для UnitRunner — ключ noquit). Итог — файл строк «Mod.Proc;Mod.Proc N» (корень слева;
# -o, по умолчанию prof.folded) и выдача PROF (выборки, нити). Есть flamegraph.pl в PATH — рядом рисуется .svg.
# Профилируются модули, загруженные к Begin; модули команд, которых ещё нет, называют в -l (грузятся до Begin).
# Вне Begin..End ничего не считается и не стоит.
# Старый путь без запуска таймера в самом BlackBox — tools/prof.sh (LD_PRELOAD).
set -e
. "$(dirname "$0")/env.sh"
out=prof.folded; us=1000; depth=24; load=''
while [ $# -gt 0 ]; do
	case "$1" in
		-o) out="$2"; shift 2;;
		-u) us="$2"; shift 2;;
		-d) depth="$2"; shift 2;;
		-l) load="$2"; shift 2;;
		--kernel|--active|--kernel=*) shift;;	# разобран env.sh
		*) break;;
	esac
done
[ $# -gt 0 ] || { echo "profile: нужна хотя бы одна команда" >&2; exit 2; }
[ -x "$INTERP" ] || { echo "profile: нет $INTERP — соберите tools/build64.sh" >&2; exit 2; }
"$BB/tools/go64.sh" DevProfiler DevProfiler__Lin >/dev/null
case "$out" in /*) ;; *) out="$PWD/$out";; esac
{ echo 'DevProfiler__Lin.Begin'; for c in "$@"; do printf '%s\n' "$c"; done; echo 'DevProfiler__Lin.End'; } > "$BB/.work/profile-cmd.txt"
BBPROF_LOAD="$load" BBPROF_OUT="$out" BBPROF_US="$us" BBPROF_DEPTH="$depth" "$BB/tools/run64.sh" < "$BB/.work/profile-cmd.txt" 2>&1 | grep -E '^PROF|TRAP|error' || true
if command -v flamegraph.pl >/dev/null 2>&1 && [ -s "$out" ]; then
	flamegraph.pl "$out" > "${out%.folded}.svg" && echo "profile: ${out%.folded}.svg"
fi
