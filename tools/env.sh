# Общие пути стенда active2 (снимок Ивана: .cp, dev0Linux, GTK4).
#   . tools/env.sh
#
# BB      — корень репозитория.
# INSTALL — каталог установки/сборки (Code/Sym и исполняемые файлы).
#           По умолчанию active_bb/.work/BB64LIN; переопределяется BB64INSTALL.
# INTERP  — консольный 64-битный BlackBox (blackbox-console).
# DEV0    — 32-битный bootstrap с компиляторами (dev0Linux).

BB="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
DEV0="$BB/dev0Linux"

# Ядро (ADR 0070): std — оригинальное (апстрим + fixes), active — наше.
# Выбор: ключ --kernel std|active у tools/build64.sh, build32.sh, test.sh,
# test32.sh, run64.sh (--active) или переменная BB_KERNEL; по умолчанию std.
# set_kernel задаёт:
#   INSTALL      — установка amd64: .work/BB64LIN (std) | .work/BB64LIN-active;
#   BB32DIR      — установка i386: build/BB32LIN | build/BB32LIN-active;
#   MOD_FILTER   — цепочка каталогов-вариантов i386 для DevLibrarian.EnableDevLib
#                  ("Mod" | "ModActive:Mod");
#   MOD64_FILTER — то же для amd64 ("Mod64" | "Mod64Active:ModActive:Mod64");
#   MOD64P_FILTER — фильтр переносимых модулей Mod64 при компиляции в i386
#                  ("Mod64" | "Mod64Active:Mod64").
# BB64INSTALL и BB32INSTALL по-прежнему перекрывают каталоги установки.
ACTIVE_MOD_FILTER=ModActive:Mod
# ModActive в цепочке amd64: переносимые модули только для active (Tasks, Poller,
# Pace, ...) лежат в <Sub>/ModActive; одноимённый файл Mod64 без пары в
# Mod64Active они бы заслонили (охраняет tools/test-kernel-variants.sh).
ACTIVE_MOD64_FILTER=Mod64Active:ModActive:Mod64
set_kernel() {
	case "$1" in
		std) BB_KERNEL=std; MOD_FILTER=Mod; MOD64_FILTER=Mod64; MOD64P_FILTER=Mod64
			INSTALL="${BB64INSTALL:-$BB/.work/BB64LIN}"; BB32DIR="$BB/build/BB32LIN";;
		active) BB_KERNEL=active; MOD_FILTER=$ACTIVE_MOD_FILTER; MOD64_FILTER=$ACTIVE_MOD64_FILTER; MOD64P_FILTER=Mod64Active:Mod64
			INSTALL="${BB64INSTALL:-$BB/.work/BB64LIN-active}"; BB32DIR="$BB/build/BB32LIN-active";;
		*) echo "$(basename "$0"): --kernel: ожидается std или active, получено '$1'" >&2; exit 2;;
	esac
	INTERP="$INSTALL/blackbox-console"
	export BB_KERNEL
}
# Сценарии на задачах и акторах ставят BB_KERNEL_DEFAULT=active до подключения
# env.sh и зовут need_active: без явного выбора берут active, а явный
# `--kernel std` отклоняют с подсказкой.
set_kernel "${BB_KERNEL:-${BB_KERNEL_DEFAULT:-std}}"

# Ключи выбора ядра: --kernel std|active, --kernel=std|active, --active.
# env.sh подключают точкой без аргументов, поэтому позиционные параметры —
# вызывающего скрипта: ключи читаются и вырезаются здесь, и циклы разбора
# аргументов в скриптах их не видят.
_kn=$#; _kpend=0
while [ "$_kn" -gt 0 ]; do
	_ka="$1"; shift; _kn=$((_kn - 1))
	if [ "$_kpend" -eq 1 ]; then set_kernel "$_ka"; _kpend=0; continue; fi
	case "$_ka" in
		--kernel) _kpend=1;;
		--kernel=*) set_kernel "${_ka#--kernel=}";;
		--active) set_kernel active;;
		*) set -- "$@" "$_ka";;
	esac
done
[ "$_kpend" -eq 0 ] || { echo "$(basename "$0"): --kernel без значения" >&2; exit 2; }
unset _kn _ka _kpend

# Подсистемы, которые собираются по умолчанию (порядок как у Ивана; Cas —
# до Obx: её импортируют примеры ObxCas).
DEFAULT_SUBSYSTEMS="Lin System Std Cons Text Fig Form Dev Comm Crypto Cas Iface Obx Xhtml Sql Paket Unit Async Robust Kv Actor Raft Web Demo"

# Запуск консольного 64-битного BlackBox из каталога установки: StdLoader
# ищет <Подсистема>/Code рядом с процессом.
run64() {
	(cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
		"$INTERP" "$@")
}

# Запуск dev0Linux из корня репозитория: DevLibrarian читает <Sub>/Mod64 и
# <Sub>/Mod отсюда.
run_dev0() {
	(cd "$BB" && "$DEV0" "$@")
}

# Конвертер .cp в хосте dev0Linux пишет текст во временный файл
# /tmp/odcNNNNN (LinFiles.GetTempFileName: "odc" + пять цифр номера из
# Libc.clock()). Номер подбирается перебором, но не более 200 имён
# (LinFiles.CreateFile). После HALT/аварии временные файлы остаются в /tmp,
# и накопленный сплошной блок длиннее 200 имён запирает конверсию: файл не
# создаётся, компилятор получает пустой текст, печатает «MODULE expected» и
# CompileSubs обрывается на середине списка. Поэтому перед каждым запуском
# хоста убираем этот мусор. Живой процесс держит свой файл по дескриптору,
# так что удаление ему не мешает.
clean_host_temp() {
	[ -d /tmp ] || return 0
	n=$(find /tmp -maxdepth 1 -type f -name 'odc[0-9][0-9][0-9][0-9][0-9]' 2>/dev/null | wc -l)
	[ "$n" -gt 0 ] || return 0
	find /tmp -maxdepth 1 -type f -name 'odc[0-9][0-9][0-9][0-9][0-9]' -delete 2>/dev/null || true
	echo "env: убрано $n временных файлов BlackBox в /tmp" >&2
}

# Цепочка каталогов-вариантов ("Mod64Active:Mod64") понятна только DevLibrarian
# из Dev/Mod/Librarian.cp после правки ADR 0070; упакованный в dev0Linux — старый
# и читает "Mod64Active:Mod64" как имя одного каталога, молча берёт исходники
# std (проба и сверка ядер тогда ложно красные или зелёные). Поэтому для
# active нужен свежий Dev/Code: tools/bootstrap.sh.
require_chain_librarian() {
	if [ ! -f "$BB/Dev/Code/Librarian.ocf" ] || [ "$BB/Dev/Mod/Librarian.cp" -nt "$BB/Dev/Code/Librarian.ocf" ]; then
		echo "$(basename "$0"): Dev/Code устарел для цепочки вариантов ядра — выполните tools/bootstrap.sh" >&2
		exit 2
	fi
}
# Компилятор i386 для tools/go64.sh, unit.sh, test.sh — dev0Linux, а файл на
# диске Dev/Code/*.ocf заслоняет упакованный в нём. После правки Dev/Mod/*.cp
# (например DevCPS, А27) старый Dev/Code молча компилирует тесты прежним
# алгоритмом: Dev_devRealLit.TestLongDigits падал так на main. Упакованный
# dev0Linux тоже может быть старше исходников, поэтому нет Dev/Code — тоже
# пересборка. ensure_dev_compiler пересобирает Dev/Code (tools/bootstrap.sh),
# если его нет или какой-то Dev/Mod/X.cp новее Dev/Code/X.ocf.
dev_compiler_stale() {
	[ -d "$BB/Dev/Code" ] || return 0
	for _s in "$BB"/Dev/Mod/*.cp; do
		_o="$BB/Dev/Code/$(basename "$_s" .cp).ocf"
		[ -f "$_o" ] || continue
		[ "$_s" -nt "$_o" ] && return 0
	done
	return 1
}
ensure_dev_compiler() {
	[ -z "${BB_RUN_ONLY:-}" ] || return 0
	dev_compiler_stale || return 0
	echo "$(basename "$0"): Dev/Code старше Dev/Mod — пересборка компилятора (tools/bootstrap.sh)" >&2
	"$BB/tools/bootstrap.sh" >&2 || { echo "$(basename "$0"): tools/bootstrap.sh не удался" >&2; exit 2; }
}
# BB_RUN_ONLY=1 — хост без dev0Linux (macOS, tools/test-win64.sh --run-only): компилятор не нужен.
if [ "$BB_KERNEL" = active ] && [ -z "${BB_RUN_ONLY:-}" ]; then require_chain_librarian; fi
need_active() {
	if [ "$BB_KERNEL" != active ]; then
		echo "$(basename "$0"): задачи, акторы и примеры на них собираются только ядром active — запустите с --active (или --kernel active)" >&2
		exit 2
	fi
}

# Вторая версия модуля с тем же именем (горячая замена, ADR 0115). Токен B=A в
# списке модулей для компиляции: исходник B (<Sub>/Mod*/<Rest>.cp по имени B)
# объявляет MODULE A. Компилятор кладёт код по имени модуля, то есть в файл A;
# compile_alt переносит его в файл кода B (<install>/<Sub>/Code/<Rest B>.ocf,
# StdLoader.ThisModAs грузит его оттуда) и компилирует A заново, возвращая
# файлы кода и символов A. Звать после основной компиляции (импорты B готовы).
#   alt_plain <модули...>   — список без токенов B=A
#   compile_alt <DevCompiler|DevCompiler64> <install> <фильтр> <модули...>
alt_plain() {
	for _t; do case "$_t" in *=*) ;; *) printf '%s ' "$_t";; esac; done
}
ocf_of() { # <install> <модуль> -> путь файла кода
	printf '%s\n' "$2" | sed -E "s#^([A-Z]*[^A-Z]+)(.*)\$#$1/\\1/Code/\\2.ocf#"
}
compile_alt() {
	_cc="$1"; _ins="$2"; _flt="$3"; shift 3
	for _t; do
		case "$_t" in *=*) ;; *) continue;; esac
		_b="${_t%%=*}"; _a="${_t#*=}"
		for _m in "$_b" "$_a"; do
			clean_host_temp
			_o=$(printf "$_cc.InitLogMarks\nDevLibrarian.EnableDevLib('$_ins', '$_flt')\n$_cc.CompileThis $_m\nDevLibrarian.DisableDevLib\n" \
				| (cd "$BB" && "$DEV0") 2>&1) || {
				echo "compile_alt: $_m: dev0Linux завершился с ошибкой" >&2; printf '%s\n' "$_o" | tail -20 >&2; return 1; }
			if printf '%s\n' "$_o" | grep -qE 'error:|not found|~TRAP|[0-9]+ error[s]? detected|one error'; then
				echo "compile_alt: ошибка компиляции $_m:" >&2; printf '%s\n' "$_o" | grep -E 'error|not found|TRAP' | head -10 >&2; return 1
			fi
			if [ "$_m" = "$_b" ]; then mv -f "$(ocf_of "$_ins" "$_a")" "$(ocf_of "$_ins" "$_b")" || return 1; fi
		done
	done
}
