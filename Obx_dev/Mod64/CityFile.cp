MODULE Obx_devCityFile;
(** Жители ObxCity в FileStore: каждый, простоявший час, уходит в файл снимков и
	поднимается из него, итог тот же, что без выгрузки (хеш из Obx_devCity.TestGoldenHash).
	Отдельный модуль: хранилище жителей задаётся один раз, до первого Init процесса. *)

	IMPORT UnitAssert, VJ := ActorVJournal, City := ObxCity, Obx_devCity;

	CONST
		goldHash = -79218060922;	(* то же число, что в Obx_devCity: мир 4 x 4 x 144, зерно 3, 60 суток *)
		path = "city-test.store";

	PROCEDURE TestFileStoreKeepsResult*;
		VAR st: VJ.FileStore; res, n: INTEGER; total, atPl, badPl: INTEGER; by: ARRAY 4 OF INTEGER; h: LONGINT;
	BEGIN
		VJ.Remove(path); st := VJ.OpenStore(path, res); UnitAssert.EqualInt(VJ.ok, res, "файл снимков открыт");
		City.SetStore(st);
		City.Init(4, 144, 3, 6, 1, 100, res); UnitAssert.EqualInt(0, res, "мир создан");
		n := City.Run(24 * 60);
		UnitAssert.True(City.persons.passivations > 1000, "жителей выгружали в файл");
		UnitAssert.True(City.persons.loads > 1000, "и поднимали из файла");
		City.Audit(total, by, h, atPl, badPl);
		UnitAssert.EqualInt(City.pop, total, "жителей столько же");
		UnitAssert.True(h = goldHash, "хеш тот же, что без выгрузки");
		st.Close; VJ.Remove(path)
	END TestFileStoreKeepsResult;

	PROCEDURE Bench*;
	(** Замер Obx_devCity.Bench с жителями в FileStore (файл city-bench.store в рабочем каталоге;
		tools/city-bench.sh --file). *)
		VAR st: VJ.FileStore; res: INTEGER;
	BEGIN
		VJ.Remove("city-bench.store"); st := VJ.OpenStore("city-bench.store", res); ASSERT(res = VJ.ok, 100);
		City.SetStore(st);
		Obx_devCity.Bench;
		st.Close; VJ.Remove("city-bench.store")
	END Bench;

END Obx_devCityFile.
