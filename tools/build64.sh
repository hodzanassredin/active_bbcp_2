#!/bin/sh
# Сборка 64-битного (amd64) BlackBox для Linux способом снимка Ивана.
#
#   tools/build64.sh [Подсистема ...]     # по умолчанию все из DEFAULT_SUBSYSTEMS
#   tools/build64.sh --clean             # сначала стереть .ocf/.osf установки
#   tools/build64.sh --console-only      # не линковать GUI и не копировать Rsrc
#   tools/build64.sh --no-help           # не собирать .odc справки (tools/gui-world.sh)
#   tools/build64.sh --kernel std|active # ядро: std (по умолчанию) -> .work/BB64LIN,
#                                        # active -> .work/BB64LIN-active (ADR 0070)
#
# dev0Linux запускается из корня репозитория; DevLibrarian.EnableDevLib
# выбирает <Sub>/Mod64 (приоритет), иначе <Sub>/Mod, и пишет Code/Sym в
# каталог установки (.work/BB64LIN по умолчанию). Для ядра active цепочка
# вариантов — Mod64Active, Mod64, Mod (фильтр "Mod64Active:Mod64", env.sh). CompileSubs компилирует
# подсистемы в порядке списка и сам разрешает зависимости между ними.
set -e
. "$(dirname "$0")/env.sh"

clean=0; gui=1; help=1; subs=""; given=""
for a in "$@"; do
	case "$a" in
		--clean) clean=1;;
		--console-only) gui=0;;
		--no-help) help=0;;
		-*) echo "build64: неизвестный ключ $a" >&2; exit 2;;
		*) subs="$subs $a"; given=1;;
	esac
done
[ -z "$subs" ] && subs="$DEFAULT_SUBSYSTEMS"

[ -x "$DEV0" ] || { echo "build64: нет $DEV0" >&2; exit 2; }
clean_host_temp
mkdir -p "$INSTALL"
# Полная сборка (без списка подсистем в аргументах) всегда начинает с чистой
# установки: старые .ocf/.osf подсистем, которых это ядро не видит (Actor и др. у
# std), иначе остались бы на диске и давали ложный зелёный (ADR 0070).
[ -z "$given" ] && clean=1
if [ "$clean" -eq 1 ]; then
	echo "build64: стираю .ocf/.osf в $INSTALL"
	find "$INSTALL" \( -name '*.ocf' -o -name '*.osf' \) -delete
fi

LOG="${TMPDIR:-/tmp}/build64-$$.log"
trap 'rm -f "$LOG" "$LOG.cmd"' EXIT

echo "build64: компиляция подсистем:$subs"
{
	echo 'DevCompiler64.InitLogMarks'
	echo "DevLibrarian.EnableDevLib('$INSTALL', '$MOD64_FILTER')"
	# Один вызов на все подсистемы: CompileSubs сам ставит модули в порядке импортов
	# между перечисленными подсистемами. Перечень модулей подсистемы — <Sub>/Mod
	# плюс каталоги цепочки *Active (Mod64Active, ModActive), ADR 0070; у std
	# каталогов active нет, и Async, Actor, Kv, ... для него пусты.
	echo "DevCompiler64.CompileSubs @Lin $subs"
	echo 'DevLibrarian.DisableDevLib'
} > "$LOG.cmd"
# BB_COMPILE_TIME из окружения — фиксированная метка времени в .ocf (сравнение миров побайтно).
if ! "$BB/dev0Linux" ${BB_COMPILE_TIME:+"--BB_COMPILE_TIME=$BB_COMPILE_TIME"} < "$LOG.cmd" > "$LOG" 2>&1; then
	echo "build64: dev0Linux завершился с ошибкой, лог: $LOG" >&2
	tail -20 "$LOG" >&2; cp "$LOG" /tmp/build64-fail.log; exit 1
fi
COMPILE_ERR='~TRAP|[0-9]+ error[s]? detected|error detected|error:|syntax error|compilation failed|not found|undeclared|undefined| missing$'
if grep -qE "$COMPILE_ERR" "$LOG"; then
	echo "build64: в журнале компиляции есть ошибки:" >&2
	grep -nE "$COMPILE_ERR" "$LOG" | head -20 >&2
	cp "$LOG" /tmp/build64-fail.log; exit 1
fi
echo "build64: компиляция завершена"

# Линковка. Последний модуль списка — точка входа.
link() {
	name="$1"; shift
	echo "build64: линкую $name"
	if ! printf '%s\n' "DevLibrarian.EnableDevLib('$INSTALL', '$MOD64_FILTER')" \
		"DevLinker1.LinkElfExe64 '$INSTALL/$name' := $*" \
		'DevLibrarian.DisableDevLib' | (cd "$BB" && "$DEV0" > "$LOG.link" 2>&1); then
		echo "build64: линковка $name не удалась:" >&2
		cat "$LOG.link" >&2; exit 1
	fi
	grep -q '^ok$' "$LOG.link" || { echo "build64: линковка $name: $(cat "$LOG.link")" >&2; exit 1; }
	chmod +x "$INSTALL/$name"
}
link blackbox-console 'Kernel+ LinKernel Files LinFiles StdLoader LinIntInit'
if [ "$gui" -eq 1 ]; then
	link blackbox 'Kernel+ LinKernel Files LinFiles StdLoader LinLoader'
fi

# Rsrc/Docu: нужны GUI и документации; для консоли не обязательны.
if [ "$gui" -eq 1 ]; then
	echo "build64: копирую Rsrc и Docu в $INSTALL"
	for sub in System Std Cons Text Fig Form Dev Comm Obx Xhtml Sql Paket Lin Win; do
		[ -d "$BB/$sub/Rsrc" ] || continue
		mkdir -p "$INSTALL/$sub"
		cp -a "$BB/$sub/Rsrc/." "$INSTALL/$sub/Rsrc/"
	done
	for d in Docu Obx/Docu Demo/Docu Lin/Docu Unit/Docu Cas/Docu Crypto/Docu Actor/Docu Raft/Docu Web/Docu; do
		[ -d "$BB/$d" ] || continue
		mkdir -p "$INSTALL/$d"
		cp -a "$BB/$d/." "$INSTALL/$d/"
	done
fi

# Справка в окне: .md и .cp становятся .odc с разметкой и ссылками.
# Шаг отдельный: он зовёт dev0Linux ещё раз и нужен только собранному Obx.
if [ "$gui" -eq 1 ] && [ "$help" -eq 1 ]; then
	if [ -d "$INSTALL/Obx/Code" ]; then
		"$BB/tools/gui-world.sh"
	else
		echo "build64: Obx не собран — .odc справки не строю"
	fi
fi

echo "build64: готово"
echo "  консоль: $INSTALL/blackbox-console"
[ "$gui" -eq 1 ] && echo "  GUI:     $INSTALL/blackbox"
echo "  запуск:  tools/run64.sh${BB_KERNEL:+ --kernel $BB_KERNEL}"
