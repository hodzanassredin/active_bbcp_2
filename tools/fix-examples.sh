#!/bin/sh
# tools/fix-examples.sh — собрать мир и консоль из исходников ветки и прогнать примеры Demo/Mod/Fix*.cp.
#
# Использование (из любого места; сценарий сам переходит в корень репозитория):
#   tools/fix-examples.sh              мир x64: сборка, компиляция примеров, прогон (каталог build/BB64LIN)
#   tools/fix-examples.sh --world32    то же для i386 (каталог build/BB32)
#   tools/fix-examples.sh --no-build   не собирать мир, взять готовую blackbox-console
#   tools/fix-examples.sh --keep       не удалять временные файлы (вывод примеров)
#
# Шаги: 1) CompileSubs + LinkElfExe через ./dev0Linux (FIXES.md 2.1, 2.4);
# 2) ссылка Demo/Mod на исходники, DevCompiler(64).CompileThis всех Fix*.cp собранной консолью;
# 3) каждый DemoFix*.Do отдельным процессом, итог ok/FAIL по строке "ok" в выводе без трапа;
# 4) Б10 (DemoFixForeignNew) — ожидается код выхода 3 и строка трапа 124 в stderr.
# 5) А5 (DemoFixTempFile) — в unshare -rm со своим /tmp (FIXES.md 2.3), счётчик odc?????
#    должен остаться 100000; без unshare — SKIP. А7 (DemoFixTcpManyFds) — нужен ulimit -n >= 1300,
#    если поднять нельзя — SKIP.
# Код выхода 0 только если все примеры ok (SKIP не считается провалом, но печатается).
# Консоль ловит SIGTERM, поэтому все запуски — через timeout -k.
set -u

W64=1 NOBUILD=0 KEEP=0
for a in "$@"; do
	case $a in
	--world32) W64=0 ;;
	--no-build) NOBUILD=1 ;;
	--keep) KEEP=1 ;;
	-h|--help) sed -n '2,16p' "$0"; exit 0 ;;
	*) echo "неизвестный параметр: $a" >&2; exit 2 ;;
	esac
done

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT" || exit 2
if [ $W64 = 1 ]; then
	OUT=build/BB64LIN COMP=DevCompiler64 TAG=amd64
else
	OUT=build/BB32 COMP=DevCompiler TAG=i386
fi
TMP=$(mktemp -d "${TMPDIR:-/tmp}/fixex.XXXXXX") || exit 2
[ $KEEP = 1 ] || trap 'rm -rf "$TMP"' EXIT
SUBS="Lin System Std Cons Text Fig Form Dev Comm Obx Xhtml Sql Paket"
T=120

if [ $NOBUILD = 0 ]; then
	echo "== сборка мира $TAG в $OUT"
	if [ $W64 = 1 ]; then
		cmds="DevLibrarian.EnableDevLib('$OUT', 'Mod64')
$COMP.CompileSubs @Lin $SUBS
DevLinker1.LinkElfExe64 '$OUT/blackbox-console' := Kernel+ LinKernel Files LinFiles StdLoader LinIntInit
DevLibrarian.DisableDevLib"
	else
		cmds="DevLibrarian.EnableDevLib('$OUT', 'Mod')
$COMP.CompileSubs @Lin $SUBS
DevLinker1.LinkElfExe Linux '$OUT/blackbox-console' := Kernel+ Utf LinKernel Files LinEnv LinFiles StdLoader LinIntInit
DevLibrarian.DisableDevLib"
	fi
	mkdir -p "$OUT"
	printf '%s\n' "$cmds" | timeout -k 10 1200 ./dev0Linux > "$TMP/build.log" 2>&1
	[ -x "$OUT/blackbox-console" ] || { tail -20 "$TMP/build.log"; echo "консоль не собрана"; exit 1; }
	if grep -qi 'compile.*error\|^ *err ' "$TMP/build.log"; then
		grep -i 'error\|err ' "$TMP/build.log" | head -20; echo "ошибки сборки"; exit 1
	fi
fi
[ -x "$OUT/blackbox-console" ] || { echo "нет $OUT/blackbox-console (уберите --no-build)"; exit 1; }

# ссылка на исходники примеров и компиляция
mkdir -p "$OUT/Demo"
[ -e "$OUT/Demo/Mod" ] || ln -s ../../../Demo/Mod "$OUT/Demo/Mod"
MODS=""
for f in Demo/Mod/Fix*.cp; do
	case $f in *Win*) continue ;; esac	# Windows-примеры — tools/fix-examples-win.sh
	m=Demo$(basename "$f" .cp); MODS="$MODS $m"
done
echo "== компиляция примеров консолью $TAG:$MODS"
if [ $W64 = 1 ]; then LIB="DevLibrarian.EnableDevLib('.', 'Mod64')"; else LIB="DevLibrarian.EnableDevLib('.', 'Mod')"; fi
( cd "$OUT" && printf '%s\n%s.CompileThis%s\nDevLibrarian.DisableDevLib\n' "$LIB" "$COMP" "$MODS" |
	timeout -k 10 $T ./blackbox-console ) > "$TMP/compile.log" 2>&1
if grep -qi '\berr\b\|error' "$TMP/compile.log"; then
	cat "$TMP/compile.log"; echo "ошибки компиляции примеров"; exit 1
fi

# прогон
FAILN=0 OKN=0 SKIPN=0
res() { # имя статус примечание
	case $2 in
	ok) OKN=$((OKN+1)) ;; SKIP) SKIPN=$((SKIPN+1)) ;; *) FAILN=$((FAILN+1)) ;;
	esac
	printf '%-22s %-5s %s\n' "$1" "$2" "$3"
}
judge() { # имя, файл вывода -> ok/FAIL: ожидаемая строка есть и трапа нет
	case $1 in
	DemoFixOpenArr) pat='a\[2, 4\] =  24' ;;
	DemoFixTryTrap) pat='after Try: process is alive' ;;
	*) pat='\bok\b' ;;
	esac
	if grep -q 'TRAP REPORT\|FAILED' "$2" || ! grep -q "$pat" "$2"; then echo FAIL; else echo ok; fi
}
UL=$(ulimit -n)
for m in $MODS; do
	o="$TMP/$m.out"
	case $m in
	DemoFixTempFile)
		if ! unshare -rm true 2>/dev/null; then res $m SKIP "нет unshare -rm"; continue; fi
		# /tmp в пространстве имён заслоняется, поэтому вывод и счётчик идут через stdout
		( cd "$OUT" && unshare -rm sh -c "mount -t tmpfs tmpfs /tmp &&
			seq -f '/tmp/odc%05g' 0 99999 | xargs touch &&
			echo $m.Do | timeout -k 10 $T ./blackbox-console 2>&1;
			echo COUNT=\$(ls /tmp | grep -c '^odc.....\$')" ) > "$o" 2>&1
		c=$(sed -n 's/^COUNT=//p' "$o")
		st=$(judge $m "$o")
		[ "$c" = 100000 ] || st=FAIL
		res $m $st "счётчик odc=$c (нужно 100000)"
		;;
	DemoFixTcpManyFds)
		if [ "$UL" != unlimited ] && [ "$UL" -lt 1300 ]; then
			ulimit -n 1400 2>/dev/null || { res $m SKIP "ulimit -n=$UL, поднять нельзя"; continue; }
		fi
		( cd "$OUT" && echo $m.Do | timeout -k 10 $T ./blackbox-console > "$o" 2>&1 )
		res $m "$(judge $m "$o")" "$(tr '\n' ' ' < "$o" | cut -c1-70)"
		;;
	DemoFixForeignNew)
		# Б10: NEW в главной нити — "ok", NEW на pthread-нити — строка трапа 124 в stderr и код выхода 3
		( cd "$OUT" && echo $m.Do | timeout -k 10 $T ./blackbox-console > "$o" 2>&1 ); rc=$?
		if [ $rc = 3 ] && grep -q 'main thread NEW: ok' "$o" &&
			grep -q '^TRAP in non-main OS thread: sig=4 err=124 (NEW or collection outside the main OS thread)' "$o"
		then st=ok; else st=FAIL; fi
		res $m $st "код выхода $rc (нужно 3), $(grep -o 'err=[0-9]*' "$o" | head -1)"
		;;
	*)
		( cd "$OUT" && echo $m.Do | timeout -k 10 $T ./blackbox-console > "$o" 2>&1 )
		res $m "$(judge $m "$o")" "$(tr '\n' ' ' < "$o" | cut -c1-70)"
		;;
	esac
done
# А29: ConsInterp читает stdin до конца — последняя строка без перевода строки выполняется,
# строка длиннее буфера ReadLn пропускается с сообщением, а не обрывает разбор остального ввода
o="$TMP/ConsInterp.out"
( cd "$OUT" && printf 'StdLog.String("A1"); StdLog.Ln\nStdLog.String("A2"); StdLog.Ln' |
	timeout -k 10 $T ./blackbox-console > "$o" 2>&1 )
if tr -d '\n' < "$o" | grep -q 'A1 *A2'; then st=ok; else st=FAIL; fi
res ConsInterpLastLine $st "$(tr '\n' ' ' < "$o" | cut -c1-70)"
( cd "$OUT" && { printf 'StdLog.String("%03000d")\n' 0; printf 'StdLog.String("AFTER"); StdLog.Ln\n'; } |
	timeout -k 10 $T ./blackbox-console > "$o" 2>&1 )
if grep -q 'longer than 2047 bytes skipped' "$o" && grep -q 'AFTER' "$o" && ! grep -q TRAP "$o"
then st=ok; else st=FAIL; fi
res ConsInterpLongLine $st "$(tr '\n' ' ' < "$o" | cut -c1-70)"
echo "== итого ($TAG): ok=$OKN FAIL=$FAILN SKIP=$SKIPN"
if [ $FAILN = 0 ]; then echo "ВСЁ ok"; exit 0; fi
echo "ЕСТЬ FAIL (--keep сохранит вывод в $TMP)"; exit 1
