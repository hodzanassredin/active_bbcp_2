MODULE Actor_devGrainUnload;
(** Сторож выгрузки ActorVGrain (ADR 0112): вид виртуальных акторов без живых ячеек держит модуль своей сохраняемой
	части. Без сторожа модуль выгружался (у ActorV нет живых ячеек), и активация звала Handle в освобождённом коде. *)

	IMPORT Kernel, Meta, UnitAssert;

	CONST code = "Actor_devGrainUnloadCode";

	PROCEDURE TestProcKindBlocksUnload*;
		VAR mi: Meta.Item; m: Kernel.Module;
	BEGIN
		Meta.Lookup(code, mi); UnitAssert.True(mi.Valid(), "мишень загружена");
		m := Kernel.ThisLoadedMod(code); ASSERT(m # NIL, 100); ASSERT(m.refcnt = 0, 101);
		Kernel.UnloadMod(m);
		UnitAssert.True(Kernel.ModLive(m), "вид зарегистрирован: выгрузка отвергнута")
	END TestProcKindBlocksUnload;

END Actor_devGrainUnload.
