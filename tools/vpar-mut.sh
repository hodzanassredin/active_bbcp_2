#!/bin/sh
# Порчи многонитевого исполнителя ActorV (VPAR_MUT=13..19, 23..33): каждая должна краснить Actor_devVPar.
# Использование: tools/vpar-mut.sh   (из корня; нужна сборка active)
cd "$(dirname "$0")/.." || exit 1
bad=0
for m in 13 14 15 16 17 18 19 23 24 25 26 27 28 29 30 31 32 33; do
	if VPAR_MUT=$m timeout 600 tools/iso.sh tools/test.sh --kernel active Actor_devVPar >/tmp/vpar-mut-$m.log 2>&1; then
echo "MUT $m: тест остался зелёным — порча не поймана"; bad=1
	else echo "MUT $m: красный (поймана)"; fi
done
exit $bad
