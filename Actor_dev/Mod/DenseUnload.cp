MODULE Actor_devDenseUnload;
(** Сторож выгрузки ActorDense (ADR 0112): открытый вид держит код и описатели модуля своего типа состояния.
	Без сторожа UnloadMod выгружал модуль, а Spawn/Run звали Receive в освобождённом коде. *)

	IMPORT Kernel, Meta, UnitAssert;

	CONST code = "Actor_devDenseUnloadCode";

	PROCEDURE TestProcOpenKindBlocksUnload*;
		VAR mi, it: Meta.Item; m: Kernel.Module; ok: BOOLEAN;
	BEGIN
		Meta.Lookup(code, mi); UnitAssert.True(mi.Valid(), "мишень загружена");
		m := Kernel.ThisLoadedMod(code); ASSERT(m # NIL, 100); ASSERT(m.refcnt = 0, 101);
		Kernel.UnloadMod(m);
		UnitAssert.True(Kernel.ModLive(m), "открытый вид: выгрузка отвергнута");
		mi.Lookup("CloseKind", it); it.Call(ok); UnitAssert.True(ok, "вид закрыт");
		Kernel.UnloadMod(m);
		UnitAssert.True(~Kernel.ModLive(m), "вид закрыт: модуль выгружен");
		Kernel.Collect;
		UnitAssert.True(~mi.Valid(), "элемент модуля недействителен")
	END TestProcOpenKindBlocksUnload;

END Actor_devDenseUnload.
