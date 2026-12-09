#!/bin/sh
# Живой показ окон WebForm (ObxWebFormWin) в BlackBox на экране пользователя (п.28, ADR 0108, 0126).
#
#   tools/test-webform-live.sh            # DISPLAY — экран X11; без DISPLAY — SKIP
#   SHOTS=<каталог> tools/test-webform-live.sh   # снимки окна, по умолчанию .work/logs/webform-live
#
# Команда Obx_devWebFormWinGui.Run (хук --BB_RUN): два окна регистрации и окно профиля из записи, ввод, ошибки,
# отправка, запись профиля, закрытие окон и освобождение мест. После каждого шага скрипт снимает только окно
# своего процесса BlackBox (xwd -id, окно ищется по _NET_WM_PID), чужие окна не трогаются; PNG — tools/xwd2png.py.
# Успех — строка «ObxWebFormWinGui: ok=1». Окно живёт ~8 с.
set -u
BB_KERNEL_DEFAULT=active
. "$(dirname "$0")/env.sh"
need_active

[ -n "${DISPLAY:-}" ] || { echo "SKIP webform-live: нет DISPLAY"; exit 0; }
[ -x "$INSTALL/blackbox" ] || { echo "test-webform-live: нет $INSTALL/blackbox — соберите tools/build64.sh --kernel active" >&2; exit 2; }
shots="${SHOTS:-$BB/.work/logs/webform-live}"
can_shoot=1
for c in xwd xwininfo xprop python3; do command -v $c >/dev/null 2>&1 || can_shoot=0; done
mkdir -p "$shots"

work=$(mktemp -d "${TMPDIR:-/tmp}/bbwflive.XXXXXX") || exit 1
bpid=""
trap '[ -n "$bpid" ] && kill -KILL $bpid 2>/dev/null; rm -rf "$work"' EXIT INT TERM

"$BB/tools/go64.sh" ObxWebForm ObxWebFormWin Obx_devWebFormWinGui >"$work/compile.log" 2>&1 || {
	echo "test-webform-live: компиляция не удалась:" >&2; tail -30 "$work/compile.log" >&2; exit 1; }

(cd "$INSTALL" && exec env GDK_BACKEND=x11 LD_LIBRARY_PATH="$INSTALL" ./blackbox --BB_RUN=Obx_devWebFormWinGui.Run --HOLD=1500) \
	>"$work/out" 2>&1 &
bpid=$!

ourwin() {	# видимое окно верхнего уровня процесса $bpid
	for id in $(xwininfo -root -tree 2>/dev/null | awk '/"BlackBox"/ {print $1}'); do
		p=$(xprop -id "$id" _NET_WM_PID 2>/dev/null | awk '{print $3}')
		[ "$p" = "$bpid" ] || continue
		xwininfo -id "$id" 2>/dev/null | grep -q 'IsViewable' && { echo "$id"; return; }
	done
}

taken=0; t=0
while kill -0 $bpid 2>/dev/null && [ $t -lt 600 ]; do
	n=$(grep -c '^ObxWebFormWinGui: shot ' "$work/out")
	if [ "$n" -gt "$taken" ]; then
		taken=$((taken + 1))
		name=$(grep '^ObxWebFormWinGui: shot ' "$work/out" | sed -n "${taken}p" | awk '{print $3}')
		if [ $can_shoot = 1 ]; then
			sleep 0.5	# кадр окна дорисован
			id=$(ourwin)
			if [ -n "$id" ] && xwd -id "$id" -silent >"$work/s.xwd" 2>/dev/null &&
				python3 "$BB/tools/xwd2png.py" "$work/s.xwd" "$shots/$taken-$name.png"; then
				echo "снимок: $shots/$taken-$name.png"
			else echo "снимок $name не снят (окно $id)"; fi
		fi
	fi
	sleep 0.1; t=$((t + 1))
done
kill -KILL $bpid 2>/dev/null; wait $bpid 2>/dev/null; bpid=""
grep '^ObxWebFormWinGui:' "$work/out"
grep -q '^ObxWebFormWinGui: ok=1' "$work/out" || { echo "test-webform-live: провал" >&2; tail -30 "$work/out" >&2; exit 1; }
echo "test-webform-live: ok"
