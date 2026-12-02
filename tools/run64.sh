#!/bin/sh
# Запуск консольного 64-битного BlackBox (blackbox-console).
#
#   echo 'StdLog.String("hi"); StdLog.Ln' | tools/run64.sh
#   tools/run64.sh команды.txt
#   tools/run64.sh --active команды.txt   # ядро active (.work/BB64LIN-active);
#                                         # то же: BB_KERNEL=active, --kernel active
#   tools/run64.sh --gui [--active] [аргументы blackbox]  # окно: $INSTALL/blackbox
set -e
. "$(dirname "$0")/env.sh"
if [ "${1:-}" = --gui ]; then
	shift
	# Команда --BB_RUN=Модуль.Команда: нет кода модуля в установке — на std это
	# значит «пример на задачах/акторах», подсказываем ядро active (ADR 0070).
	for a in "$@"; do
		case "$a" in --BB_RUN=*)
			m=${a#--BB_RUN=}; m=${m%%.*}; m=${m#\"}
			sub=$(printf '%s' "$m" | sed -E 's/^([A-Z][a-z0-9]*).*/\1/'); rest=${m#"$sub"}
			if [ -n "$m" ] && ! ls "$INSTALL"/*/Code/"$m".ocf >/dev/null 2>&1 && ! ls "$INSTALL/$sub/Code/$rest.ocf" >/dev/null 2>&1; then
				echo "run64: в установке $INSTALL нет модуля $m" >&2
				[ "$BB_KERNEL" = active ] || echo "run64: примеры на задачах и акторах — только на ядре active: tools/build64.sh --kernel active, затем tools/run64.sh --gui --active ..." >&2
				exit 2
			fi;;
		esac
	done
	[ -x "$INSTALL/blackbox" ] || { echo "run64: нет $INSTALL/blackbox — соберите tools/build64.sh" >&2; exit 2; }
	cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" exec ./blackbox "$@"
fi
[ -x "$INTERP" ] || { echo "run64: нет $INTERP — соберите tools/build64.sh" >&2; exit 2; }
if [ $# -gt 0 ]; then exec < "$1"; fi
run64
