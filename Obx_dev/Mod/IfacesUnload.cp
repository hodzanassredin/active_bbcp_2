MODULE Obx_devIfacesUnload;
(** Выгрузка ObxPoints: CLOSE снимает регистрацию; старый kind — ловушка 21; повторная загрузка — тот же слот, новое поколение. *)

	IMPORT Kernel, Meta, UnitAssert, Ifaces := IfaceIfaces, Printables := ObxPrintables;

	CONST pts = "ObxPoints";

	TYPE Rec = RECORD x: INTEGER END;

	VAR old: Ifaces.Kind; r: Rec;

	PROCEDURE PrintOld;
	BEGIN
		Printables.Print(old, r)
	END PrintOld;

	PROCEDURE Demo (): BOOLEAN;
		VAR mi, it: Meta.Item; ok: BOOLEAN;
	BEGIN
		Meta.Lookup(pts, mi); mi.Lookup("Demo", it); it.Call(ok); RETURN ok
	END Demo;

	PROCEDURE TestProcUnloadReload*;
		VAR mi: Meta.Item; m: Kernel.Module; nk: Ifaces.Kind;
	BEGIN
		Meta.Lookup(pts, mi); UnitAssert.True(mi.Valid(), "ObxPoints загружен");
		UnitAssert.True(Printables.Find("Points.Point", old), "зарегистрирован");
		UnitAssert.True(Demo(), "Demo до выгрузки");
		m := Kernel.ThisLoadedMod(pts); ASSERT(m # NIL, 100);
		UnitAssert.EqualInt(0, m.refcnt, "никто не импортирует");
		Kernel.UnloadMod(m);
		UnitAssert.True(~Kernel.ModLive(m), "выгружен");
		UnitAssert.True(~Printables.Find("Points.Point", nk), "CLOSE снял регистрацию");
		UnitAssert.Traps(PrintOld, "старый kind после выгрузки");
		UnitAssert.EqualInt(21, Kernel.err, "ловушка 21");
		Kernel.Collect;
		Meta.Lookup(pts, mi); UnitAssert.True(mi.Valid(), "загружен снова");
		UnitAssert.True(Printables.Find("Points.Point", nk), "зарегистрирован снова");
		UnitAssert.EqualInt(old.iface, nk.iface, "тот же реестр");
		UnitAssert.EqualInt(old.slot, nk.slot, "тот же слот");
		UnitAssert.EqualInt(old.gen + 1, nk.gen, "новое поколение");
		UnitAssert.True(Demo(), "новый kind работает (Demo)");
		UnitAssert.Traps(PrintOld, "старый kind после перезагрузки");
		UnitAssert.EqualInt(21, Kernel.err, "ловушка 21 после перезагрузки")
	END TestProcUnloadReload;

END Obx_devIfacesUnload.
