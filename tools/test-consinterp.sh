#!/bin/sh
# ConsInterp читает stdin до конца (FIXES.md А29).
#
#   tools/test-consinterp.sh [--kernel std|active]
#
#   lastline — две команды, у второй нет перевода строки в конце ввода: выполняются обе;
#   longline — строка длиннее буфера ReadLn (2047 байт), затем команда: длинная строка пропущена
#              с сообщением «input line longer than 2047 bytes skipped», следующая команда выполнена.
# До правки последняя строка без '\n' молча не выполнялась, а после длинной строки разбор останавливался.
set -u
kernel=""
while [ $# -gt 0 ]; do
	case "$1" in
		--kernel) kernel="$2"; shift 2;;
		*) echo "test-consinterp: неизвестный ключ $1" >&2; exit 2;;
	esac
done
. "$(dirname "$0")/env.sh"
[ -n "$kernel" ] && set_kernel "$kernel"
[ -x "$INTERP" ] || { echo "нет $INTERP (tools/build64.sh --console-only)"; exit 1; }
fail=0
o=$(cd "$INSTALL" && printf 'StdLog.String("A1"); StdLog.Ln\nStdLog.String("A2"); StdLog.Ln' |
	timeout -k 10 60 "$INTERP" 2>&1 | tr -d '\n')
if echo "$o" | grep -q 'A1 *A2'; then echo "lastline ok"; else echo "lastline FAIL: $o"; fail=1; fi
o=$(cd "$INSTALL" && { printf 'StdLog.String("%03000d")\n' 0; printf 'StdLog.String("AFTER"); StdLog.Ln\n'; } |
	timeout -k 10 60 "$INTERP" 2>&1 | tr -d '\n')
if echo "$o" | grep -q 'longer than 2047 bytes skipped' && echo "$o" | grep -q AFTER && ! echo "$o" | grep -q 'TRAP'
then echo "longline ok"; else echo "longline FAIL: $(echo "$o" | cut -c1-200)"; fail=1; fi
[ $fail = 0 ] && echo "all ok"
exit $fail
