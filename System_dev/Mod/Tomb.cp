MODULE System_devTomb;
(** Надгробия выгруженных модулей (ADR 0110): блок описателей выгруженного модуля освобождается после сборки, если на
	его типы не ссылается ни один блок кучи, и запись уходит из Kernel.modList; живой объект выгруженного типа держит
	надгробие. *)

	IMPORT Kernel, Meta, H := System_devTombHold, UnitAssert;

	CONST code = "System_devTombCode";

	PROCEDURE ListLen (): INTEGER;
		VAR m: Kernel.Module; n: INTEGER;
	BEGIN
		n := 0; m := Kernel.modList; WHILE m # NIL DO INC(n); m := m.next END; RETURN n
	END ListLen;

	PROCEDURE Tombs (): INTEGER;
	(* записей мишени в modList с refcnt < 0 *)
		VAR m: Kernel.Module; n: INTEGER; s: Kernel.Name;
	BEGIN
		n := 0; m := Kernel.modList;
		WHILE m # NIL DO
			IF m.refcnt < 0 THEN Kernel.GetModName(m, s); IF s = code THEN INC(n) END END;
			m := m.next
		END;
		RETURN n
	END Tombs;

	PROCEDURE Cycle;
		VAR m: Kernel.Module;
	BEGIN
		m := Kernel.ThisMod(code); ASSERT(m # NIL, 100); ASSERT(m.refcnt = 0, 101);
		Kernel.UnloadMod(m); ASSERT(m.refcnt < 0, 102)
	END Cycle;

	PROCEDURE TestProcLoadUnloadNoGrowth*;
	(** 1000 циклов загрузка/выгрузка: Kernel.Used и длина modList не растут. *)
		VAR i, len0: INTEGER; used0: LONGINT;
	BEGIN
		H.make := FALSE; H.keep := NIL;
		Cycle; Kernel.Collect;
		len0 := ListLen(); used0 := Kernel.Used();
		FOR i := 1 TO 1000 DO Cycle; IF i MOD 50 = 0 THEN Kernel.Collect END END;
		Kernel.Collect;
		UnitAssert.True(Tombs() = 0, "надгробий мишени нет");
		UnitAssert.True(ListLen() = len0, "длина modList прежняя");
		UnitAssert.True(Kernel.Used() <= used0, "память модулей не растёт")
	END TestProcLoadUnloadNoGrowth;

	PROCEDURE TestProcLiveObjectKeepsTomb*;
	(** Объект выгруженного типа жив — надгробие держится; умер — освобождается. *)
	BEGIN
		H.make := TRUE; H.keep := NIL;
		Cycle; H.make := FALSE;
		UnitAssert.True(H.keep # NIL, "объект создан");
		Kernel.Collect;
		UnitAssert.True(Tombs() = 1, "живой объект держит надгробие");
		H.keep := NIL; Kernel.Collect;
		UnitAssert.True(Tombs() = 0, "без объекта надгробие освобождено")
	END TestProcLiveObjectKeepsTomb;

	PROCEDURE TestProcMetaItemAfterRelease*;
	(** Meta.Item держит Module и описатель типа вне кучи (ADR 0112): после выгрузки и освобождения надгробия Valid
		отвечает FALSE и не читает освобождённый блок; Kernel.ModLive/TypeLive — по записи блока. *)
		VAR mi, vi, ti: Meta.Item; m: Kernel.Module; t: Kernel.Type;
	BEGIN
		H.make := FALSE; H.keep := NIL;
		Meta.Lookup(code, mi); UnitAssert.True(mi.Valid(), "модуль найден");
		mi.Lookup("v", vi); mi.Lookup("R", ti);
		UnitAssert.True(vi.Valid() & ti.Valid(), "элементы живы");
		m := Kernel.ThisMod(code); t := Kernel.ThisType(m, "R");
		UnitAssert.True(Kernel.ModLive(m) & Kernel.TypeLive(t), "живы по ядру");
		ASSERT(m.refcnt = 0, 100); Kernel.UnloadMod(m); ASSERT(m.refcnt < 0, 101);
		UnitAssert.True(~Kernel.ModLive(m) & ~Kernel.TypeLive(t), "выгружен — не жив до сборки");
		Kernel.Collect;
		UnitAssert.True(Tombs() = 0, "надгробие освобождено");
		UnitAssert.True(~Kernel.ModLive(m) & ~Kernel.TypeLive(t), "после освобождения — не жив");
		UnitAssert.True(~mi.Valid() & ~vi.Valid() & ~ti.Valid(), "элементы недействительны")
	END TestProcMetaItemAfterRelease;

END System_devTomb.
