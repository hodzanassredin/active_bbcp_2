#!/bin/sh
# Порчи выборочного профилировщика Linux (PROF_MUT=0..2): каждая должна краснить свой тест.
#   0 — кадры не обходятся            → Dev_devProfLin (Chain, DepthCut, Folded)
#   1 — Stop не гасит таймер          → Dev_devProfLin (Samples)
#   2 — все выборки одной нити        → Actor_devVProf (нити исполнителя; нужна сборка active)
#   20, 21, 22 — профиль ActorV: нет задержки / длина ящика 1 / нет времени Receive → Actor_devVProf
#   52 — профиль по типу письма копится по виду (ActorV.mut2ProfTypeAsKind) → Actor_devVProf
#   127 — профиль по ключу: все ключи в одной записи (ActorVGrain.mutProfKeyCell0) → Actor_devVProf
# Использование: tools/prof-mut.sh   (из корня)
cd "$(dirname "$0")/.." || exit 1
bad=0
for m in 0 1 2 20 21 22 52 127; do
	case $m in
		2|20|21|22|52|127) cmd="tools/test.sh --kernel active Actor_devVProf";;
		*) cmd="tools/test.sh Dev_devProfLin";;
	esac
	if PROF_MUT=$m timeout 900 $cmd >"${MUT_LOG_DIR:-/tmp}/prof-mut-$m.log" 2>&1; then
		echo "MUT $m: тест остался зелёным — порча не поймана"; bad=1
	else echo "MUT $m: красный (поймана)"; fi
done
exit $bad
