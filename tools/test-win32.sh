#!/bin/sh
# Windows i386 (32 бита): сборка консольного мира из Win/Mod и консольные тесты Unit под wine (WoW64). ADR 0153.
#
#   tools/test-win32.sh [--rebuild] [--build-only | --run-only]
#
# С ADR 0212: закреплённые Win* без COM, System_devWinPins, Comm_devFixes (CommTCP__Win) и самосборка под wine
# (компилятор i386 из мира пересобирает тот же список, .ocf сверяются с dev0Linux побайтно; BB_COMPILE_TIME постоянна).
# Ядро — только std (цепочка Mod): Tasks, Async и вариантов active для Windows i386 нет (Win/Mod64Active — x64).
# Компилятор — DevCompiler (i386) из dev0Linux, линковка — DevLinker1.LinkPeExe, мир — build/BB32WIN.
# Модуль запуска — «Kernel$+» (ядро с телом, в отличие от «Kernel+» x64): с «Kernel+» тело ядра i386 не исполняется
# до загрузчика, и процесс падает чтением по NIL в первом же вызове ядра (ADR 0153).
# Подсистема Win целиком не собирается: WinMechanisms и GUI требуют COM-компилятора (DevComCompiler, модуль COM);
# консольному миру нужны только WinApi, WinKernel, WinFiles, WinConsole, WinDates, WinRegistry, WinIntDialog, WinIntInit
# и их импорты, их даёт обход System Std Text Fig Form Unit (@Win), DevCommanders и Cons без ConsCompiler.
# Префикс wine — общий с test-win64 (.work/wine64, WINEARCH=win64): 32-битный PE идёт через WoW64. Нет wine — SKIP.
set -u
. "$(dirname "$0")/env.sh"
command -v timeout >/dev/null 2>&1 || ! command -v gtimeout >/dev/null 2>&1 || timeout() { gtimeout "$@"; }

[ "$BB_KERNEL" = std ] || { echo "SKIP Win32: ядро $BB_KERNEL — для Windows i386 есть только std"; exit 0; }
OUT="$BB/build/BB32WIN"
PREFIX="$BB/.work/wine64"
BB_COMPILE_TIME="2026-01-01 00:00:00"
WINEDEBUG=-all
export WINEDEBUG
rebuild=0; mode=all
for a in "$@"; do
	case "$a" in
		--rebuild) rebuild=1;;
		--build-only) mode=build;;
		--run-only) mode=run;;
		*) echo "test-win32: неизвестный ключ $a" >&2; exit 2;;
	esac
done
skip() { echo "SKIP Win32: $*"; exit 0; }
[ "$mode" = build ] || command -v wine >/dev/null 2>&1 || skip "нет wine"

# Тесты: <модуль>|<marks>|<ожидаемая строка итога>|<доп. модули>. Список — подмножество tools/tests-win.txt, которое переносится
# на i386 (без [ms64], Tasks и Comm).
TESTS="Unit_devMain||passed 7|Unit_devProbe Unit_devBadSetup Unit_devCyr
Dev_devOpenArr||passed 8|
Dev_devPtrInit|proc|passed 7|
System_devHooks|proc|passed 3|
System_devPins|proc|passed 3|System_devPinHold System_devPinCode System_devPinFree
System_devWinPins|proc|passed 1|
Comm_devFixes|proc|passed 1|WinNet CommStreams CommTCP CommTCP__Win
Gl3d_devAudio||passed 16|Gl3dAudioSynth"

if [ "$mode" != run ]; then
	[ -x "$DEV0" ] || { echo "test-win32: нет $DEV0" >&2; exit 2; }
	clean_host_temp
	mkdir -p "$OUT" || exit 1
	CMDS=""
	for m in $(echo "$TESTS" | awk -F'|' '{ print $4, $1 }'); do CMDS="${CMDS}DevCompiler.CompileThis $m\n"; done
	# Метка времени компиляции в .ocf — постоянная (DevCPE.CompileTime): самосборка под wine (ниже) сверяет .ocf побайтно.
	# Мир, собранный без неё (нет файла compile-time), пересобирается целиком.
	export BB_COMPILE_TIME
	if [ "$rebuild" -eq 1 ] || [ ! -f "$OUT/System/Code/Kernel.ocf" ] || [ "$(cat "$OUT/compile-time" 2>/dev/null)" != "$BB_COMPILE_TIME" ]; then
		find "$OUT" \( -name '*.ocf' -o -name '*.osf' \) -delete
		# WinApi — первым (его импортирует WinKernel, а подсистему Win целиком не обойти); из Dev нужны DevCommanders
		# (UnitRunner) и DevLibrarian (System_devHooks, ADR 0194, 0197): обход Dev останавливается на DevProfiler__Win (x64-вариант); из Cons — без ConsCompiler (ему нужен Dev целиком).
		rm -f "$OUT/compile-time"
		SUBS="DevCompiler.CompileThis WinApi WinOle\nDevCompiler.CompileSubs @Win System Std Text Fig Form\nDevCompiler.CompileThis WinKernel WinEnv WinFiles DevCommanders DevLibrarian ConsFonts ConsWindows ConsLog ConsInterp\nDevCompiler.CompileSubs @Win Unit\n"
	else
		SUBS=""
	fi
	FULL="DevCompiler.CompileThis WinApi WinOle\nDevCompiler.CompileSubs @Win System Std Text Fig Form\nDevCompiler.CompileThis WinKernel WinEnv WinFiles DevCommanders DevLibrarian ConsFonts ConsWindows ConsLog ConsInterp\nDevCompiler.CompileSubs @Win Unit\n"
	# Модули WinIntInit и её импорты (консольный цикл) обход подсистем не берёт: их никто из подсистем не импортирует.
	# Закреплённые модули хоста (Kernel.PinMod, ADR 0119), которые собирает компилятор без COM, — для System_devWinPins (ADR 0212):
	# WinMechanisms, WinPictures, WinWindows, WinBackends, WinInit импортируют COM (напрямую или через WinMechanisms) — не собираются.
	# Компилятор i386 (DevCompiler и DevCP*486) — в мире: самосборка под wine (шаг run) компилирует им тот же список.
	LIST="${FULL}DevCompiler.CompileThis WinConsole WinRegistry WinDates WinIntDialog StdTextConv WinIntInit\nDevCompiler.CompileThis WinFiles64 WinDlg WinCtl WinGui WinFonts StdMenus WinShowHook WinGdip WinPorts WinPrinters WinDialog WinCFrames\nDevCompiler.CompileThis DevMarkers DevSelectors DevCPM DevCPT DevCPS DevCPB DevCPP DevCPUnwind DevCPE DevCPH DevCPL486 DevCPC486 DevCPV486 DevCompiler\n${CMDS}"
	printf "$LIST" >"$OUT/self.cmds"
	printf "DevCompiler.InitLogMarks\nDevLibrarian.EnableDevLib('$OUT', 'Mod')\n${SUBS}DevCompiler.CompileThis WinConsole WinRegistry WinDates WinIntDialog StdTextConv WinIntInit\nDevCompiler.CompileThis WinFiles64 WinDlg WinCtl WinGui WinFonts StdMenus WinShowHook WinGdip WinPorts WinPrinters WinDialog WinCFrames\nDevCompiler.CompileThis DevMarkers DevSelectors DevCPM DevCPT DevCPS DevCPB DevCPP DevCPUnwind DevCPE DevCPH DevCPL486 DevCPC486 DevCPV486 DevCompiler\n${CMDS}DevLibrarian.DisableDevLib\n" \
		| (cd "$BB" && timeout 1200 "$DEV0") >"$OUT/build.log" 2>&1 || {
			echo "test-win32: сборка не удалась:" >&2; tail -30 "$OUT/build.log" >&2; exit 1; }
	if grep -qE 'error:|~TRAP|error[s]? detected|not found' "$OUT/build.log"; then
		echo "test-win32: ошибки сборки:" >&2
		grep -nE 'compiling|error' "$OUT/build.log" | grep -B1 error | head -20 >&2; exit 1
	fi
	echo "$BB_COMPILE_TIME" >"$OUT/compile-time"
	printf "DevLibrarian.EnableDevLib('$OUT', 'Mod')\nDevLinker1.LinkPeExe '$OUT/blackbox-console.exe' := Kernel\$+ WinKernel Files WinFiles StdLoader WinIntInit\nDevLibrarian.DisableDevLib\n" \
		| (cd "$BB" && timeout 300 "$DEV0") >"$OUT/link.log" 2>&1 || {
			echo "test-win32: линковка не удалась:" >&2; tail -20 "$OUT/link.log" >&2; exit 1; }
	grep -q '^ok$' "$OUT/link.log" || { echo "test-win32: линковка: $(cat "$OUT/link.log")" >&2; exit 1; }
	# Подсистема PE: линкер пишет GUI (2), консольному миру нужна console (3); смещение то же, что у PE32+.
	python3 -I - "$OUT/blackbox-console.exe" <<'PY' || exit 1
import sys
p = sys.argv[1]
d = bytearray(open(p, 'rb').read())
e = int.from_bytes(d[0x3c:0x40], 'little')
assert int.from_bytes(d[e + 24:e + 26], 'little') == 0x10b, 'not PE32'
off = e + 92
if int.from_bytes(d[off:off + 2], 'little') != 3:
	assert int.from_bytes(d[off:off + 2], 'little') == 2, 'unexpected PE subsystem'
	d[off:off + 2] = (3).to_bytes(2, 'little')
	open(p, 'wb').write(d)
PY
fi
[ "$mode" = build ] && { echo "test-win32: мир собран ($OUT)"; exit 0; }

mkdir -p "$PREFIX"
export WINEPREFIX="$PREFIX" WINEARCH=win64
unset DISPLAY WAYLAND_DISPLAY
timeout 600 wineboot -u >"$OUT/wineboot.log" 2>&1 || {
	echo "test-win32: wineboot не удался:" >&2; tail -10 "$OUT/wineboot.log" >&2; exit 1; }

rm -f "$OUT/bad.list"
echo "$TESTS" | while IFS='|' read -r mod marks expect deps; do
	[ -n "$mod" ] || continue
	out="$OUT/run-$mod.out"
	(cd "$OUT" && printf 'UnitRunner.Run %s %s quit\n' "$mod" "$marks" | timeout 180 wine ./blackbox-console.exe) >"$out" 2>&1
	rc=$?
	grep -aE '^(PASS|FAIL|EMPTY|SKIP|== Unit)' "$out" || true
	if [ $rc -ne 0 ] || ! grep -q 'failed 0,' "$out" || ! grep -q "$expect" "$out"; then
		echo "test-win32: $mod — провал (код $rc)" >&2; tail -25 "$out" >&2; echo "BAD $mod" >>"$OUT/bad.list"
	fi
	[ "$mod" = Unit_devMain ] && { grep -aq "TestFailRu.*провал" "$out" || {
		echo "test-win32: кириллица в консоли испорчена" >&2; grep -a TestFailRu "$out" >&2; echo "BAD cyr" >>"$OUT/bad.list"; }; }
done
# Самосборка (ADR 0212): компилятор i386 из мира под wine компилирует тот же список модулей, что dev0Linux, в копию мира
# (исходники — ссылками на */Mod); каждый .ocf и .osf копии совпадает с собранным на Linux побайтно (метка времени постоянна).
SELF="$OUT-self"
rm -rf "$SELF"; mkdir -p "$SELF"
(cd "$OUT" && find . -name Code -o -name Sym | sed 's|^\./||' | while read -r d; do mkdir -p "$SELF/$d"; done)
cp "$OUT/blackbox-console.exe" "$SELF/"
for d in "$BB"/*/Mod; do sub=$(basename "$(dirname "$d")"); mkdir -p "$SELF/$sub"; ln -s "$d" "$SELF/$sub/Mod"; done
(cd "$OUT" && find . -name '*.ocf' -o -name '*.osf') | while read -r f; do cp "$OUT/$f" "$SELF/$f"; done
# Копии мира нужны компилятору для запуска; сверяются только файлы, которые он записал (новее self.stamp).
touch "$SELF/self.stamp"; sleep 1
(cd "$SELF" && { cat "$OUT/self.cmds"; printf 'Kernel.Quit(0)\n'; } | BB_COMPILE_TIME="$BB_COMPILE_TIME" timeout 900 wine ./blackbox-console.exe) >"$OUT/self.log" 2>&1
rc=$?
nself=$(find "$SELF" -name '*.ocf' -newer "$SELF/self.stamp" | wc -l)
bad=0
for f in $(cd "$SELF" && find . \( -name '*.ocf' -o -name '*.osf' \) -newer self.stamp); do
	cmp -s "$SELF/$f" "$OUT/$f" || { echo "test-win32: самосборка: $f отличается от собранного dev0Linux" >&2; bad=1; }
done
if [ $rc -ne 0 ] || grep -aqE 'error|not found|TRAP' "$OUT/self.log" || [ "$nself" -lt 100 ]; then
	echo "test-win32: самосборка под wine не удалась (код $rc, модулей $nself)" >&2; grep -aE 'error|not found|TRAP' "$OUT/self.log" | head -10 >&2; bad=1
fi
[ $bad -eq 0 ] && echo "== test-win32: самосборка под wine: $nself модулей совпали с dev0Linux" || echo "BAD selfbuild" >>"$OUT/bad.list"
n=$(echo "$TESTS" | grep -c .)
if [ -s "$OUT/bad.list" ]; then echo "test-win32: провалы:" >&2; cat "$OUT/bad.list" >&2; exit 1; fi
echo "== test-win32: прошло $n из $n"
exit 0
