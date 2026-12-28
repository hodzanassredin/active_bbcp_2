#!/bin/sh
# Прогон модульных тестов без окон: подсистема Unit + blackbox-console.
#
#   tools/test.sh                 # все модули из tools/tests.txt
#   tools/test.sh System_devMain # только указанные модули
#   tools/test.sh --list
#   tools/test.sh --kernel active  # на установке .work/BB64LIN-active (ADR 0070);
#                                  # по умолчанию std — .work/BB64LIN
#
# Формат tools/tests.txt: <модуль>|<marks>|<таймаут>|<доп. модули>|<опции>|<ядро>;
# модули с «ядро = active» на std-установке не гоняются.
# Один модуль — один процесс (tools/unit.sh); итог берётся из отчёта
# UnitRunner («failed 0») и кода завершения.
set -u
. "$(dirname "$0")/env.sh"

manifest="$BB/tools/tests.txt"
[ -f "$manifest" ] || { echo "test: нет $manifest" >&2; exit 2; }

LIST=0; only=""
for a in "$@"; do
	case "$a" in
		--list) LIST=1;;
		*) only="$only $a";;
	esac
done
if [ "$LIST" -eq 1 ]; then
	grep -v '^[[:space:]]*#' "$manifest" | grep -v '^[[:space:]]*$'; exit 0
fi
[ -x "$INTERP" ] || { echo "test: нет $INTERP — соберите tools/build64.sh" >&2; exit 2; }
ensure_dev_compiler

# Уборка: прогон не должен добавить в /tmp временных файлов BlackBox
# (odc + 9 цифр). Считается только прирост: файлы других процессов стенда
# могут жить там давно.
tmp_count() {
	find /tmp -maxdepth 1 -type f -name 'odc[0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]' 2>/dev/null | wc -l
}
tmp_before=$(tmp_count)

ok=0; bad=0; skipped=0; total=0; summary=""
while IFS='|' read -r mod marks tmo deps opts kern; do
	case "$mod" in ''|\#*) continue;; esac
	# Колонка «ядро»: active — модуль не для std (ADR 0070).
	if [ "$kern" = active ] && [ "$BB_KERNEL" != active ]; then continue; fi
	case "$tmo" in ''|*[!0-9]*) tmo=300;; esac
	if [ -n "$only" ]; then
		case " $only " in *" $mod "*) ;; *) continue;; esac
	fi
	total=$((total + 1))
	echo "test: $mod (marks='${marks:-}', ${tmo}s)"
	if "$BB/tools/unit.sh" "$mod" --marks "$marks" --timeout "$tmo" --compile "$deps" --opts "$opts"; then
		ok=$((ok + 1)); echo "PASS $mod"; summary="$summary
  OK   $mod"
	else
		bad=$((bad + 1)); echo "FAIL $mod"; summary="$summary
  BAD  $mod"
	fi
done < "$manifest"

left=$(tmp_count)
if [ "$left" -gt "$tmp_before" ]; then
	echo "test: прогон оставил $((left - tmp_before)) временных файлов в /tmp (было $tmp_before, стало $left)" >&2
	bad=$((bad + 1)); summary="$summary
  BAD  /tmp: +$((left - tmp_before)) odc"
fi

echo "== test: всего $total, прошло $ok, провалов $bad, пропущено $skipped"
[ -n "$summary" ] && printf '%s\n' "$summary"
[ $bad -eq 0 ]
