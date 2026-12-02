#!/bin/sh
# Сверка интерфейсов ядер: Kernel и LinKernel варианта active — надмножество
# std с теми же отпечатками (ADR 0070).
#
#   tools/check-kernel-superset.sh [--world 64|32|win] [--root КАТАЛОГ]
#
# Способ. Компилятор сам сверяет новый символьный файл со старым: отпечаток
# (fingerprint) каждого экспортируемого объекта хранится в .osf, а при
# перекомпиляции модуля поверх готового .osf он печатает «is no longer in
# symbol file» (экспорт пропал), «is redefined» / «is redefined internally»
# (отпечаток изменился) и «is new in symbol file» (экспорт добавлен). Скрипт
# копирует установку std во временный каталог, компилирует туда Kernel и
# LinKernel (WinKernel для --world win) из вариантов active (цепочка Mod64Active:ModActive:Mod64 для amd64,
# ModActive:Mod для i386 — те же фильтры, что у сборки active) и читает журнал:
# красный, если есть «no longer» или «redefined»; «new» допустимо — это
# расширение интерфейса. Пока Mod*Active/Kernel.cp нет, цепочка берёт Mod64 или
# Mod, то есть ядра одинаковы, и сверка зелёная без единой строки замечаний.
#
# Нужна установка std: .work/BB64LIN (tools/build64.sh), build/BB32LIN
# (tools/build32.sh) для --world 32 или build/BB64WIN (tools/test-win64.sh) для --world win:
# там сверяются Kernel и WinKernel (цепочка та же, что у amd64). Свой каталог установки std — BB64INSTALL /
# BB32INSTALL; ключ --kernel не действует: сверка всегда std против active. --root — корень дерева исходников вместо репозитория (проба
# с испорченной копией: tools/test-kernel-variants.sh).
set -eu
BB_KERNEL=std; export BB_KERNEL
. "$(dirname "$0")/env.sh"
set_kernel std
require_chain_librarian

WORLD=64; ROOT="$BB"
while [ $# -gt 0 ]; do
	case "$1" in
		--world) WORLD="${2:-}"; shift 2;;
		--root) ROOT="$(cd "${2:-}" && pwd)"; shift 2;;
		*) echo "check-kernel-superset: неизвестный ключ $1" >&2; exit 2;;
	esac
done
case "$WORLD" in
	64) STD="$INSTALL"; FILTER="$ACTIVE_MOD64_FILTER"; COMP=DevCompiler64; PLAT=LinKernel;;
	32) STD="${BB32INSTALL:-$BB32DIR}"; FILTER="$ACTIVE_MOD_FILTER"; COMP=DevCompiler; PLAT=LinKernel;;
	win) STD="${BBWININSTALL:-$BB/build/BB64WIN}"; FILTER="$ACTIVE_MOD64_FILTER"; COMP=DevCompiler64; PLAT=WinKernel;;
	*) echo "check-kernel-superset: --world 64, 32 или win" >&2; exit 2;;
esac
if [ "$WORLD" = win ]; then have="$STD/System/Code/Kernel.ocf"; else have="$STD/blackbox-console"; fi
[ -e "$have" ] || { echo "check-kernel-superset: нет установки std $STD" >&2; exit 2; }
[ -x "$DEV0" ] || { echo "check-kernel-superset: нет $DEV0" >&2; exit 2; }
clean_host_temp
# Корень исходников — каталог исполняемого файла, а не текущий: для --root
# нужен свой dev0Linux внутри корня (копия или жёсткая ссылка).
[ "$ROOT" = "$BB" ] || DEV0="$ROOT/dev0Linux"
[ -x "$DEV0" ] || { echo "check-kernel-superset: нет $DEV0 в --root" >&2; exit 2; }

S=$(mktemp -d "${TMPDIR:-/tmp}/kernsup.XXXXXX")
trap 'rm -rf "$S"' EXIT
cp -a "$STD/." "$S/"
{
	echo "$COMP.InitLogMarks"
	echo "DevLibrarian.EnableDevLib('$S', '$FILTER')"
	echo "$COMP.CompileThis Kernel"
	echo "$COMP.CompileThis $PLAT"
	echo 'DevLibrarian.DisableDevLib'
} > "$S/cmd"
if ! (cd "$ROOT" && "$DEV0" < "$S/cmd" > "$S/log" 2>&1); then
	echo "check-kernel-superset: dev0Linux завершился с ошибкой:" >&2; tail -20 "$S/log" >&2; exit 1
fi
if grep -qE 'error|~TRAP|not found' "$S/log"; then
	echo "check-kernel-superset: ядро active не компилируется поверх std:" >&2
	grep -nE 'error|~TRAP|not found' "$S/log" | head -20 >&2; exit 1
fi
# Допустимое исключение — Platform (ADR 0070): расширяемая запись, которую
# наследуют только модули платформы (LinKernel, WinKernel); active добавляет ей
# методы (память стека, контекст Try, ...), и отпечаток типа меняется. Модуль
# платформы идёт в паре с ядром своего варианта, поэтому на совместимость
# клиентов это не влияет. Список — KERNEL_SUPERSET_ALLOW.
allow="${KERNEL_SUPERSET_ALLOW:-Platform}"
bad=$(grep -E 'no longer|redefined|inconsistent|InconsistentImport' "$S/log" | while read -r l; do
	n=${l%% is *}; n=${n# }; n=${n# }
	case " $allow " in *" $n "*) case "$l" in *redefined*) continue;; esac;; esac
	echo "$l"
done || true)
if [ -n "$bad" ]; then
	echo "check-kernel-superset: КРАСНЫЙ — интерфейс active не надмножество std:" >&2
	cat "$S/log" >&2; exit 1
fi
new=$(grep -c 'new in symbol file\|is new' "$S/log" || true)
echo "check-kernel-superset: ok (мир $WORLD, цепочка $FILTER; новых экспортов: $new)"
