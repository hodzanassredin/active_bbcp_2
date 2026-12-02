#!/bin/bash
# Кластер муравьёв (Actor_devVAntsNet): муравьи — виртуальные акторы
# ActorVGrain на узлах ActorVNet по TCP, ход через границу полосы поля —
# письмо между узлами. Узлы — процессы blackbox-console в своём сетевом
# пространстве (как tools/test-vcluster.sh).
#
#   tools/test-vants-net.sh                       # 3 узла, 30000 муравьёв, 600 ходов
#   tools/test-vants-net.sh --nodes 1             # тот же прогон на одном узле (без писем)
#   tools/test-vants-net.sh --nodes 2 --ants 100000 --rounds 300 --side 1024
#   tools/test-vants-net.sh --mut 0               # порча: ушедший муравей не доходит (ожидается FAIL)
#   tools/test-vants-net.sh --mut 1               # порча: ушедший остаётся живым (ожидается FAIL)
#   tools/test-vants-net.sh --keep
#   tools/test-vants-net.sh --fail                # зоны-корзины, снимки на каждом проходе, без потери узла
#   tools/test-vants-net.sh --fail --kill 2       # узел N2 убивают (kill -9) на трети прогона: муравьи
#                                                 # поднимаются на выживших из общего каталога снимков
#   tools/test-vants-net.sh --fail --kill 2 --mut 2   # порча: снимки погибшего не поднимаются (FAIL)
#   tools/test-vants-net.sh --fail --kill 2 --mut 3   # порча: Arrive и Go не проверяются (FAIL)
#   tools/test-vants-net.sh --fail --kill 2 --detect-ms 600   # то же без файла: отказ находит детектор (сердцебиение
#                                                 # письмами, приговор решающего, вынос; ADR 0063, measurements §38)
#   tools/test-vants-net.sh --fail --stop 2 --stop-ms 250 --detect-ms 600    # SIGSTOP короче порога: ничего не происходит
#   tools/test-vants-net.sh --fail --stop 2 --stop-ms 2000 --detect-ms 600   # длиннее: узел исключён и сам останавливается
#   ... --kill 2 --detect-ms 600 --mut 4          # порча: детектор не объявляет (FAIL: восстановления нет)
#   ... --stop 2 --stop-ms 2000 --detect-ms 600 --mut 5   # порча: исключённый узел вынос игнорирует (FAIL)
#   tools/test-vants-net.sh --mixed               # узел N1 — i386 (build/BB32LIN); с --fail и --kill — тоже
#
# С --fail (docs/measurements.md §37): живых муравьёв после восстановления ровно ANTS, каждый номер
# один раз (номера узлов сводятся в файл и сверяются с 0..ANTS-1), у каждого ходов ровно ROUNDS;
# выполнено ходов не меньше ANTS*ROUNDS («хотя бы раз»: ходы погибшего после последнего снимка
# сделаны заново); вне зоны своего узла никого. Время восстановления — от kill до последнего
# «recovered» выжившего.
# Инвариант: муравьёв живых ровно ANTS (каждый номер один раз: сумма номеров),
# ходов ANTS*ROUNDS и по счётчикам узлов, и по сумме ходов живых муравьёв;
# отправлено писем Arrive = принято; отказов нет; никто не вне полосы своего
# узла; выделений на горячем пути (проходы Pass) нет. Печатает ходов/с
# кластера и писем между узлами в секунду.
# Перед прогоном — tools/build64.sh.
set -u
# Задачи и акторы — только на ядре active (ADR 0070): оно по умолчанию.
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

NODES=3; ANTS=30000; ROUNDS=600; SIDE=512; MUT=-1; KEEP=0; BASE=7500
FAIL=0; SNAP=1; KILL=-1; KILLPCT=35; MIXED=0; ZK=8; DETECT=0; STOP=-1; STOPMS=0
while [ $# -gt 0 ]; do
	case "$1" in
		--nodes) NODES=$2; shift 2;;
		--ants) ANTS=$2; shift 2;;
		--rounds) ROUNDS=$2; shift 2;;
		--side) SIDE=$2; shift 2;;
		--mut) MUT=$2; shift 2;;
		--fail) FAIL=1; shift;;
		--kill) KILL=$2; FAIL=1; shift 2;;
		--kill-at) KILLPCT=$2; shift 2;;
		--detect-ms) DETECT=$2; shift 2;;
		--stop) STOP=$2; FAIL=1; shift 2;;
		--stop-ms) STOPMS=$2; shift 2;;
		--zk) ZK=$2; shift 2;;
		--snap) SNAP=$2; shift 2;;
		--mixed) MIXED=1; shift;;
		--keep) KEEP=1; shift;;
		*) echo "test-vants-net: неизвестный ключ $1" >&2; exit 2;;
	esac
done
# по умолчанию с --fail: меньше муравьёв — снимок на каждом проходе дорог
if [ "$FAIL" = 1 ] && [ "$ANTS" = 30000 ] && [ "$ROUNDS" = 600 ]; then ANTS=3000; ROUNDS=2000; fi

if [ "$STOP" -ge 0 ] && { [ "$DETECT" -le 0 ] || [ "$STOPMS" -le 0 ] || [ "$KILL" -ge 0 ]; }; then
	echo "test-vants-net: --stop требует --stop-ms и --detect-ms и не сочетается с --kill" >&2; exit 2
fi
# STOPLONG: пауза длиннее порога — узел должен быть исключён и остановлен выносом
STOPLONG=0; [ "$STOP" -ge 0 ] && [ "$STOPMS" -gt "$DETECT" ] && STOPLONG=1

if [ -z "${VA_IN_NS:-}" ]; then
	exec unshare -rn env VA_IN_NS=1 "$0" --nodes "$NODES" --ants "$ANTS" --rounds "$ROUNDS" --side "$SIDE" \
		--mut "$MUT" --kill-at "$KILLPCT" --detect-ms "$DETECT" --zk "$ZK" --snap "$SNAP" --stop "$STOP" --stop-ms "$STOPMS" \
		$([ "$FAIL" = 1 ] && echo --fail) $([ "$KILL" -ge 0 ] && echo --kill "$KILL") \
		$([ "$MIXED" = 1 ] && echo --mixed) $([ "$KEEP" = 1 ] && echo --keep)
fi
ip link set lo up 2>/dev/null || true

I32="${BB32INSTALL:-$BB32DIR}"
MODS="ActorV ActorVGrain ActorVRemind ActorHash ActorGrain ActorVNet ActorVNetTcp ActorVJournal Actor_devVAntsNet"
"$BB/tools/go64.sh" $MODS > /tmp/vantsnet-compile.log 2>&1 || { tail -20 /tmp/vantsnet-compile.log; exit 1; }
if [ "$MIXED" = 1 ]; then
	[ -x "$I32/blackbox-console" ] || { echo "test-vants-net: нет $I32 — tools/build32.sh" >&2; exit 2; }
	"$BB/tools/compile32.sh" $MODS > /tmp/vantsnet-compile32.log 2>&1 \
		|| { tail -20 /tmp/vantsnet-compile32.log; exit 1; }
fi

work=$(mktemp -d "${TMPDIR:-/tmp}/vantsnet.XXXXXX")
pids=()
cleanup() { for p in "${pids[@]}"; do kill -9 "$p" 2>/dev/null; done; [ "$KEEP" = 1 ] && echo "каталог: $work" || rm -rf "$work"; }
trap cleanup EXIT

now() { date +%s%N; }
wait_for() {	# файл, предел в сотых долях секунды
	local i; for ((i = 0; i < $2; i++)); do [ -f "$1" ] && return 0; sleep 0.01; done; return 1
}
fail() { echo "FAIL vants-net: $*"; for f in "$work"/log-*; do echo "== $f"; tail -8 "$f"; done; exit 1; }

mixed_check() {
	# ширины — множество битов: 16 — i386 (4), 256 — amd64 (8)
	local i wd
	[ "$MIXED" = 1 ] || return 0
	for i in "${alive[@]}"; do
		wd=$(cat "$work/N$i.width" 2>/dev/null || echo 0)
		if [ "$i" = 1 ]; then [ $(( wd & 256 )) -ne 0 ] || fails="$fails; i386-узел N1 не принял amd64 (ширины $wd)"
		else [ $(( wd & 16 )) -ne 0 ] || fails="$fails; N$i не принял i386 (ширины $wd)"; fi
	done
	[ -n "$fails" ] || echo "vants-net: смешанный кластер: рукопожатие i386 + amd64 прошло, отпечаток раскладки совпал"
}
echo "Actor_devVAntsNet.Run" > "$work/cmd"
for ((i = 0; i < NODES; i++)); do
	inst="$INSTALL"; [ "$MIXED" = 1 ] && [ "$i" = 1 ] && inst="$I32"
	( cd "$inst" && exec env LD_LIBRARY_PATH="$inst" ./blackbox-console --DIR="$work" --ROLE="N$i" --IDX="$i" \
		--N="$NODES" --BASE="$BASE" --ANTS="$ANTS" --ROUNDS="$ROUNDS" --SIDE="$SIDE" --MUT="$MUT" \
		--FAIL="$FAIL" --ZK="$ZK" --SNAP="$SNAP" --DETECT="$DETECT" < "$work/cmd" > "$work/log-N$i.txt" 2>&1 ) &
	pids+=($!)
done
for ((i = 0; i < NODES; i++)); do wait_for "$work/N$i.ready" 3000 || fail "N$i не поднялся"; done

want=$((ANTS * ROUNDS))
# выбывший узел: убитый, либо остановленный дольше порога (его исключат)
ACT=none; [ "$KILL" -ge 0 ] && ACT=kill; [ "$STOP" -ge 0 ] && ACT=stop
# дальше «погибший» (KILL) — и убитый, и остановленный дольше порога
[ "$STOPLONG" = 1 ] && KILL=$STOP
OUT=$KILL
alive=(); for ((i = 0; i < NODES; i++)); do [ "$i" = "$OUT" ] || alive+=($i); done
sum_files() {	# суффикс, узлы...
	local suf=$1 t=0 i; shift
	for i in "$@"; do [ -f "$work/N$i.$suf" ] && t=$((t + $(cat "$work/N$i.$suf"))); done
	echo $t
}
all=(); for ((i = 0; i < NODES; i++)); do all+=($i); done

t0=$(now); touch "$work/go"
tkill=0; trec=0; killmoves=0
if [ "$KILL" -ge 0 ] || [ "$ACT" = stop ]; then
	# потеря узла: на KILLPCT процентах ходов
	thr=$((want * KILLPCT / 100))
	cnt_sum() {	# ходы узлов по ROLE.cnt (обновляется каждый проход)
		local t=0 i v; for i in "${all[@]}"; do v=$(od -An -t d8 -N8 "$work/N$i.cnt" 2>/dev/null | tr -d ' '); t=$((t + ${v:-0})); done; echo $t
	}
	for _ in $(seq 1 6000); do
		[ "$(cnt_sum)" -ge "$thr" ] && break; sleep 0.002
	done
	killmoves=$(cnt_sum)
	[ "$killmoves" -ge "$thr" ] || fail "до убийства узла ходов $killmoves из $thr"
	if [ "$ACT" = kill ]; then
		tkill=$(now); kill -9 "${pids[$KILL]}"; wait "${pids[$KILL]}" 2>/dev/null
		# без --detect-ms отказ объявляет файл; с ним — детектор узлов, файла нет
		[ "$DETECT" -gt 0 ] || touch "$work/deadN$KILL"
	else
		tkill=$(now); kill -STOP "${pids[$STOP]}"
		sleep "$(awk "BEGIN{print $STOPMS/1000}")"
		kill -CONT "${pids[$STOP]}"
	fi
	if [ "$KILL" -ge 0 ]; then
		for i in "${alive[@]}"; do wait_for "$work/N$i.recovered" 2000 || fail "N$i не закончил восстановление (отказ не обнаружен)"; done
		trec=$(now)
		if [ "$ACT" = stop ]; then	# исключённый узел обязан сам остановиться и больше не ходить
			wait_for "$work/N$STOP.fenced" 1000 || fail "N$STOP, остановленный на $STOPMS мс (порог $DETECT), исключён, но не остановился (нет fenced)"
			read fmoves fgap fpulses < "$work/N$STOP.fenced"
			cmoves=$(od -An -t d8 -N8 "$work/N$STOP.cnt" 2>/dev/null | tr -d ' ')
			echo "vants-net: N$STOP исключён и остановился сам: ходов на остановке $fmoves, счёт в файле $cmoves, провал часов $fgap мс"
			[ "$fmoves" = "$cmoves" ] || fail "N$STOP после исключения успел сделать ходы ($fmoves, в файле $cmoves)"
		fi
	fi
fi

prev=-1; same=0
while :; do
	if [ "$FAIL" = 1 ]; then
		sum=$(sum_files fin "${alive[@]}")
		[ "$sum" -ge "$ANTS" ] && break
	else
		sum=$(sum_files moves "${all[@]}")
		[ "$sum" -ge "$want" ] && break
	fi
	if [ "$sum" = "$prev" ]; then same=$((same + 1)); else same=0; prev=$sum; fi
	[ "$same" -ge 200 ] && break	# 10 с без хода: стоит
	sleep 0.05
done
sleep 0.3
if [ "$ACT" = stop ] && [ "$STOPLONG" = 0 ]; then	# пауза короче порога: исключения быть не должно (узел иначе уже остановлен)
	ls "$work"/N*.verdict "$work"/N*.fenced >/dev/null 2>&1 && fail "ложное срабатывание: узел N$STOP исключён при паузе $STOPMS мс < порога $DETECT мс (граница: пауза + период пульса $((DETECT / 10 < 5 ? 5 : DETECT / 10 > 50 ? 50 : DETECT / 10)) мс + задержка планировщика)"
fi
touch "$work/audit"
cnt=0; ids=0; steps=0; got=0; outside=0; bad=0
mv=0; sent=0; arr=0; ref=0; nh=0; al=0; ms=0; st=0; fe=0; rs=0; rh=0; kc=0; rmax=0
for i in "${alive[@]}"; do
	wait_for "$work/N$i.stat" 3000 || fail "N$i: нет итога"
	read c d s g o b < "$work/N$i.audit"; cnt=$((cnt + c)); ids=$((ids + d)); steps=$((steps + s)); got=$((got + g)); outside=$((outside + o)); bad=$((bad + ${b:-0}))
	read a b2 c2 d2 e f g2 h st2 fe2 rs2 rh2 kc2 rm2 why2 tp2 tr2 tf2 < "$work/N$i.stat"
	mv=$((mv + a)); sent=$((sent + b2)); arr=$((arr + c2)); ref=$((ref + d2)); nh=$((nh + e)); al=$((al + f))
	st=$((st + ${st2:-0})); fe=$((fe + ${fe2:-0})); rs=$((rs + ${rs2:-0})); rh=$((rh + ${rh2:-0})); kc=$((kc + ${kc2:-0}))
	[ "$g2" -gt "$ms" ] && ms=$g2
	[ "${rm2:-0}" -gt "$rmax" ] && rmax=$rm2
	[ "$FAIL" = 1 ] && echo "vants-net: N$i: время проходов, мс: Poll $tp2, Run $tr2, Flush $tf2"
	[ "${why2:-0}" -gt 0 ] && echo "vants-net: N$i: причина отказа Tell (VG*100 + ActorV): $why2"
done
[ "$ms" -gt 0 ] || ms=1
echo "vants-net: узлов $NODES, муравьёв $ANTS, ходов на муравья $ROUNDS, поле $SIDE x $SIDE (fail=$FAIL kill=$KILL mixed=$MIXED mut=$MUT)"
echo "vants-net: ходов (выжившие) $mv за $ms мс: $(( mv * 1000 / ms )) ходов/с; писем между узлами (Arrive) $sent: $(( sent * 1000 / ms )) писем/с; выделений на проходах $al"
echo "vants-net: живых муравьёв $cnt, сумма номеров $ids, сумма ходов $steps, донесено $got, вне зоны $outside, не доведено до $ROUNDS ходов $bad, отказов $ref"

if [ "$FAIL" = 1 ]; then
	fails=""
	cat "$work"/N*.ids 2>/dev/null | sort -n > "$work/all.ids"
	dup=$(uniq -d "$work/all.ids" | wc -l); nid=$(wc -l < "$work/all.ids")
	seq 0 $((ANTS - 1)) | diff -q - "$work/all.ids" >/dev/null 2>&1 && same_ids=1 || same_ids=0
	miss=$(comm -23 <(seq 0 $((ANTS - 1)) | sort) <(sort -u "$work/all.ids") | wc -l)
	echo "vants-net: номеров в файлах $nid, повторов $dup, пропавших $miss"
	if [ "$KILL" -ge 0 ]; then
		dead_moves=$(od -An -t d8 -N8 "$work/N$KILL.cnt" 2>/dev/null | tr -d ' ' || echo 0)
		total=$((mv + dead_moves))
		echo "vants-net: потерян N$KILL на $killmoves ходах из $want ($((killmoves * 100 / want)) %); восстановление: от kill до последнего recovered $(( (trec - tkill) / 1000000 )) мс, внутри узла (от объявления) до $rmax мс"
		echo "vants-net: поднято из снимков на усыновителе $rh ячеек, Resume $kc, повторных Arrive отправлено $rs, отброшено как устаревшие $st, Go отброшено $fe"
		echo "vants-net: ходов выполнено $total (выжившие $mv + погибший $dead_moves по счёту последнего прохода), нужно $want: повторено «хотя бы раз» $((total - want))"
		[ "$total" -ge "$want" ] || fails="$fails; ходов выполнено $total меньше $want"
	fi
	if [ "$DETECT" -gt 0 ]; then
		vd=$(cat "$work"/N*.verdict 2>/dev/null | tr '\n' ' ')
		echo "vants-net: детектор (порог $DETECT мс): приговоров $(ls "$work"/N*.verdict 2>/dev/null | wc -l), молчание решающего перед приговором, мс: ${vd:-нет}"
		if [ "$ACT" = stop ] && [ "$STOPLONG" = 0 ]; then
			echo "vants-net: пауза $STOPMS мс короче порога: восстановлений и вынесенных узлов быть не должно"
			ls "$work"/N*.recovered "$work"/N*.verdict "$work"/N*.fenced >/dev/null 2>&1 && fails="$fails; ложное срабатывание: узел исключён при паузе $STOPMS мс < порога $DETECT"
		fi
		[ "$KILL" -lt 0 ] || [ -n "$vd" ] || fails="$fails; приговора нет"
	fi
	[ "$cnt" = "$ANTS" ] || fails="$fails; живых муравьёв $cnt из $ANTS"
	[ "$nid" = "$ANTS" ] && [ "$dup" = 0 ] && [ "$miss" = 0 ] || fails="$fails; номера: $nid в файлах, повторов $dup, пропавших $miss"
	[ "$steps" = "$want" ] || fails="$fails; сумма ходов живых $steps из $want"
	[ "$bad" = 0 ] || fails="$fails; не доведено до $ROUNDS ходов: $bad"
	[ "$outside" = 0 ] || fails="$fails; вне зоны узла: $outside"
	[ "$ref" = 0 ] && [ "$nh" = 0 ] || fails="$fails; отказов $ref, без адреса $nh"
	grep -l "TRAP" "$work"/log-* >/dev/null 2>&1 && fails="$fails; трап"
	mixed_check
	[ -z "$fails" ] || fail "${fails#; }"
else
	fails=""; mixed_check; [ -z "$fails" ] || fail "${fails#; }"
	[ "$cnt" = "$ANTS" ] || fail "муравьёв $cnt из $ANTS"
	[ "$ids" = "$((ANTS * (ANTS - 1) / 2))" ] || fail "номера муравьёв не по разу (сумма $ids)"
	[ "$mv" = "$want" ] || fail "ходов по счётчикам $mv из $want"
	[ "$steps" = "$want" ] || fail "ходов у живых муравьёв $steps из $want"
	[ "$sent" = "$arr" ] || fail "отправлено писем $sent, принято $arr"
	[ "$ref" = 0 ] && [ "$nh" = 0 ] || fail "отказов $ref, без адреса $nh"
	[ "$outside" = 0 ] || fail "муравьёв вне полосы узла: $outside"
	[ "$al" = 0 ] || fail "выделений на горячем пути: $al"
	[ "$NODES" = 1 ] || [ "$sent" -gt 0 ] || fail "через границы писем не было"
	grep -l "TRAP" "$work"/log-* >/dev/null 2>&1 && fail "трап"
fi
touch "$work/stop"
for i in "${alive[@]}"; do wait_for "$work/N$i.done" 1000; done
echo "PASS vants-net"
