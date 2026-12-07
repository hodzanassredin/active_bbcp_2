#!/bin/bash
# Перепрогон порч ActorVGrain (VGRAIN_MUT=n, ActorVGrain.mutations) по тестовым модулям, что их читают (ADR 0121).
#
#   tools/vgrain-mut-sweep.sh [от [до]]      # по умолчанию 0..25; номер -1 — без порчи (контроль: все зелёные)
#
# Порча поймана, если красен хотя бы один модуль списка (параметры — из tools/tests.txt); модули идут по очереди,
# на первом красном порча считается пойманной. Итог — «номер: кто поймал», код 1, если какая-то порча выжила.
# Запускать в тишине, ядро active (tools/build64.sh --kernel active).
set -u
cd "$(dirname "$0")/.."
mods="Actor_devVGrain Actor_devVJournal Actor_devVGrainPar Actor_devVRemind Actor_devVNet Actor_devVAntsTest"
from="${1:--1}"; to="${2:-25}"; bad=0
for n in $(seq "$from" "$to"); do
	caught=""
	for m in $mods; do
		row=$(grep "^$m|" tools/tests.txt | head -1); [ -n "$row" ] || continue
		IFS='|' read -r _ marks tmo deps opts _ <<EOF2
$row
EOF2
		if [ "$n" -ge 0 ]; then export VGRAIN_MUT="$n"; else unset VGRAIN_MUT; fi
		if BB_KERNEL=active tools/iso.sh tools/unit.sh "$m" --marks "$marks" --timeout "$tmo" --compile "$deps" >/dev/null 2>&1; then
			:
		else
			caught="$caught $m"; break
		fi
	done
	if [ "$n" -lt 0 ]; then echo "контроль (без порчи): ${caught:-зелёные}"; [ -z "$caught" ] || bad=1
	elif [ -n "$caught" ]; then echo "порча $n: поймана —$caught"
	else echo "порча $n: ВЫЖИЛА"; bad=1; fi
done
exit $bad
