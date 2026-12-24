MODULE DemoFixHeapSliver;
(** Проверка: NEW, которому нужен новый кластер кучи, не падает, если свежий блок больше
	запроса ровно на 16 байт (amd64). Новый кластер (LinKernel.AllocateClusterMem) — не меньше
	clusterSize = 262144 байт; его свободный блок (MakeFreeMulticluster) — 262112 байт с тегом.
	NEW(p, n) массива BYTE: size = 28 + n, tsize = (size + 23) DIV 16 * 16 = 262096 при
	n = 262045 .. 262060 — остаток 16 байт («осколок»). Свободного блока такого размера в списках
	нет, поэтому каждое выделение в цикле растит кучу. Ожидается "8 arrays of 262050: ok";
	на снимке — трап 22 в Kernel.NewBlock. *)

IMPORT Log;

CONST n = 262050; rounds = 8;

PROCEDURE Do*;
	VAR p: ARRAY rounds OF POINTER TO ARRAY OF BYTE; i, good: INTEGER;
BEGIN
	FOR i := 0 TO rounds - 1 DO
		NEW(p[i], n); p[i][0] := 1; p[i][n - 1] := 2
	END;
	good := 0;
	FOR i := 0 TO rounds - 1 DO
		IF (LEN(p[i]^) = n) & (p[i][0] = 1) & (p[i][n - 1] = 2) THEN INC(good) END
	END;
	Log.Int(good); Log.String(" arrays of "); Log.Int(n);
	IF good = rounds THEN Log.String(": ok") ELSE Log.String(": FAILED") END;
	Log.Ln
END Do;

END DemoFixHeapSliver.
