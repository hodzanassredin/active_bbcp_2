#!/bin/sh
# Порчи многонитевого исполнителя ActorV (VPAR_MUT=13..16): каждая должна краснить Actor_devVPar.
# Использование: tools/vpar-mut.sh   (из корня; нужна сборка active)
cd "$(dirname "$0")/.." || exit 1
bad=0
for m in 13 14 15 16; do
	if VPAR_MUT=$m timeout 600 tools/iso.sh tools/test.sh --kernel active Actor_devVPar >/tmp/vpar-mut-$m.log 2>&1; then
		if [ $m = 15 ]; then echo "MUT 15: не поймана (окно гонки в наносекунды; проверка вероятностная, ADR 0079)"
		else echo "MUT $m: тест остался зелёным — порча не поймана"; bad=1; fi
	else echo "MUT $m: красный (поймана)"; fi
done
exit $bad
