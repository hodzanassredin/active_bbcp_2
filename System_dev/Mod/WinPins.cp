MODULE System_devWinPins;
(** Закрепление модулей Win* i386 (Kernel.PinMod, ADR 0119): каждый модуль хоста Windows, который собирает обычный
	компилятор (без COM), загружается в консольном мире Windows i386, закреплён и не выгружается. Только для мира Windows
	(tools/test-win32.sh): на Linux этих модулей нет, тест в tools/tests.txt не входит. *)

	IMPORT Kernel, UnitAssert;

	PROCEDURE Pinned (IN name: ARRAY OF CHAR);
		VAR m: Kernel.Module; why, msg: ARRAY 160 OF CHAR;
	BEGIN
		m := Kernel.ThisMod(name);
		msg := name + ": загружен"; UnitAssert.True(m # NIL, msg);
		IF m # NIL THEN
			msg := name + ": закреплён"; UnitAssert.True(Kernel.PinReason(m, why), msg);
			msg := name + ": причина с именем модуля"; UnitAssert.True(why$ # "", msg);
			IF m.refcnt = 0 THEN
				Kernel.UnloadMod(m);
				msg := name + ": не выгружен"; UnitAssert.True(Kernel.ThisLoadedMod(name) # NIL, msg)
			END
		END
	END Pinned;

	PROCEDURE TestProcWinHostPinned*;
	(** Модули Win* с хуком без CLOSE (опись ADR 0119), собранные для i386, закреплены. *)
	BEGIN
		Pinned("WinFiles"); Pinned("WinFiles64"); Pinned("WinConsole"); Pinned("WinDates"); Pinned("WinIntDialog");
		Pinned("WinGui"); Pinned("WinFonts"); Pinned("WinShowHook"); Pinned("WinPrinters"); Pinned("WinDialog");
		Pinned("WinCFrames")
	END TestProcWinHostPinned;

END System_devWinPins.
