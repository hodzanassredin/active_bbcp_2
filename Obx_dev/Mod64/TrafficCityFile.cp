MODULE Obx_devTrafficCityFile;
(** Жители ObxTrafficCity в FileStore: пассивные лежат в файле снимков и поднимаются из него к сроку выезда; хеш мира тот же,
	что в Obx_devTrafficCity.TestGoldenHash (хранилище на итог не влияет). Отдельный модуль: хранилище жителей задаётся один
	раз, до первого Init процесса. *)

	IMPORT UnitAssert, VJ := ActorVJournal, City := ObxCity, TC := ObxTrafficCity, Obx_devTrafficCity;

	CONST
		goldHash = 263923649;	(* то же число, что в Obx_devTrafficCity: кусок 400 м, зерно 7, 2000 машин, до 11 часов *)
		path = "trafficcity-test.store";

	PROCEDURE TestFileStoreKeepsResult*;
		VAR st: VJ.FileStore; res: INTEGER;
	BEGIN
		VJ.Remove(path); st := VJ.OpenStore(path, res); UnitAssert.EqualInt(VJ.ok, res, "файл снимков открыт");
		City.SetStore(st);
		Obx_devTrafficCity.Make(7, 2000, 2, 3);
		TC.RunTo(11);
		UnitAssert.True(City.persons.passivations > 1000, "жителей выгружали в файл");
		UnitAssert.True(City.persons.loads > 500, "и поднимали из файла к сроку выезда");
		UnitAssert.EqualInt(goldHash, SHORT(TC.Hash()), "хеш тот же, что в памяти");
		Obx_devTrafficCity.Teardown;
		st.Close; VJ.Remove(path)
	END TestFileStoreKeepsResult;

	PROCEDURE Bench*;
	(** Замер BenchCity с жителями в FileStore (файл trafficcity-bench.store в рабочем каталоге). *)
		VAR st: VJ.FileStore; res: INTEGER;
	BEGIN
		VJ.Remove("trafficcity-bench.store"); st := VJ.OpenStore("trafficcity-bench.store", res); ASSERT(res = VJ.ok, 100);
		City.SetStore(st);
		Obx_devTrafficCity.BenchCity;
		st.Close; VJ.Remove("trafficcity-bench.store")
	END Bench;

END Obx_devTrafficCityFile.
