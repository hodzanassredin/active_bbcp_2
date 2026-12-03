#!/bin/sh
# Порчи отладчика акторов ActorVDebug (VDBG_MUT=0..11): каждая должна краснить Actor_devVDebug.
# Запуск: tools/vdebug-mut.sh   (в конце — перечень выживших; выживший мутант получает тест)
cd "$(dirname "$0")/.." || exit 2
alive=""
for m in 0 1 2 3 4 5 6 7 8 9 10 11; do
	if VDBG_MUT=$m timeout 600 tools/iso.sh tools/test.sh --kernel active Actor_devVDebug >/tmp/vdebug-mut-$m.log 2>&1; then
		echo "порча $m: ВЫЖИЛА"; alive="$alive $m"
	else
		echo "порча $m: красная"
	fi
done
[ -z "$alive" ] || { echo "выжившие:$alive"; exit 1; }
