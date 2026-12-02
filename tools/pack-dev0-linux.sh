#!/bin/sh
# Перепаковка загрузочного компилятора dev0Linux из исходников Dev (ADR 0051).
#
#   tools/pack-dev0-linux.sh               # бутстрап, упаковка, проверка, установка
#   tools/pack-dev0-linux.sh --no-bootstrap  # взять готовый .work/bootB
#
# dev0Linux — 32-битный ELF: слинкованное ядро i386 и приклеенные к нему
# DevPacker-ом файлы .ocf (Dev, System, Std, Text, Cons, Lin; tools/pack-dev0.py
# list dev0Linux). Компилятор и линковщик — упакованные Dev/Code/*.ocf; файл
# на диске заслоняет упакованный, поэтому tools/bootstrap.sh работает через
# Dev/Code.
#
# 1. tools/bootstrap.sh: проходы A, B, C; результат B (BB_COMPILE_TIME) — в
#    .work/bootB/Dev.
# 2. tools/pack-dev0.py repack: ядро и прочие файлы — из старого dev0Linux,
#    Dev/Code — из .work/bootB/Dev/Code. Получается dev0Linux.new.
# 3. Проход D: dev0Linux.new без Dev/Code на диске собирает Dev с той же
#    меткой; результат обязан совпасть с B побайтно (неподвижная точка:
#    упакованный компилятор — тот же, что B).
# 4. dev0Linux.new становится dev0Linux; Dev/Code — результат B.
set -e
. "$(dirname "$0")/env.sh"

boot=1
for a in "$@"; do
	case "$a" in
		--no-bootstrap) boot=0;;
		*) echo "pack-dev0-linux: неизвестный ключ $a" >&2; exit 2;;
	esac
done

[ -x "$DEV0" ] || { echo "pack-dev0-linux: нет $DEV0" >&2; exit 2; }
BASE="$BB/.work/i386"
B="$BB/.work/bootB"
D="$BB/.work/bootD"
NEW="$BB/dev0Linux.new"
LOG="$BB/.work/bootD.log"
save="$BB/.work/packsave.$$"

if [ "$boot" -eq 1 ]; then
	"$BB/tools/bootstrap.sh"
fi
[ -d "$B/Dev/Code" ] || { echo "pack-dev0-linux: нет $B/Dev/Code, нужен tools/bootstrap.sh" >&2; exit 2; }

echo "pack-dev0-linux: упаковка Dev/Code из $B"
python3 -I "$BB/tools/pack-dev0.py" repack "$DEV0" "$NEW" "Dev=$B/Dev/Code"

restore () {
	if [ -d "$save/Code" ]; then
		rm -rf "$BB/Dev/Code" "$BB/Dev/Sym"
		mkdir -p "$BB/Dev/Code" "$BB/Dev/Sym"
		cp "$save"/Code/*.ocf "$BB/Dev/Code/" 2>/dev/null || true
		cp "$save"/Sym/*.osf "$BB/Dev/Sym/" 2>/dev/null || true
	fi
	rm -rf "$save"
	rm -f "$NEW"
}
trap restore EXIT INT TERM
mkdir -p "$save/Code" "$save/Sym"
cp "$BB"/Dev/Code/*.ocf "$save/Code/" 2>/dev/null || true
cp "$BB"/Dev/Sym/*.osf "$save/Sym/" 2>/dev/null || true

echo "pack-dev0-linux: проход D (новый dev0Linux без Dev/Code, BB_COMPILE_TIME)"
rm -rf "$BB/Dev/Code" "$BB/Dev/Sym" "$D"
{
	echo 'DevCompiler.InitLogMarks'
	echo "DevLibrarian.EnableDevLib('.work/i386', 'Mod')"
	echo 'DevCompiler.CompileSubs @Lin Dev'
	echo 'DevLibrarian.DisableDevLib'
} > "$LOG.cmd"
clean_host_temp
# Запуск из корня: упакованные файлы ищутся рядом с исполняемым файлом,
# исходники — от текущего каталога; это один и тот же каталог.
( cd "$BB" && "$NEW" --BB_COMPILE_TIME="2000-01-01 00:00:00" < "$LOG.cmd" > "$LOG" 2>&1 )
if grep -qE 'error:|~TRAP|not found' "$LOG"; then
	echo "pack-dev0-linux: ошибки прохода D, см. $LOG" >&2
	grep -nE 'error:|~TRAP|not found' "$LOG" | head -10 >&2
	exit 1
fi
mkdir -p "$D"; cp -a "$BASE/Dev" "$D/"
python3 -I "$BB/tools/bootstrap-compare.py" "$B/Dev" "$D/Dev"

mv "$NEW" "$DEV0"
trap - EXIT INT TERM
rm -rf "$BB/Dev/Code" "$BB/Dev/Sym"
mkdir -p "$BB/Dev/Code" "$BB/Dev/Sym"
cp "$B"/Dev/Code/*.ocf "$BB/Dev/Code/"
cp "$B"/Dev/Sym/*.osf "$BB/Dev/Sym/"
rm -rf "$save"
echo "pack-dev0-linux: готово; D совпал с B побайтно, dev0Linux перепакован:"
sha256sum "$DEV0"
