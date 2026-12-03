#!/bin/sh
# Проверка механизма вариантов ядра (ADR 0070): две установки рядом, выбор
# при сборке, сверка интерфейсов.
#
#   tools/test-kernel-variants.sh [--world 64|32|all]   # установки пересобираются всегда
#   (устаревшая установка std давала ложный результат); --rebuild принимается и ничего не меняет
#
# 1. Проба: модуль System_devVariantProbe лежит в System_dev/Mod (std) и
#    в System_dev/Mod64Active, System_dev/ModActive (active). Установка std
#    обязана выдать «variant: std», установка active — «variant: active».
#    Для 64 — .work/BB64LIN и .work/BB64LIN-active, для 32 — build/BB32LIN и
#    build/BB32LIN-active; недостающие установки собираются.
# 2. Сверка: tools/check-kernel-superset.sh зелёная на дереве как есть.
# 3. Порча: в копии дерева у Mod64Active/Kernel.cp (ModActive/Kernel.cp)
#    убирается экспорт Time — сверка обязана стать красной.
# Каждый шаг — отдельная строка PASS/FAIL; код возврата 0, если провалов нет.
set -u
. "$(dirname "$0")/env.sh"

require_chain_librarian
WORLDS=all; REBUILD=0
while [ $# -gt 0 ]; do
	case "$1" in
		--world) WORLDS="${2:-}"; shift 2;;
		--rebuild) REBUILD=1; shift;;
		*) echo "test-kernel-variants: неизвестный ключ $1" >&2; exit 2;;
	esac
done
[ "$WORLDS" = all ] && WORLDS="64 32"
bad=0
ok() { echo "PASS $1"; }
fail() { echo "FAIL $1"; bad=$((bad + 1)); }

probe() { # <мир> <ядро>
	w="$1"; k="$2"
	if [ "$w" = 64 ]; then
		inst=$(BB_KERNEL=$k; . "$BB/tools/env.sh"; echo "$INSTALL")
		if :; then
			"$BB/tools/build64.sh" --kernel "$k" --console-only --no-help >/dev/null 2>&1 || { fail "build64 $k"; return; }
		fi
		"$BB/tools/go64.sh" --kernel "$k" System_devVariantProbe >/dev/null 2>&1 || { fail "компиляция пробы 64 $k"; return; }
		out=$(echo 'System_devVariantProbe.Show' | "$BB/tools/run64.sh" --kernel "$k" 2>&1)
	else
		inst=$(BB_KERNEL=$k; . "$BB/tools/env.sh"; echo "$BB32DIR")
		if :; then
			"$BB/tools/build32.sh" --kernel "$k" >/dev/null 2>&1 || { fail "build32 $k"; return; }
		fi
		"$BB/tools/compile32.sh" --kernel "$k" System_devVariantProbe >/dev/null 2>&1 || { fail "компиляция пробы 32 $k"; return; }
		out=$(echo 'System_devVariantProbe.Show' | (cd "$inst" && LD_LIBRARY_PATH="$inst" ./blackbox-console) 2>&1)
	fi
	case "$out" in
		*"variant: $k"*) ok "проба $w/$k: variant: $k";;
		*) fail "проба $w/$k: ждали «variant: $k», получили: $out";;
	esac
}

# Правило заслонения (ADR 0070): подсистема Kprobe_dev — модуль A в Mod и его
# версия в ModActive, модуль B только в ModActive. Обход подсистемы берёт Mod плюс
# каталоги *Active цепочки: std видит A из Mod и не видит B; active — обе
# active-версии. Подсистема собирается CompileSubs, как настоящие.
subsys() { # <мир> <ядро>
	w="$1"; k="$2"
	if [ "$w" = 64 ]; then
		inst=$(BB_KERNEL=$k; . "$BB/tools/env.sh"; echo "$INSTALL:$MOD64_FILTER"); comp=DevCompiler64
	else
		inst=$(BB_KERNEL=$k; . "$BB/tools/env.sh"; echo "$BB32DIR:$MOD_FILTER"); comp=DevCompiler
	fi
	dir=${inst%%:*}; filt=${inst#*:}
	rm -f "$dir"/Kprobe_dev/Code/*.ocf "$dir"/Kprobe_dev/Sym/*.osf
	printf '%s\n' "$comp.InitLogMarks" "DevLibrarian.EnableDevLib('$dir', '$filt')" "$comp.CompileSubs @Lin Kprobe_dev" 'DevLibrarian.DisableDevLib' \
		| (cd "$BB" && "$DEV0" >/dev/null 2>&1)
	if [ "$w" = 64 ]; then run() { printf '%s\n' "$1" | "$BB/tools/run64.sh" --kernel "$k" 2>&1; }
	else run() { printf '%s\n' "$1" | (cd "$dir" && LD_LIBRARY_PATH="$dir" ./blackbox-console) 2>&1; }; fi
	a=$(run 'Kprobe_devA.Show'); b=$(run 'Kprobe_devB.Show')
	if [ "$k" = std ]; then
		case "$a" in *"Kprobe_devA: std"*) ok "подсистема $w/std: A из Mod";; *) fail "подсистема $w/std: A: $a";; esac
		case "$b" in *"not found"*|*CodeFileNotFound*) ok "подсистема $w/std: B, которого нет в Mod, не виден";; *) fail "подсистема $w/std: B виден: $b";; esac
	else
		case "$a" in *"Kprobe_devA: active"*) ok "подсистема $w/active: A заслонён версией ModActive";; *) fail "подсистема $w/active: A: $a";; esac
		case "$b" in *"only active, with Kprobe_devA: active"*) ok "подсистема $w/active: B только из ModActive виден";; *) fail "подсистема $w/active: B: $b";; esac
	fi
}

# Копия дерева (dev0Linux — копией) с испорченным Kernel.cp варианта active: верхние каталоги —
# ссылки на репозиторий, System/<Sub> — ссылки на содержимое, кроме варианта.
corrupt_root() { # <мир> -> путь
	w="$1"; sub=Mod64Active; src="$BB/System/Mod64/Kernel.cp"
	[ "$w" = 32 ] && { sub=ModActive; src="$BB/System/Mod/Kernel.cp"; }
	[ -f "$BB/System/$sub/Kernel.cp" ] && src="$BB/System/$sub/Kernel.cp"
	r=$(mktemp -d "${TMPDIR:-/tmp}/kernroot.XXXXXX")
	for e in "$BB"/* "$BB"/.[!.]*; do
		[ -e "$e" ] || continue
		n=$(basename "$e"); [ "$n" = System ] && continue
		[ "$n" = dev0Linux ] && continue
		ln -s "$e" "$r/$n"
	done
	# Корень исходников dev0Linux — каталог самого файла: нужна копия.
	cp "$BB/dev0Linux" "$r/dev0Linux"
	mkdir "$r/System" "$r/System/$sub"
	for e in "$BB"/System/*; do
		n=$(basename "$e"); [ "$n" = "$sub" ] && continue
		ln -s "$e" "$r/System/$n"
	done
	for e in "$BB"/System/"$sub"/*; do
		[ -e "$e" ] && ln -s "$e" "$r/System/$sub/$(basename "$e")"
	done
	rm -f "$r/System/$sub/Kernel.cp"
	sed 's/PROCEDURE Time\* ()/PROCEDURE Time ()/' "$src" > "$r/System/$sub/Kernel.cp"
	cmp -s "$src" "$r/System/$sub/Kernel.cp" && { rm -rf "$r"; return 1; }
	echo "$r"
}

# Охрана цепочки amd64 (Mod64Active:ModActive:Mod64): файл из <Sub>/ModActive,
# у которого есть amd64-пара в <Sub>/Mod64, обязан иметь пару и в Mod64Active,
# иначе i386-вариант заслонит amd64-вариант.
shadow=""
for f in "$BB"/*/ModActive/*.cp; do
	[ -f "$f" ] || continue
	sub=$(basename "$(dirname "$(dirname "$f")")"); n=$(basename "$f")
	if [ -f "$BB/$sub/Mod64/$n" ] && [ ! -f "$BB/$sub/Mod64Active/$n" ]; then shadow="$shadow $sub/$n"; fi
done
if [ -z "$shadow" ]; then ok "цепочка amd64: ModActive не заслоняет Mod64"
else fail "цепочка amd64: ModActive заслоняет Mod64 у:$shadow"; fi

for w in $WORLDS; do
	probe "$w" std
	probe "$w" active
	subsys "$w" std
	subsys "$w" active
	if "$BB/tools/check-kernel-superset.sh" --world "$w" >/dev/null 2>&1; then
		ok "сверка интерфейсов $w: зелёная на дереве как есть"
	else
		fail "сверка интерфейсов $w: красная на дереве как есть"
	fi
	if r=$(corrupt_root "$w"); then
		out=$("$BB/tools/check-kernel-superset.sh" --world "$w" --root "$r" 2>&1)
		case "$out" in
			*КРАСНЫЙ*"no longer"*) ok "сверка интерфейсов $w: красная при убранном экспорте Time";;
			*) fail "сверка интерфейсов $w: ждали КРАСНЫЙ и «no longer», получили: $out";;
		esac
		rm -rf "$r"
	else
		fail "порча $w: не удалось подготовить копию"
	fi
done
# Постоянное время X25519: нет ветвлений и таблиц по секрету в FieldElement и ScalarMult (tools/ct-scan.py).
if python3 "$BB/tools/ct-scan.py" --self >/dev/null && out=$(python3 "$BB/tools/ct-scan.py" 2>&1); then
	ok "ct-scan: X25519/FieldElement без ветвлений по секрету"
else
	fail "ct-scan: ${out:-самопроверка не прошла}"
fi
echo "== test-kernel-variants: провалов $bad"
[ "$bad" -eq 0 ]
