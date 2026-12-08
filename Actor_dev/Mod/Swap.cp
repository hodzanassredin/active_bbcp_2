MODULE Actor_devSwap;
(** Горячая замена кода вида ActorV.Swap и сторож выгрузки (ADR 0110).

	Модули поведения Actor_devSwapV1/V2 тест не импортирует: вид регистрируется по имени (RegisterKindByName), письма —
	из модуля договора Actor_devSwapMsg. Проверяется:
	- добавили поле (первым, смещения сдвинулись) — состояние всех ячеек и письма в ящиках сохранились, новое поле — ноль,
	  сменившее тип — через Migrate; прежний модуль выгружен;
	- обратная замена — удалённое поле отброшено (ноль после возврата);
	- Swap при зависшем Receive (режим нитей) отказывает по сроку, ничего не меняя; после отпускания — заменяет;
	- Kernel.UnloadMod отказывает, пока живы ячейки вида; без ячеек — выгружает;
	- отказы: прежнее имя модуля, нет модуля;
	- вложенная запись другой раскладки переносится по полям, сменившее тип вложенное поле — Migrate("nest.x") (ADR 0113);
	- цепочка ActorRx в состоянии (Actor_devSwapRx1 -> Rx2): адреса записей состояния и описатели типов модуля поведения
	  пересвязаны, цепочка зовёт новый код; описатель типа, которого в новом модуле нет (Rx3.Twice), — отказ swapDesc (ADR 0113).
	Порчи — переменная среды SWAP_MUT (n: ActorV.mutations2 = {n}): 2 — нет тихой точки, 3 — перенос по смещению,
	4 — сторож выгрузки молчит, 5 — сторож времени Receive молчит (ADR 0112), 6 — нет пересвязки ссылок, 7 — сторож
	ссылок молчит (ADR 0113), 8 — замена тем же именем не передаёт имя, 9 — отказ замены тем же именем не выгружает
	новую версию (ADR 0115), 10 — SwapKinds заменяет только первый вид, 11 — массивы не по элементам (ADR 0117),
	12 — пересвязка видит только свой вид, 13 — срок тихой точки на каждый вид (ADR 0142), 14 — многомерный массив по
	линейному номеру, 15 — держатели SwapKindsWith не пересвязаны (ADR 0154), 19 — смена числа измерений не отказывает
	(ADR 0166).
	Массив сменил число измерений (Grid1 2 × 3 -> Grid3 6, ADR 0166) — отказ swapShape, всё как было; пятимерный
	массив (Grid4 -> Grid5) — по индексам всех измерений.
	Многомерный массив записей другой формы (Actor_devSwapGrid1 -> Grid2, ADR 0154): элемент g[i, j] — в g[i, j], адрес
	элемента — по индексам. Вид другого модуля (Actor_devSwapHold) держит адрес в состояние B (K1 -> K2):
	SwapKindsWith переводит его.
	Два вида одного модуля (Actor_devSwapK1 -> K2, ADR 0142): адрес из состояния вида A в состояние вида B переводится
	по карте полей B; срок тихой точки SwapKinds общий на все виды.
	Массивы в состоянии (ADR 0117): массив записей другой раскладки — по элементам и полям (Migrate("pts[i].x")), массив
	процедур — по словам (Actor_devSwapArr1 -> Arr2); процедура прежнего модуля в массиве — отказ swapDesc (Arr3).
	Цепочка ActorSeq в состоянии над массивом, который вырос (Actor_devSwapSeq1 -> Seq2): адреса в массив пересвязаны
	по элементам, цепочка дочитывает новым кодом. Несколько видов одного модуля — SwapKinds разом.
	Замена модулем с тем же именем (ADR 0115): Actor_devSwapSame v1 (SwapSame.cp) и v2 (SwapSameB.cp, код в
	Actor_dev/Code/SwapSameB) — v2 грузится StdLoader.ThisModAs под временным именем, пока v1 жив; успех — v2 под
	прежним именем, v1 выгружен, импортёр, загруженный после, видит v2; отказ (v1 импортирован) — всё как было. *)

	IMPORT S := SYSTEM, Kernel, Services, ActorV, M := Actor_devSwapMsg, Os, StdLoader, UnitAssert;

	CONST v1 = "Actor_devSwapV1"; v2 = "Actor_devSwapV2"; cells = 3;
		rx1 = "Actor_devSwapRx1"; rx2 = "Actor_devSwapRx2"; rx3 = "Actor_devSwapRx3";
		arr1 = "Actor_devSwapArr1"; arr2 = "Actor_devSwapArr2"; arr3 = "Actor_devSwapArr3";
		seq1 = "Actor_devSwapSeq1"; seq2 = "Actor_devSwapSeq2";
		k1 = "Actor_devSwapK1"; k2 = "Actor_devSwapK2";
		grid1 = "Actor_devSwapGrid1"; grid2 = "Actor_devSwapGrid2"; grid3 = "Actor_devSwapGrid3";
		grid4 = "Actor_devSwapGrid4"; grid5 = "Actor_devSwapGrid5"; hold = "Actor_devSwapHold";
		same = "Actor_devSwapSame"; sameFile = "Actor_devSwapSameB"; sameTmp = "Actor_devSwapSame~2"; sameUse = "Actor_devSwapSameUse";

	VAR refs, refs2: ARRAY cells OF ActorV.Ref;

	PROCEDURE Loaded (IN name: ARRAY OF CHAR): BOOLEAN;
	BEGIN
		RETURN Kernel.ThisLoadedMod(name) # NIL
	END Loaded;

	PROCEDURE Drain;
		VAR n: INTEGER;
	BEGIN
		n := ActorV.Run(-1)
	END Drain;

	PROCEDURE NewKind (OUT k: ActorV.Kind);
		VAR res: INTEGER;
	BEGIN
		ActorV.RegisterKindByName(v1, "State", k, res);
		ASSERT(res = ActorV.ok, 100)
	END NewKind;

	PROCEDURE SpawnAll (k: ActorV.Kind);
		VAR i: INTEGER; none: ActorV.Ref;
	BEGIN
		ActorV.Clear(none);
		FOR i := 0 TO cells - 1 DO ASSERT(ActorV.Spawn(k, none, refs[i]), 101) END
	END SpawnAll;

	PROCEDURE StopAll;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO cells - 1 DO IF ActorV.Stop(refs[i]) THEN END END
	END StopAll;

	PROCEDURE StopAll2;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO cells - 1 DO IF ActorV.Stop(refs2[i]) THEN END END
	END StopAll2;

	PROCEDURE Inc (IN r: ActorV.Ref; by: INTEGER);
		VAR m: M.Inc;
	BEGIN
		m.by := by; ASSERT(ActorV.Tell(r, m), 102)
	END Inc;

	PROCEDURE Get (IN r: ActorV.Ref);
		VAR m: M.Get;
	BEGIN
		M.version := 0; ASSERT(ActorV.Tell(r, m), 103); Drain
	END Get;

	PROCEDURE Setup*;
		VAR n: LONGINT;
	BEGIN
		Drain;
		n := Os.hook.EnvInt("SWAP_MUT");
		IF n >= 0 THEN ActorV.mutations2 := {SHORT(n)} ELSE ActorV.mutations2 := {} END;
		M.hold := 0; M.inHang := 0
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		M.hold := 0; ActorV.SetReceiveLimit(0);
		IF ActorV.Workers() > 0 THEN IF ActorV.Quiesce(5000) THEN END; ActorV.StopWorkers END;
		StopAll; StopAll2; Drain;
		ActorV.mutations2 := {}
	END Teardown;

	PROCEDURE TestAddFieldKeepsStateAndMail*;
	(** V1 -> V2: счёт всех ячеек и письма в ящиках сохранились, новое поле — ноль, width — через Migrate. *)
		VAR k: ActorV.Kind; i, res: INTEGER;
	BEGIN
		NewKind(k); SpawnAll(k);
		FOR i := 0 TO cells - 1 DO Inc(refs[i], 10 * (i + 1)) END;
		Drain;
		FOR i := 0 TO cells - 1 DO Inc(refs[i], 1); Inc(refs[i], 2) END;	(* в ящиках, не разобраны *)
		UnitAssert.True(ActorV.Mailbox(refs[0]) = 2, "два письма ждут");
		UnitAssert.True(ActorV.Swap(k, v2, 1000, res), "замена сделана");
		UnitAssert.True(res = ActorV.ok, "прежний модуль выгружен");
		UnitAssert.True(~Loaded(v1), "V1 нет в мире");
		FOR i := 0 TO cells - 1 DO UnitAssert.True(ActorV.Mailbox(refs[i]) = 2, "письма в ящике пережили замену") END;
		UnitAssert.True(ActorV.Alive(refs[1]), "адрес прежний");
		Drain;
		FOR i := 0 TO cells - 1 DO
			Get(refs[i]);
			UnitAssert.True(M.version = 2, "отвечает новый код");
			UnitAssert.True(M.count = 10 * (i + 1) + 3, "счёт сохранён и письма разобраны новым кодом");
			UnitAssert.True(M.added = 2, "новое поле с нуля");
			UnitAssert.True(M.width = 1001, "смена типа — Migrate")
		END
	END TestAddFieldKeepsStateAndMail;

	PROCEDURE TestRemovedFieldDropped*;
	(** V1 -> V2 -> V1: gone в V2 нет — после возврата ноль; счёт сохранён. *)
		VAR k: ActorV.Kind; res: INTEGER;
	BEGIN
		NewKind(k); SpawnAll(k);
		Inc(refs[0], 5); Inc(refs[0], 5); Drain;
		Get(refs[0]); UnitAssert.True((M.version = 1) & (M.gone = 2), "V1 считает gone");
		UnitAssert.True(ActorV.Swap(k, v2, 1000, res), "V1 -> V2");
		UnitAssert.True(ActorV.Swap(k, v1, 1000, res), "V2 -> V1");
		UnitAssert.True(res = ActorV.ok, "V2 выгружен");
		Get(refs[0]);
		UnitAssert.True(M.version = 1, "снова V1");
		UnitAssert.True(M.count = 10, "счёт пережил две замены");
		UnitAssert.True(M.gone = 0, "удалённое поле отброшено");
		UnitAssert.True(M.width = 0, "сменившее тип без Migrate — ноль")
	END TestRemovedFieldDropped;

	PROCEDURE TestRefusals*;
	(** Прежнее имя и несуществующий модуль: отказ, вид работает как был. *)
		VAR k: ActorV.Kind; res: INTEGER;
	BEGIN
		NewKind(k); SpawnAll(k);
		UnitAssert.True(~ActorV.Swap(k, v1, 1000, res) & (res = ActorV.swapModule), "прежнее имя");
		UnitAssert.True(~ActorV.Swap(k, "Actor_devSwapNone", 1000, res) & (res = ActorV.swapModule), "нет модуля");
		ActorV.RegisterKindByName("Actor_devSwapNone", "State", k, res);
		UnitAssert.True((res = ActorV.swapModule) & (k = NIL), "вид по несуществующему имени");
		Inc(refs[0], 7); Drain; Get(refs[0]);
		UnitAssert.True((M.version = 1) & (M.count = 7), "вид работает")
	END TestRefusals;

	PROCEDURE TestProcUnloadGuard*;
	(** Kernel.UnloadMod не выгружает модуль поведения, пока живы ячейки вида; без них — выгружает. *)
		VAR k: ActorV.Kind; m: Kernel.Module;
	BEGIN
		NewKind(k); SpawnAll(k); Drain;
		m := Kernel.ThisLoadedMod(v1);
		UnitAssert.True((m # NIL) & (m.refcnt = 0), "V1 загружен и не импортирован");
		Kernel.UnloadMod(m);
		UnitAssert.True(Loaded(v1), "живые ячейки держат модуль");
		Inc(refs[2], 4); Drain; Get(refs[2]);
		UnitAssert.True((M.version = 1) & (M.count = 4), "ячейки работают");
		StopAll; Drain;
		UnitAssert.True(k.live = 0, "ячеек нет");
		Kernel.UnloadMod(m);
		UnitAssert.True(~Loaded(v1), "без ячеек модуль выгружен")
	END TestProcUnloadGuard;

	PROCEDURE WaitHang (on: INTEGER): BOOLEAN;
		VAR t: LONGINT;
	BEGIN
		t := Services.Ticks() + 5000;
		WHILE (M.inHang # on) & (Services.Ticks() < t) DO ActorV.Yield END;
		RETURN M.inHang = on
	END WaitHang;

	PROCEDURE TestProcSwapBusyTimeout*;
	(** Режим нитей: Receive висит — Swap отказывает по сроку, состояние и модуль прежние; отпустили — замена идёт. *)
		VAR k: ActorV.Kind; res, i: INTEGER; h: M.Hang; t0: LONGINT;
	BEGIN
		NewKind(k);
		UnitAssert.True(ActorV.StartWorkers(2), "нити запущены");
		SpawnAll(k);
		FOR i := 0 TO cells - 1 DO Inc(refs[i], i + 1) END;
		UnitAssert.True(ActorV.Quiesce(5000), "разобрано");
		M.hold := 1; UnitAssert.True(ActorV.Tell(refs[1], h), "письмо Hang");
		UnitAssert.True(WaitHang(1), "обработчик висит");
		Inc(refs[1], 100);	(* ждёт за висящим *)
		t0 := Services.Ticks();
		UnitAssert.True(~ActorV.Swap(k, v2, 200, res), "замена отвергнута");
		UnitAssert.True(res = ActorV.swapBusy, "причина — срок");
		UnitAssert.True(Services.Ticks() - t0 >= 200, "ждала срок");
		UnitAssert.True(Loaded(v1), "V1 на месте");
		M.hold := 0;
		UnitAssert.True(WaitHang(0) & ActorV.Quiesce(5000), "отпущен");
		UnitAssert.True(ActorV.Swap(k, v2, 5000, res) & (res = ActorV.ok), "без висящего — замена");
		FOR i := 0 TO cells - 1 DO Inc(refs[i], 1) END;
		UnitAssert.True(ActorV.Quiesce(5000), "разобрано после замены");
		IF ActorV.Quiesce(5000) THEN END; ActorV.StopWorkers;
		Get(refs[1]);
		UnitAssert.True((M.version = 2) & (M.count = 2 + 100 + 1) & (M.added = 1), "счёт и письмо за висящим сохранены");
		Get(refs[0]);
		UnitAssert.True((M.count = 2) & (M.added = 1), "соседняя ячейка")
	END TestProcSwapBusyTimeout;

	PROCEDURE TestProcHungReceive*;
	(** Сторож времени Receive (ADR 0112): одна рабочая нить висит в Receive дольше срока — сторож замечает, запускает
		нить на смену (письма других акторов разбираются), висящий актор откажет по надзору, когда обработчик вернётся. *)
		VAR k: ActorV.Kind; i, w0, f0: INTEGER; h: M.Hang; g: M.Get; t: LONGINT;
	BEGIN
		NewKind(k);
		UnitAssert.True(ActorV.StartWorkers(1), "нить запущена");
		w0 := ActorV.Workers(); ActorV.SetReceiveLimit(100);
		SpawnAll(k);
		Inc(refs[0], 1);
		UnitAssert.True(ActorV.Quiesce(5000), "разобрано");
		f0 := ActorV.Failures(refs[1]);
		M.hold := 1; UnitAssert.True(ActorV.Tell(refs[1], h), "письмо Hang");
		UnitAssert.True(WaitHang(1), "обработчик висит");
		Inc(refs[0], 5);	(* единственная нить висит: разобрать его может только нить на смену *)
		t := Services.Ticks() + 5000;
		WHILE (ActorV.hungs = 0) & (Services.Ticks() < t) DO i := ActorV.WatchHung(); ActorV.Yield END;
		UnitAssert.True(ActorV.hungs > 0, "зависший Receive замечен");
		UnitAssert.True(ActorV.Hung(refs[1]), "актор помечен");
		UnitAssert.True(ActorV.Workers() = w0 + 1, "нить на смену");
		M.version := 0; UnitAssert.True(ActorV.Tell(refs[0], g), "письмо Get");
		t := Services.Ticks() + 5000;
		WHILE (M.version = 0) & (Services.Ticks() < t) DO ActorV.Yield END;
		UnitAssert.True((M.version = 1) & (M.count = 6), "соседний актор разобран новой нитью");
		M.hold := 0;
		UnitAssert.True(WaitHang(0) & ActorV.Quiesce(5000), "отпущен");
		UnitAssert.True(ActorV.Failures(refs[1]) = f0 + 1, "отказ по надзору");
		UnitAssert.True(~ActorV.Hung(refs[1]), "метка снята")
	END TestProcHungReceive;

	PROCEDURE TestNestedRecordByFields*;
	(** V1 -> V2: вложенная запись nest сменила раскладку (z новое первым, x стало LONGINT) — y перенесён по имени,
		x — через Migrate("nest.x") (ADR 0113). *)
		VAR k: ActorV.Kind; res: INTEGER;
	BEGIN
		NewKind(k); SpawnAll(k);
		Inc(refs[0], 5); Inc(refs[0], 6); Drain;
		Get(refs[0]); UnitAssert.True((M.version = 1) & (M.nx = 7) & (M.ny = 11), "V1 считает nest");
		UnitAssert.True(ActorV.Swap(k, v2, 1000, res) & (res = ActorV.ok), "замена сделана");
		Get(refs[0]);
		UnitAssert.True(M.version = 2, "отвечает V2");
		UnitAssert.True(M.ny = 11, "вложенное поле перенесено по имени");
		UnitAssert.True(M.nx = 107, "вложенное поле другого типа — Migrate(nest.x)");
		Inc(refs[0], 1); Drain; Get(refs[0]);
		UnitAssert.True(M.ny = 12, "новый код пишет во вложенное поле")
	END TestNestedRecordByFields;

	PROCEDURE NewRxKind (IN mod: ARRAY OF CHAR; OUT k: ActorV.Kind);
		VAR res: INTEGER;
	BEGIN
		ActorV.RegisterKindByName(mod, "State", k, res);
		ASSERT(res = ActorV.ok, 104)
	END NewRxKind;

	PROCEDURE TestRxChainRelinked*;
	(** Состояние с цепочкой ActorRx: цепочка держит адреса записей состояния (преобразователь, буфер, наблюдатель) и их
		описатели из модуля поведения. Rx1 -> Rx2 (смещения сдвинуты, Double утраивает): адреса перенесены в новое место
		по полям, описатели — в типы Rx2; после сборки мусора (надгробие Rx1 освобождено) цепочка зовёт код Rx2. *)
		VAR k: ActorV.Kind; i, res: INTEGER;
	BEGIN
		NewRxKind(rx1, k); SpawnAll(k); Drain;
		FOR i := 0 TO cells - 1 DO Inc(refs[i], i + 1) END;
		Drain;
		Get(refs[1]); UnitAssert.True((M.version = 1) & (M.count = 4) & (M.added = 1) & (M.gone = 0), "Rx1 удваивает");
		UnitAssert.True(ActorV.Swap(k, rx2, 1000, res), "замена сделана");
		UnitAssert.True(res = ActorV.ok, "Rx1 выгружен");
		UnitAssert.True(~Loaded(rx1), "Rx1 нет в мире");
		Kernel.Collect;
		FOR i := 0 TO cells - 1 DO Inc(refs[i], 1) END;
		Drain;
		FOR i := 0 TO cells - 1 DO
			Get(refs[i]);
			UnitAssert.True(M.version = 2, "отвечает Rx2");
			UnitAssert.True(M.added = 2, "счёт писем сохранён");
			UnitAssert.True(M.count = 2 * (i + 1) + 3, "цепочка зовёт новый преобразователь, сумма наблюдателя сохранена")
		END
	END TestRxChainRelinked;

	PROCEDURE TestRxMissingTypeRefused*;
	(** Rx3 -> Rx2: описатель Rx3.Twice по имени в Rx2 не найти — отказ swapDesc с видом refOldType, ничего не
		изменилось, Rx3 работает. *)
		VAR k: ActorV.Kind; res: INTEGER; done: BOOLEAN;
	BEGIN
		NewRxKind(rx3, k); SpawnAll(k); Drain;
		Inc(refs[0], 5); Drain;
		done := ActorV.Swap(k, rx2, 1000, res);
		UnitAssert.True(~done & (res = ActorV.swapDesc), "отказ: ссылка на описатель без пары");
		IF done THEN RETURN END;
		UnitAssert.True(ActorV.swapRefKind = ActorV.refOldType, "вид ссылки — описатель типа");
		UnitAssert.True(ActorV.swapRefOffs >= 0, "смещение слова");
		UnitAssert.True(Loaded(rx3), "Rx3 на месте");
		Inc(refs[0], 1); Drain; Get(refs[0]);
		UnitAssert.True((M.version = 3) & (M.count = 12) & (M.added = 2), "вид работает прежним кодом")
	END TestRxMissingTypeRefused;

	PROCEDURE UseVersion (): INTEGER;
	(* Импортёр Actor_devSwapSame грузится сейчас и отвечает версией, которую увидел при загрузке. *)
		VAR m: Kernel.Module; v: INTEGER;
	BEGIN
		m := Kernel.ThisMod(sameUse);
		IF m = NIL THEN RETURN -1 END;
		S.GET(Kernel.ThisObject(m, "version").offs + m.varBase, v);
		RETURN v
	END UseVersion;

	PROCEDURE DropUse;
	(* TestProc одного модуля идут в одном процессе: импортёр выгружается, чтобы не держать версию для следующего. *)
		VAR m: Kernel.Module;
	BEGIN
		m := Kernel.ThisLoadedMod(sameUse);
		IF m # NIL THEN Kernel.UnloadMod(m) END
	END DropUse;

	PROCEDURE TestProcSameNameSwap*;
	(** Actor_devSwapSame v1 -> v2 (тот же модуль, другой файл кода): v2 загружена под временным именем, пока v1 жив;
		после Swap под именем модуля — v2 (её запись в modList), временного имени нет, v1 выгружен; состояние и письма
		сохранены, новое поле — ноль; импортёр, загруженный после, видит v2. *)
		VAR k: ActorV.Kind; i, res: INTEGER; old, new: Kernel.Module;
	BEGIN
		NewRxKind(same, k); SpawnAll(k);
		FOR i := 0 TO cells - 1 DO Inc(refs[i], i + 1) END;
		Drain;
		Inc(refs[0], 10);	(* в ящике, не разобрано *)
		old := Kernel.ThisLoadedMod(same);
		new := StdLoader.ThisModAs(same, sameFile, sameTmp);
		UnitAssert.True((new # NIL) & (StdLoader.res = Kernel.done), "v2 загружена под временным именем");
		IF new = NIL THEN RETURN END;
		UnitAssert.True((new # old) & (Kernel.ThisLoadedMod(same) = old), "под именем модуля пока v1");
		UnitAssert.True(StdLoader.ThisModAs(same, sameFile, sameTmp) = NIL, "временное имя занято");
		UnitAssert.True(ActorV.Swap(k, sameTmp, 1000, res), "замена сделана");
		UnitAssert.True(res = ActorV.ok, "v1 выгружена");
		UnitAssert.True(Kernel.ThisLoadedMod(same) = new, "под именем модуля — v2");
		UnitAssert.True(~Loaded(sameTmp), "временного имени нет");
		UnitAssert.True(ActorV.Mailbox(refs[0]) = 1, "письмо в ящике пережило замену");
		Kernel.Collect;
		Drain;
		FOR i := 0 TO cells - 1 DO
			Get(refs[i]);
			UnitAssert.True(M.version = 2, "отвечает v2");
			IF i = 0 THEN UnitAssert.True((M.count = 11) & (M.added = 1), "счёт сохранён, письмо из ящика — v2")
			ELSE UnitAssert.True((M.count = i + 1) & (M.added = 0), "счёт сохранён, новое поле — ноль")
			END
		END;
		UnitAssert.True(UseVersion() = 2, "импортёр, загруженный после, видит v2");
		DropUse
	END TestProcSameNameSwap;

	PROCEDURE TestProcSameNameRollback*;
	(** Отказ замены тем же именем (v1 импортирован — swapInUse): v2 под временным именем выгружена, под именем модуля —
		v1, вид работает кодом v1. *)
		VAR k: ActorV.Kind; res: INTEGER; old, new: Kernel.Module; done: BOOLEAN;
	BEGIN
		NewRxKind(same, k); SpawnAll(k);
		Inc(refs[1], 5); Drain;
		old := Kernel.ThisLoadedMod(same);
		UnitAssert.True(UseVersion() = 1, "импортёр держит v1");
		new := StdLoader.ThisModAs(same, sameFile, sameTmp);
		UnitAssert.True(new # NIL, "v2 загружена под временным именем");
		done := ActorV.Swap(k, sameTmp, 1000, res);
		UnitAssert.True(~done & (res = ActorV.swapInUse), "отказ: v1 импортирован");
		IF done THEN RETURN END;
		UnitAssert.True(~Loaded(sameTmp), "v2 выгружена");
		UnitAssert.True(Kernel.ThisLoadedMod(same) = old, "под именем модуля — v1");
		UnitAssert.True(old.refcnt = 1, "v1 жив и импортирован");
		Inc(refs[1], 1); Drain; Get(refs[1]);
		UnitAssert.True((M.version = 1) & (M.count = 6), "вид работает кодом v1");
		DropUse
	END TestProcSameNameRollback;

	PROCEDURE TestArraysByElements*;
	(** Arr1 -> Arr2 (ADR 0117): массив записей pts сменил раскладку — y перенесён по элементам и именам, x — через
		Migrate("pts[i].x"); массив процедур ops (процедуры модуля договора) перенесён по словам и зовётся. *)
		VAR k: ActorV.Kind; res: INTEGER;
	BEGIN
		NewRxKind(arr1, k); SpawnAll(k);
		Inc(refs[0], 5); Drain;
		Get(refs[0]);
		UnitAssert.True((M.version = 11) & (M.nx = 6) & (M.ny = 30) & (M.width = 16), "Arr1 считает");
		UnitAssert.True(ActorV.Swap(k, arr2, 1000, res) & (res = ActorV.ok), "замена сделана");
		Get(refs[0]);
		UnitAssert.True(M.version = 12, "отвечает Arr2");
		UnitAssert.True(M.ny = 30, "pts[i].y перенесён по элементам");
		UnitAssert.True(M.nx = 306, "pts[i].x другого типа — Migrate по элементам");
		UnitAssert.True(M.width = 16, "массив процедур перенесён и зовётся");
		Inc(refs[0], 1); Drain; Get(refs[0]);
		UnitAssert.True((M.count = 6) & (M.ny = 36) & (M.added = 1), "новый код пишет в массив")
	END TestArraysByElements;

	PROCEDURE TestArrayOldCodeRefused*;
	(** Arr3 -> Arr2: в массиве процедур — процедура прежнего модуля — отказ swapDesc (refOldCode), Arr3 работает. *)
		VAR k: ActorV.Kind; res: INTEGER; done: BOOLEAN;
	BEGIN
		NewRxKind(arr3, k); SpawnAll(k);
		Inc(refs[1], 4); Drain;
		done := ActorV.Swap(k, arr2, 1000, res);
		UnitAssert.True(~done & (res = ActorV.swapDesc), "отказ: процедура прежнего модуля в массиве");
		IF done THEN RETURN END;
		UnitAssert.True(ActorV.swapRefKind = ActorV.refOldCode, "вид ссылки — код прежнего модуля");
		UnitAssert.True(Loaded(arr3), "Arr3 на месте");
		Get(refs[1]);
		UnitAssert.True((M.version = 13) & (M.width = 4), "вид работает прежним кодом")
	END TestArrayOldCodeRefused;

	PROCEDURE TestGridByIndices*;
	(** Grid1 -> Grid2 (ADR 0154): двумерный массив записей вырос по обоим измерениям (2 × 3 -> 3 × 4) — элемент g[i, j]
		переносится в g[i, j], а не по линейному номеру; адрес g[1, 2].y в состоянии — в новый адрес того же элемента. *)
		VAR k: ActorV.Kind; res: INTEGER;
	BEGIN
		NewRxKind(grid1, k); SpawnAll(k);
		Inc(refs[0], 7); Drain;
		Get(refs[0]);
		UnitAssert.True((M.version = 21) & (M.ny = 13) & (M.nx = 3), "Grid1 считает");
		UnitAssert.True(ActorV.Swap(k, grid2, 1000, res) & (res = ActorV.ok), "замена сделана");
		Get(refs[0]);
		UnitAssert.True(M.version = 22, "отвечает Grid2");
		UnitAssert.True(M.ny = 13, "g[1, 2].y на своём месте");
		UnitAssert.True(M.nx = 3, "g[0, 2].y на своём месте");
		UnitAssert.True(M.count = 1 + 2 + 3 + 11 + 12 + 13, "новые элементы — ноль");
		UnitAssert.True(M.addr = M.width, "адрес элемента пересвязан по индексам")
	END TestGridByIndices;

	PROCEDURE TestGridShapeRefused*;
	(** Grid1 -> Grid3 (ADR 0166): двумерный массив стал одномерным — отказ swapShape с именем поля до любых изменений,
		Grid1 работает прежним состоянием (по линейному номеру g[1, 2] тихо стал бы g[5], g[0, 2] — g[2]). *)
		VAR k: ActorV.Kind; res: INTEGER; done: BOOLEAN;
	BEGIN
		NewRxKind(grid1, k); SpawnAll(k);
		Inc(refs[0], 7); Drain;
		done := ActorV.Swap(k, grid3, 1000, res);
		UnitAssert.True(~done & (res = ActorV.swapShape), "отказ: массив сменил число измерений");
		IF done THEN RETURN END;
		UnitAssert.True(ActorV.swapShapeField = "g", "причина — поле g");
		UnitAssert.True(Loaded(grid1), "Grid1 на месте");
		Get(refs[0]);
		UnitAssert.True((M.version = 21) & (M.ny = 13) & (M.nx = 3), "состояние прежнее")
	END TestGridShapeRefused;

	PROCEDURE TestGrid5DimsByIndices*;
	(** Grid4 -> Grid5 (ADR 0166): пятимерный массив (глубже прежнего предела 4) вырос — элемент g[i, 0, 0, 0, j]
		переносится по индексам, а не одним рядом по линейному номеру. *)
		VAR k: ActorV.Kind; res: INTEGER;
	BEGIN
		NewRxKind(grid4, k); SpawnAll(k);
		Inc(refs[0], 7); Drain;
		Get(refs[0]);
		UnitAssert.True((M.version = 24) & (M.ny = 13) & (M.nx = 3), "Grid4 считает");
		UnitAssert.True(ActorV.Swap(k, grid5, 1000, res) & (res = ActorV.ok), "замена сделана");
		Get(refs[0]);
		UnitAssert.True(M.version = 25, "отвечает Grid5");
		UnitAssert.True(M.ny = 13, "g[1, 0, 0, 0, 2].y на своём месте");
		UnitAssert.True(M.nx = 3, "g[0, 0, 0, 0, 2].y на своём месте");
		UnitAssert.True(M.count = 1 + 2 + 3 + 11 + 12 + 13, "новые элементы — ноль")
	END TestGrid5DimsByIndices;

	PROCEDURE TestSeqChainOverGrownArray*;
	(** Цепочка ActorSeq в состоянии (ADR 0117): Seq1 прочла 1 и 3 (×10); Seq1 -> Seq2 (поля переставлены, items
		вырос до 10 — по элементам): адрес источника в items, буферы и описатели пересвязаны, цепочка дочитывает 5 и 7
		кодом Seq2 (×100), затем кончается. *)
		VAR k: ActorV.Kind; res: INTEGER;
	BEGIN
		NewRxKind(seq1, k); SpawnAll(k); Drain;
		Inc(refs[2], 1); Inc(refs[2], 1); Drain;
		Get(refs[2]);
		UnitAssert.True((M.version = 21) & (M.nx = 30) & (M.added = 2) & (M.gone = 0), "Seq1 прочла 1, 3");
		UnitAssert.True(ActorV.Swap(k, seq2, 1000, res), "замена сделана");
		UnitAssert.True(res = ActorV.ok, "Seq1 выгружен");
		Kernel.Collect;
		Inc(refs[2], 1); Drain; Get(refs[2]);
		UnitAssert.True((M.version = 22) & (M.nx = 500), "цепочка продолжает кодом Seq2");
		Inc(refs[2], 1); Inc(refs[2], 1); Drain; Get(refs[2]);
		UnitAssert.True((M.nx = 700) & (M.added = 4) & (M.count = 5) & (M.gone = 0), "дочитала и кончилась")
	END TestSeqChainOverGrownArray;

	PROCEDURE TestSwapKindsTogether*;
	(** Два вида одного модуля V1 с живыми ячейками (ADR 0117): Swap одного отказывает swapInUse (тип у живых ячеек
		другого вида), SwapKinds заменяет оба разом, V1 выгружен. *)
		VAR k1, k2: ActorV.Kind; ks: ARRAY 2 OF ActorV.Kind; i, res: INTEGER; none: ActorV.Ref;
	BEGIN
		NewKind(k1); NewKind(k2); SpawnAll(k1);
		ActorV.Clear(none);
		FOR i := 0 TO cells - 1 DO ASSERT(ActorV.Spawn(k2, none, refs2[i]), 105) END;
		Inc(refs[0], 3); Inc(refs2[0], 4); Drain;
		UnitAssert.True(~ActorV.Swap(k1, v2, 1000, res) & (res = ActorV.swapInUse), "один вид — отказ");
		ks[0] := k1; ks[1] := k2;
		UnitAssert.True(ActorV.SwapKinds(ks, 2, v2, 1000, res), "оба вида разом");
		UnitAssert.True(res = ActorV.ok, "V1 выгружен");
		UnitAssert.True(~Loaded(v1), "V1 нет в мире");
		Get(refs[0]); UnitAssert.True((M.version = 2) & (M.count = 3), "первый вид — V2, счёт сохранён");
		Get(refs2[0]); UnitAssert.True((M.version = 2) & (M.count = 4), "второй вид — V2, счёт сохранён")
	END TestSwapKindsTogether;

	PROCEDURE NewAB (OUT ka, kb: ActorV.Kind);
		VAR res: INTEGER; none: ActorV.Ref;
	BEGIN
		ActorV.RegisterKindByName(k1, "A", ka, res); ASSERT(res = ActorV.ok, 100);
		ActorV.RegisterKindByName(k1, "B", kb, res); ASSERT(res = ActorV.ok, 100);
		ActorV.Clear(none);
		ASSERT(ActorV.Spawn(ka, none, refs[0]), 101); ASSERT(ActorV.Spawn(kb, none, refs2[0]), 101)
	END NewAB;

	PROCEDURE TestSwapKindsCrossRef*;
	(** Вид A держит адрес поля x ячейки вида B того же модуля (ADR 0142): SwapKinds K1 -> K2 (x в B сдвинулся)
		переводит адрес в новое место x той же ячейки B. *)
		VAR ka, kb: ActorV.Kind; ks: ARRAY 2 OF ActorV.Kind; res: INTEGER; e: M.Expose; l: M.Link; pk: M.Peek;
			old, want: S.ADDRESS;
	BEGIN
		NewAB(ka, kb);
		ASSERT(ActorV.Tell(refs2[0], e), 102); Drain; old := M.addr;
		ASSERT(ActorV.Tell(refs[0], l), 102); Drain;
		ks[0] := ka; ks[1] := kb;
		UnitAssert.True(ActorV.SwapKinds(ks, 2, k2, 1000, res) & (res = ActorV.ok), "оба вида заменены, K1 выгружен");
		M.addr := 0; ASSERT(ActorV.Tell(refs2[0], e), 102); Drain;
		UnitAssert.True(M.version = 2, "B — новый код"); want := M.addr;
		UnitAssert.True(want # old, "x в новом месте");
		M.addr := 0; ASSERT(ActorV.Tell(refs[0], pk), 102); Drain;
		UnitAssert.True(M.version = 2, "A — новый код");
		UnitAssert.True(M.addr = want, "адрес в A переведён в новое место x")
	END TestSwapKindsCrossRef;

	PROCEDURE TestSwapKindsWithHolder*;
	(** Вид A модуля Hold держит адрес поля x ячейки вида B модуля K1 (ADR 0154): SwapKindsWith(B, держатель A) K1 -> K2
		переводит адрес в A в новое место x; код A не меняется. *)
		VAR ka, kb: ActorV.Kind; ks, hs: ARRAY 1 OF ActorV.Kind; res: INTEGER; e: M.Expose; l: M.Link; pk: M.Peek;
			old, want: S.ADDRESS; none: ActorV.Ref;
	BEGIN
		ActorV.RegisterKindByName(hold, "A", ka, res); ASSERT(res = ActorV.ok, 100);
		ActorV.RegisterKindByName(k1, "B", kb, res); ASSERT(res = ActorV.ok, 100);
		ActorV.Clear(none);
		ASSERT(ActorV.Spawn(ka, none, refs[0]), 101); ASSERT(ActorV.Spawn(kb, none, refs2[0]), 101);
		ASSERT(ActorV.Tell(refs2[0], e), 102); Drain; old := M.addr;
		ASSERT(ActorV.Tell(refs[0], l), 102); Drain;
		ks[0] := kb; hs[0] := ka;
		UnitAssert.True(ActorV.SwapKindsWith(ks, 1, hs, 1, k2, 1000, res) & (res = ActorV.ok), "B заменён, K1 выгружен");
		M.addr := 0; ASSERT(ActorV.Tell(refs2[0], e), 102); Drain;
		UnitAssert.True(M.version = 2, "B — новый код"); want := M.addr;
		UnitAssert.True(want # old, "x в новом месте");
		M.addr := 0; ASSERT(ActorV.Tell(refs[0], pk), 102); Drain;
		UnitAssert.True(M.version = 7, "A — свой код");
		UnitAssert.True(M.addr = want, "адрес в A другого модуля переведён в новое место x")
	END TestSwapKindsWithHolder;

	PROCEDURE TestProcSwapKindsDeadline*;
	(** Срок тихой точки SwapKinds общий на все виды (ADR 0142): ячейка A занята 500 мс, ячейка B — 1300 мс, срок
		1000 мс — отказ swapBusy (срок на вид дал бы B ещё 1000 мс после A и замену); после — замена идёт. *)
		VAR ka, kb: ActorV.Kind; ks: ARRAY 2 OF ActorV.Kind; res: INTEGER; h: M.HangFor; t: LONGINT;
	BEGIN
		NewAB(ka, kb);
		UnitAssert.True(ActorV.StartWorkers(2), "нити запущены");
		M.count := 0; M.gone := 0;
		h.ms := 500; ASSERT(ActorV.Tell(refs[0], h), 102);
		h.ms := 1300; ASSERT(ActorV.Tell(refs2[0], h), 102);
		t := Services.Ticks() + 5000;
		WHILE ((M.count = 0) OR (M.gone = 0)) & (Services.Ticks() < t) DO ActorV.Yield END;
		UnitAssert.True((M.count = 1) & (M.gone = 1), "обе ячейки заняты");
		ks[0] := ka; ks[1] := kb;
		UnitAssert.True(~ActorV.SwapKinds(ks, 2, k2, 1000, res), "срок общий — отказ");
		UnitAssert.True(res = ActorV.swapBusy, "причина — срок");
		UnitAssert.True(Loaded(k1), "K1 на месте");
		UnitAssert.True(ActorV.Quiesce(5000), "отпущены");
		UnitAssert.True(ActorV.SwapKinds(ks, 2, k2, 5000, res) & (res = ActorV.ok), "без занятых — замена")
	END TestProcSwapKindsDeadline;

END Actor_devSwap.
