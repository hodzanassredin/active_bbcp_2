#!/bin/sh
# tools/fix-examples-win.sh — проверка Windows x64 под wine: DemoFixCFloatWin (А12, вещественные аргументы [ms64]).
#
# Использование (из любого места; сценарий сам переходит в корень репозитория):
#   tools/fix-examples-win.sh            собрать консоль x64 (tools/build64.sh), PE-приложение, запустить под wine
#   tools/fix-examples-win.sh --no-build не пересобирать консоль, взять консоль установки ядра
#   --kernel std|active (или --active): ядро и цепочка поиска исходников ($MOD64_FILTER из tools/env.sh:
#   std — Mod64, active — Mod64Active:ModActive:Mod64; ADR 0070, раздел «Windows»)
#
# Шаги: 1) консоль Linux из исходников ветки (с текущим генератором DevCPCamd64) — tools/build64.sh;
# 2) рабочий каталог .work/win/ws: копия .work/BB64LIN (код компилятора) и ссылки на исходники подсистем;
# 3) консоль компилирует модули Windows (Kernel WinKernel ... DemoFixCFloatWin) в .work/win/out и
#    линкует DevLinker1.LinkPeExe64 test.exe; 4) wine запускает test.exe со своим префиксом .work/wineprefix,
#    без окон (WINEDEBUG=-all, консольное приложение, графика не нужна). По окончании — wineserver -k префикса.
# Код выхода 0 только если exe собран и вывод заканчивается "all ok" без FAILED.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT" || exit 2
. "$ROOT/tools/env.sh"
if [ "${1:-}" != --no-build ]; then tools/iso.sh tools/build64.sh --kernel "$BB_KERNEL" --no-help >/dev/null 2>&1 || { echo "tools/build64.sh красный"; exit 1; }; fi
[ -x "$INSTALL/blackbox-console" ] || { echo "нет $INSTALL/blackbox-console"; exit 1; }
WORK="$ROOT/.work/win"
rm -rf "$WORK/ws" "$WORK/out"; mkdir -p "$WORK/out"
cp -a "$INSTALL" "$WORK/ws"
for d in "$ROOT"/*/; do
	n=$(basename "$d"); ls -d "$d"/Mod* >/dev/null 2>&1 || continue
	mkdir -p "$WORK/ws/$n"
	for m in Mod Mod64 ModActive Mod64Active Rsrc; do
		[ -e "$d/$m" ] && { rm -f "$WORK/ws/$n/$m"; ln -s "$d/$m" "$WORK/ws/$n/$m"; }
	done
done
OUT="$WORK/out"
printf "DevCompiler64.InitLogMarks\nDevLibrarian.EnableDevLib('%s', '%s');\nDevCompiler64.CompileThis Kernel WinApi WinOle WinNtdll WinTrace WinKernel DemoFixCFloatWinUcrt DemoFixCFloatWinCrt DemoFixCFloatWin\nDevLinker1.LinkPeExe64 '%s/test.exe' := Kernel+ WinKernel DemoFixCFloatWin\$ ~\n" "$OUT" "$MOD64_FILTER" "$OUT" |
	( cd "$WORK/ws" && timeout -k 10 300 ./blackbox-console ) > "$WORK/build.log" 2>&1
if grep -qi 'error\|err \|failed\|not found' "$WORK/build.log" || [ ! -f "$OUT/test.exe" ]; then
	cat "$WORK/build.log"; echo "ошибки компиляции или линковки Windows-примера"; exit 1
fi
export WINEPREFIX="$WORK/../wineprefix" WINEDEBUG=-all WINEARCH=win64
timeout -k 10 120 wine "$OUT/test.exe" > "$WORK/run.out" 2>&1; rc=$?
wineserver -k 2>/dev/null
cat "$WORK/run.out"; echo
echo "код выхода $rc"
if [ $rc = 0 ] && tail -c 20 "$WORK/run.out" | grep -q 'all ok' && ! grep -q 'FAILED\|TRAP' "$WORK/run.out"; then echo "ВСЁ ok"; exit 0; fi
echo "FAIL"; exit 1
