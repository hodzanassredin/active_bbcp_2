MODULE System_devPins;
(** Закрепление модулей (Kernel.PinMod, ADR 0119): модуль, поставивший хук, который нельзя снять, не выгружается и
	CLOSE не зовёт; опись модулей хоста и оболочки — каждый загруженный либо снимает хук в CLOSE, либо закреплён. *)

	IMPORT Kernel, H := System_devPinHold, UnitAssert;

	CONST code = "System_devPinCode"; free = "System_devPinFree";

	PROCEDURE TestProcPinnedNotUnloaded*;
	(** Закреплённый модуль остаётся загруженным, CLOSE не звался, причина доступна; без закрепления — выгружается. *)
		VAR m: Kernel.Module; why: ARRAY 160 OF CHAR;
	BEGIN
		H.closed := FALSE;
		m := Kernel.ThisMod(code); UnitAssert.True((m # NIL) & (m.refcnt = 0), "мишень загружена");
		UnitAssert.True(Kernel.PinReason(m, why), "закреплена");
		UnitAssert.True(why = "System_devPinCode: test hook", "причина");
		Kernel.UnloadMod(m);
		UnitAssert.True(Kernel.ThisLoadedMod(code) # NIL, "закреплённая не выгружена");
		UnitAssert.True(~H.closed, "CLOSE закреплённой не звался")
	END TestProcPinnedNotUnloaded;

	PROCEDURE TestProcUnpinnedUnloaded*;
	(** Положительный контроль: модуль без закрепления выгружается, CLOSE отработал. *)
		VAR m: Kernel.Module; why: ARRAY 160 OF CHAR;
	BEGIN
		H.closed := FALSE;
		m := Kernel.ThisMod(free); UnitAssert.True((m # NIL) & (m.refcnt = 0), "мишень загружена");
		UnitAssert.True(~Kernel.PinReason(m, why), "не закреплена");
		Kernel.UnloadMod(m);
		UnitAssert.True(Kernel.ThisLoadedMod(free) = NIL, "незакреплённая выгружена");
		UnitAssert.True(H.closed, "CLOSE отработал")
	END TestProcUnpinnedUnloaded;

	PROCEDURE Hooked (IN name: ARRAY OF CHAR; VAR n: INTEGER);
	(* загруженный модуль с хуком: CLOSE есть или модуль закреплён *)
		VAR m: Kernel.Module; why: ARRAY 160 OF CHAR;
	BEGIN
		m := Kernel.ThisLoadedMod(name);
		IF m # NIL THEN
			INC(n);
			UnitAssert.True((m.term # NIL) OR Kernel.PinReason(m, why), "модуль с хуком без CLOSE закреплён")
		END
	END Hooked;

	PROCEDURE TestProcInventory*;
	(** Опись ADR 0116/0117: из модулей, ставящих хуки, загруженные в этом мире — с CLOSE или закреплены. Модули, которых в
		мире нет (Win в Linux и наоборот), пропускаются. *)
		VAR n: INTEGER;
	BEGIN
		n := 0;
		Hooked("Views", n); Hooked("StdDocuments", n); Hooked("StdTabViews", n); Hooked("StdTiles", n);
		Hooked("StdLog", n); Hooked("LinBackends", n); Hooked("LinConsole", n); Hooked("StdDebug", n); Hooked("StdDialog", n); Hooked("StdFilesBrowser", n);
		Hooked("StdLoader", n); Hooked("StdMenus", n); Hooked("StdStdCFrames", n); Hooked("StdColorDialog", n);
		Hooked("StdInterpreter", n); Hooked("StdWindows", n); Hooked("Documents", n); Hooked("Loop", n);
		Hooked("ConsFonts", n); Hooked("ConsLog", n); Hooked("ConsWindows", n); Hooked("MdiShowHook", n);
		Hooked("LinDates", n); Hooked("LinDialog", n); Hooked("LinIntDialog", n); Hooked("LinFiles", n);
		Hooked("LinFiles64", n); Hooked("LinFonts", n); Hooked("LinGui", n); Hooked("LinInit", n);
		Hooked("LinKernel", n); Hooked("LinLang", n); Hooked("LinPorts", n); Hooked("LinMechanisms", n);
		Hooked("LinRegistry", n);
		Hooked("WinDates", n); Hooked("WinDialog", n); Hooked("WinIntDialog", n); Hooked("WinFiles", n);
		Hooked("WinFiles64", n); Hooked("WinFonts", n); Hooked("WinGui", n); Hooked("WinInit", n);
		Hooked("WinBackends", n); Hooked("WinWindows", n); Hooked("WinCFrames", n); Hooked("WinMechanisms", n);
		Hooked("WinPictures", n); Hooked("WinPrinters", n); Hooked("WinConsole", n); Hooked("WinShowHook", n);
		UnitAssert.True(n >= 3, "в мире есть модули из описи")
	END TestProcInventory;

END System_devPins.
