#!/bin/sh
# Windows x64: сборка подсистем и консольные тесты Unit/Tasks под wine.
#
#   tools/test-win64.sh [--rebuild] [--build-only | --run-only]
#
# --build-only: собрать мир (шаги 1-3), wine не нужен (CI на Linux, ADR 0129);
# --run-only: только прогнать готовый мир из build/BB64WIN[-active] (macOS, CI).
#
# Ядро: --kernel std|active (env.sh; build/BB64WIN или build/BB64WIN-active). Собирает @Win-подсистемы, линкует консольный PE
# (WinIntInit), переключает подсистему PE с GUI на console (линкер
# пишет 2, правим заголовок на 3) и гоняет Unit_devMain, System_devWinTasks,
# Async_devWinWorkers, Async_devStm и Dev_devOpenArr.
# Каталог wine — .work/wine64 (WINEARCH=win64), экран пользователя не
# используется. Нет wine — тест пропускается с причиной.
set -u
. "$(dirname "$0")/env.sh"
# macOS: нет timeout (brew install coreutils даёт gtimeout).
command -v timeout >/dev/null 2>&1 || ! command -v gtimeout >/dev/null 2>&1 || timeout() { gtimeout "$@"; }

# Каталог ModWin — варианты модулей только для Windows (Gl3d: окно WGL, OpenGL, звук waveOut; ADR 0127): первым в цепочке
# active, у std его нет. В цепочках Linux ModWin не бывает, поэтому одноимённые модули Linux (SDL2, libGL) не заслоняются.
[ "$BB_KERNEL" = active ] && MOD64_FILTER="ModWin:$MOD64_FILTER"
OUT="$BB/build/BB64WIN"
[ "$BB_KERNEL" = active ] && OUT="$OUT-active"
PREFIX="$BB/.work/wine64"
WINEDEBUG=-all
export WINEDEBUG
rm -f "$OUT/bad.list"
rebuild=0; mode=all
for a in "$@"; do
	case "$a" in
		--rebuild) rebuild=1;;
		--build-only) mode=build;;
		--run-only) mode=run;;
		*) echo "test-win64: неизвестный ключ $a" >&2; exit 2;;
	esac
done

skip() {
	echo "SKIP Win64: $*"
	exit 0
}

[ "$mode" = build ] || command -v wine >/dev/null 2>&1 || skip "нет wine"
if [ "$mode" != run ]; then
[ -x "$DEV0" ] || { echo "test-win64: нет $DEV0" >&2; exit 2; }
clean_host_temp
[ -x "$INSTALL/blackbox-console" ] || { echo "test-win64: соберите сначала tools/build64.sh" >&2; exit 2; }
fi
mkdir -p "$OUT" "$PREFIX" || exit 1
export WINEPREFIX="$PREFIX" WINEARCH=win64
# Экран пользователя не используется (шапка): без DISPLAY wine не создаёт окон, и Gl3d_devWin проверяет отказ с причиной, а не
# рисует на чужом экране (первый прогон с DISPLAY=:0 уронил процесс X-ошибкой GLXCreateContext).
unset DISPLAY WAYLAND_DISPLAY

# 1. Каркас @Win. Первый прогон долгий; повторно — только с --rebuild.
#    std: Win/Mod64 + общие Mod; active: цепочка Mod64Active:ModActive:Mod64:Mod (ADR 0070, раздел «Windows»).
#    Active до обхода Win собирает AsyncWork с его импортами (до Dialog): Win/Mod64Active/AsyncWork.cp (WinAsyncWork) импортирует Tasks
#    и AsyncWork, а Async целиком обходом не собрать (в нём модули Linux). Obx в active не обходится: его Mod64Active —
#    примеры на акторах, подсистем Actor и Async в Windows-обходе нет.
if [ "$BB_KERNEL" = active ]; then
	SUBS="Win System Std Cons Text Fig Form Dev Comm Cas Iface Xhtml Sql Paket Crypto"
	PRE="DevCompiler64.CompileThis Console Kernel Services Fonts Ports Files Log Math Strings Librarian Dialog AsyncWork AsyncWinSock Poller\n"
else
	SUBS="Win System Std Cons Text Fig Form Dev Comm Cas Iface Obx Xhtml Sql Paket"
	PRE=""
fi
if [ "$mode" != run ] && { [ "$rebuild" -eq 1 ] || [ ! -f "$OUT/System/Code/Kernel.ocf" ]; }; then
	echo "test-win64: сборка каркаса @Win (ядро $BB_KERNEL, цепочка $MOD64_FILTER)"
	printf "DevCompiler64.InitLogMarks\nDevLibrarian.EnableDevLib('$OUT', '$MOD64_FILTER')\n${PRE}DevCompiler64.CompileSubs @Win $SUBS\nDevLibrarian.DisableDevLib\n" \
		| timeout 1200 "$DEV0" >"$OUT/build.log" 2>&1 || {
			echo "test-win64: сборка @Win не удалась:" >&2
			tail -30 "$OUT/build.log" >&2; exit 1; }
	grep -qE 'error:|not found|~TRAP|[0-9]+ error[s]? detected|one error' "$OUT/build.log" && {
		echo "test-win64: ошибки в журнале @Win:" >&2
		grep -nE 'error:|not found|~TRAP|[0-9]+ error|one error' "$OUT/build.log" | head -20 >&2; exit 1; }
fi

# 2. Список тестов (tools/tests-win.txt; колонка «ядро» берётся из tools/tests.txt, если модуль там есть)
#    и их компиляция: Unit, затем модули выбранного ядра.
WINLIST="$BB/tools/tests-win.txt"
kernel_of() { # модуль, колонка из tests-win.txt -> ядро
	# «active» в tests-win.txt сильнее tests.txt: Crypto в std-обходе @Win не собирается (ADR 0173), а на Linux тест есть у обоих ядер.
	[ "$2" = active ] && { echo active; return; }
	k=$(grep -v '^[[:space:]]*#' "$BB/tools/tests.txt" | awk -F'|' -v m="$1" '$1==m { print ($6=="" ? "std" : $6); f=1 } END { if (!f) print "" }')
	echo "${k:-$2}"
}
COMPILE=""; TESTS=""
while IFS='|' read -r mod marks expect deps kern; do
	case "$mod" in ''|\#*) continue;; esac
	kern=$(kernel_of "$mod" "${kern:-std}")
	[ "$kern" = active ] && [ "$BB_KERNEL" != active ] && continue
	COMPILE="$COMPILE $deps $mod"
	TESTS="$TESTS
$mod|$marks|$expect"
done < "$WINLIST"
if [ "$mode" != run ]; then
CMDS=""
for m in $(alt_plain $COMPILE); do CMDS="${CMDS}DevCompiler64.CompileThis $m\n"; done
printf "DevCompiler64.InitLogMarks\nDevLibrarian.EnableDevLib('$OUT', '$MOD64_FILTER')\nDevCompiler64.CompileSubs @Win Unit\n${CMDS}DevLibrarian.DisableDevLib\n" \
	| timeout 600 "$DEV0" >"$OUT/unit-build.log" 2>&1 || {
		echo "test-win64: компиляция тестов не удалась:" >&2
		tail -30 "$OUT/unit-build.log" >&2; exit 1; }
grep -qE 'error:|not found|~TRAP|[0-9]+ error[s]? detected|one error' "$OUT/unit-build.log" && {
	echo "test-win64: ошибки тестов:" >&2
	grep -nE 'error:|not found|~TRAP|[0-9]+ error|one error' "$OUT/unit-build.log" | head -20 >&2; exit 1; }
# Вторые версии модулей (токены B=A, ADR 0115) — после основной компиляции.
compile_alt DevCompiler64 "$OUT" "$MOD64_FILTER" $COMPILE || { echo "test-win64: вторые версии модулей не собрались" >&2; exit 1; }

# 3. Консольный PE и подсистема console.
printf "DevLibrarian.EnableDevLib('$OUT', '$MOD64_FILTER')\nDevLinker1.LinkPeExe64 '$OUT/blackbox-console.exe' := Kernel+ WinKernel Files WinFiles StdLoader WinIntInit\$\nDevLibrarian.DisableDevLib\n" \
	| timeout 300 "$DEV0" >"$OUT/link.log" 2>&1 || {
		echo "test-win64: линковка PE не удалась:" >&2; tail -20 "$OUT/link.log" >&2; exit 1; }
grep -q '^ok$' "$OUT/link.log" || { echo "test-win64: линковка: $(cat "$OUT/link.log")" >&2; exit 1; }
python3 -I - "$OUT/blackbox-console.exe" <<'PY' || exit 1
import sys
p = sys.argv[1]
d = bytearray(open(p, 'rb').read())
e = int.from_bytes(d[0x3c:0x40], 'little')
off = e + 92
if int.from_bytes(d[off:off+2], 'little') != 3:
	assert int.from_bytes(d[off:off+2], 'little') == 2, 'unexpected PE subsystem'
	d[off:off+2] = (3).to_bytes(2, 'little')
	open(p, 'wb').write(d)
PY

fi
[ "$mode" = build ] && { echo "test-win64: мир собран ($OUT)"; exit 0; }

# 4. Префикс wine и прогоны. После обновления wine первый wineboot перестраивает префикс
#    минуты (27.11.2026: 3,5 мин) — отсюда запас 600 с.
timeout 600 wineboot -u >"$OUT/wineboot.log" 2>&1 || {
	echo "test-win64: wineboot не удался:" >&2; tail -10 "$OUT/wineboot.log" >&2; exit 1; }

# Срок модуля: 180 с, но не меньше его срока в tests.txt (колонка 3): долгие модули (Obx_devTrafficCity — 63 с под wine
# без нагрузки, на Linux срок 900) на машине, где параллельно идут прогоны других копий, не упираются в общий срок (ADR 0152).
tmo_of() {
	t=$(grep -v '^[[:space:]]*#' "$BB/tools/tests.txt" | awk -F'|' -v m="$1" '$1==m && $3 ~ /^[0-9]+$/ { print $3; exit }')
	[ -n "$t" ] && [ "$t" -gt 180 ] && echo "$t" || echo 180
}

run() {
	mod="$1"; marks="$2"; expect="$3"
	out="$OUT/run-$mod.out"
	(cd "$OUT" && printf 'UnitRunner.Run %s %s quit\n' "$mod" "$marks" \
		| timeout "$(tmo_of "$mod")" wine ./blackbox-console.exe) >"$out" 2>&1
	rc=$?
	# Вердикт — по одному чтению журнала: строки итога берёт один grep, проверки — встроенный case. Прежде журнал читали три
	# отдельных grep, и дважды (q51, 09.12.2026: Crypto_devOcspAia; 08.12.2026: Actor_devVPar) модуль с кодом 0 и итогом
	# «passed N, failed 0» в том же файле получил «провал (код 0)» без причины (ADR 0181). Теперь причина пишется: код
	# процесса, код grep, нет итога.
	sum=$(grep -E '^(PASS|FAIL|EMPTY|SKIP|== Unit|System_devWinTasks:)' "$out"); g=$?
	[ -n "$sum" ] && printf '%s\n' "$sum"
	why=""
	[ $rc -ne 0 ] && why="код $rc"
	[ $g -gt 1 ] && why="$why, grep журнала: код $g"
	case "$sum" in *"== Unit: $expect, failed 0,"*) ;; *) why="$why, нет итога «$expect, failed 0»";; esac
	if [ -n "$why" ]; then
		echo "test-win64: $mod — провал (${why#, })" >&2
		tail -25 "$out" >&2; return 1
	fi
}

ok=0; bad=0
echo "$TESTS" | while IFS='|' read -r mod marks expect; do
	[ -n "$mod" ] || continue
	run "$mod" "$marks" "$expect" || { echo "BAD $mod" >>"$OUT/bad.list"; continue; }
	[ "$mod" = Unit_devMain ] && { grep -q "TestFailRu.*провал" "$OUT/run-Unit_devMain.out" || {
		echo "test-win64: кириллица в консоли испорчена" >&2; grep -a TestFailRu "$OUT/run-Unit_devMain.out" >&2; echo "BAD cyr" >>"$OUT/bad.list"; }; }
	echo "test-win64: $mod ок"
done
n=$(echo "$TESTS" | grep -c .)
if [ -s "$OUT/bad.list" ]; then echo "test-win64: ядро $BB_KERNEL — провалы:" >&2; cat "$OUT/bad.list" >&2; exit 1; fi
echo "== test-win64: ядро $BB_KERNEL, прошло $n из $n"
exit 0
