MODULE Obx_devLifeFile;
(** Клетки ObxLife в FileStore: каждые 3 шага все клетки уходят в файл снимков и поднимаются из него,
	итог тот же, что без выгрузки (золотой хеш Obx_devLife.TestGoldenHash). Отдельный модуль:
	хранилище клеток задаётся один раз, до первого Init процесса. *)

	IMPORT UnitAssert, VJ := ActorVJournal, Life := ObxLife;

	CONST
		goldHash = -67499073914;	(* мир 6 x 6, 4 вида, 24 частицы, зерно 7, 200 шагов (ObxLife.Do) *)
		path = "life-test.store";

	PROCEDURE TestFileStoreKeepsResult*;
		VAR st: VJ.FileStore; res, n, t, u: INTEGER; total, h1, h2: LONGINT; by: ARRAY 8 OF LONGINT; o, lo, hi: INTEGER;
	BEGIN
		VJ.Remove(path); st := VJ.OpenStore(path, res); UnitAssert.EqualInt(VJ.ok, res, "файл снимков открыт");
		Life.SetStore(st);
		Life.Init(6, 4, 24, 7, res); UnitAssert.EqualInt(0, res, "мир создан");
		n := Life.Run(0); t := 0;
		WHILE t < 200 DO
			t := MIN(t + 3, 200); n := Life.Run(t);
			IF t < 200 THEN u := Life.Unload(); UnitAssert.EqualInt(36, u, "выгружены все клетки") END
		END;
		UnitAssert.True(Life.kind.passivations >= 36 * 60, "клетки выгружали в файл");
		UnitAssert.True(Life.kind.loads >= 36 * 60, "и поднимали из файла");
		Life.Audit(total, by, h1, h2, o, lo, hi);
		UnitAssert.True(total = 864, "частиц столько же");
		UnitAssert.True(h1 = goldHash, "хеш тот же, что без выгрузки");
		UnitAssert.EqualInt(0, o, "все частицы — в своих клетках");
		st.Close; VJ.Remove(path)
	END TestFileStoreKeepsResult;

END Obx_devLifeFile.
