#!/bin/sh
# Прогон приёмки ветки одной командой (ADR см. docs/adr/README.md, п.56 очереди).
#
#   tools/accept.sh            # все шаги, каждый под tools/iso.sh (свой /tmp)
#   tools/accept.sh --list     # только список шагов
#   ACCEPT_LOGS=<каталог>      # куда писать журналы (по умолчанию .work/logs/accept)
#
# Шаги: build64 + test и build32 + test32 обоих ядер, Windows x64 под wine
# (ядро active, --rebuild; число тестов сверяется с tools/tests-win.txt внутри
# test-win64.sh) и Windows i386 под wine (tools/test-win32.sh, только std).
# Шаги идут по очереди до конца; итог — таблица «код шаг» и код 1, если хоть
# один шаг упал. Журнал шага — <каталог>/<номер>-<имя>.log.
set -u
BB=$(cd "$(dirname "$0")/.." && pwd)
STEPS='build64-std|tools/build64.sh --kernel std
test-std|tools/test.sh --kernel std
build64-active|tools/build64.sh --kernel active
test-active|tools/test.sh --kernel active
build32-std|tools/build32.sh --kernel std
test32-std|tools/test32.sh --kernel std
build32-active|tools/build32.sh --kernel active
test32-active|tools/test32.sh --kernel active
test-win64-active|tools/test-win64.sh --kernel active --rebuild
test-win32-std|tools/test-win32.sh --kernel std'

case "${1:-}" in
	--list) printf '%s\n' "$STEPS" | sed 's/|/  /'; exit 0;;
	"") ;;
	*) echo "accept: неизвестный ключ $1" >&2; exit 2;;
esac

LOGS=${ACCEPT_LOGS:-$BB/.work/logs/accept}
mkdir -p "$LOGS"
cd "$BB" || exit 2
n=0; bad=0; sum=""
nl='
'
IFS_OLD=$IFS
IFS=$nl
for line in $STEPS; do
	IFS=$IFS_OLD
	n=$((n + 1))
	name=${line%%|*}; cmd=${line#*|}
	log="$LOGS/$(printf '%02d' $n)-$name.log"
	echo "accept: $n $name ($cmd) → $log"
	# shellcheck disable=SC2086 # cmd — слова команды
	tools/iso.sh $cmd >"$log" 2>&1; rc=$?
	[ $rc -eq 0 ] || bad=1
	sum="$sum$rc $name — $(tail -1 "$log")$nl"
	IFS=$nl
done
IFS=$IFS_OLD
echo "accept: итог"
printf '%s' "$sum"
exit $bad
