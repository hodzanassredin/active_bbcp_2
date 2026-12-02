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
	[ -x "$INSTALL/blackbox" ] || { echo "run64: нет $INSTALL/blackbox — соберите tools/build64.sh" >&2; exit 2; }
	cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" exec ./blackbox "$@"
fi
[ -x "$INTERP" ] || { echo "run64: нет $INTERP — соберите tools/build64.sh" >&2; exit 2; }
if [ $# -gt 0 ]; then exec < "$1"; fi
run64
