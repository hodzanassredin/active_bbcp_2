#!/bin/sh
# Охрана tools/accept.sh: в приёмке есть каждый обязательный шаг (п.56 очереди).
# Список — правило приёмки: build64/test и build32/test32 обоих ядер,
# test-win64 ядра active с --rebuild, test-win32 (Windows i386, std).
set -u
BB=$(cd "$(dirname "$0")/.." && pwd)
[ -x "$BB/tools/accept.sh" ] || { echo "check-accept: нет tools/accept.sh"; exit 1; }
list=$("$BB/tools/accept.sh" --list) || { echo "check-accept: --list упал"; exit 1; }
bad=0
for want in \
	'tools/build64.sh --kernel std' 'tools/test.sh --kernel std' \
	'tools/build64.sh --kernel active' 'tools/test.sh --kernel active' \
	'tools/build32.sh --kernel std' 'tools/test32.sh --kernel std' \
	'tools/build32.sh --kernel active' 'tools/test32.sh --kernel active' \
	'tools/test-win64.sh --kernel active --rebuild' 'tools/test-win32.sh'; do
	printf '%s\n' "$list" | grep -qF -- "$want" || { echo "check-accept: нет шага «$want»"; bad=1; }
done
# Сборка идёт раньше прогона того же ядра и разрядности.
first() { printf '%s\n' "$list" | grep -nF -- "$1" | head -1 | cut -d: -f1; }
for k in std active; do
	[ "$(first "build64.sh --kernel $k")" -lt "$(first "test.sh --kernel $k")" ] || { echo "check-accept: test $k раньше build64"; bad=1; }
	[ "$(first "build32.sh --kernel $k")" -lt "$(first "test32.sh --kernel $k")" ] || { echo "check-accept: test32 $k раньше build32"; bad=1; }
done
[ $bad -eq 0 ] && echo "check-accept: ok"
exit $bad
