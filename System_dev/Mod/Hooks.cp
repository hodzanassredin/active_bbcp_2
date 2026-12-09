MODULE System_devHooks;
(** Выгрузка модуля, поставившего хук, не оставляет висячего хука (ADR 0119): либо модуль снял хук в CLOSE, либо
	выгрузка отказана. Порча, которую ловит тест: модуль без CLOSE выгружен — процедурная переменная чужого модуля
	указывает в освобождённый код, объект-хук чужого модуля имеет тип выгруженного модуля.

	Проверка после UnloadMod — обход переменных всех загруженных модулей: слово в диапазоне кода выгруженного модуля
	(процедурные переменные) и глобальный указатель на объект, описатель типа которого принадлежит выгруженному модулю
	(объекты-хуки). Модули берутся по имени (Kernel.ThisMod), никто из них не импортирует их в тесте. *)

	IMPORT SYSTEM, Kernel, Dialog, Librarian, UnitAssert;

	CONST wordSize = SIZE(SYSTEM.ADDRESS);

	VAR negLo, negHi: SYSTEM.ADDRESS;	(* диапазон кода выгружаемого модуля с обратным знаком (см. Unload) *)

	PROCEDURE CountCodeRefs (m: Kernel.Module; lo, hi: SYSTEM.ADDRESS): INTEGER;
	(* слов в переменных живых модулей, указывающих в [lo, hi) *)
		VAR p: Kernel.Module; a, e, w: SYSTEM.ADDRESS; n: INTEGER;
	BEGIN
		n := 0; p := Kernel.modList;
		WHILE p # NIL DO
			IF (p.refcnt >= 0) & (p # m) & (p.dsize > 0) & (p.data # 0) & Kernel.IsReadable(p.data, p.data + p.dsize) THEN
				a := p.data; e := p.data + p.dsize - wordSize;
				WHILE a <= e DO
					SYSTEM.GET(a, w);
					IF (w >= lo) & (w < hi) THEN INC(n) END;
					INC(a, wordSize)
				END
			END;
			p := p.next
		END;
		RETURN n
	END CountCodeRefs;

	PROCEDURE CountHookObjects (m: Kernel.Module): INTEGER;
	(* глобальных указателей на объекты, чей описатель типа принадлежит m *)
		VAR p: Kernel.Module; i: INTEGER; a, w, tg: SYSTEM.ADDRESS; t: Kernel.Type; n: INTEGER;
	BEGIN
		n := 0; p := Kernel.modList;
		WHILE p # NIL DO
			IF (p.refcnt >= 0) & (p # m) & (p.varBase # 0) THEN
				i := 0;
				WHILE i < p.nofptrs DO
					SYSTEM.GET(p.varBase + p.ptrs[i], w);
					IF (w # 0) & (w MOD wordSize = 0) & Kernel.IsReadable(w - wordSize, w) THEN
						SYSTEM.GET(w - wordSize, tg);
						tg := tg - tg MOD 8;
						IF (tg # 0) & Kernel.IsReadable(tg, tg + 4 * wordSize) THEN
							t := SYSTEM.VAL(Kernel.Type, tg);
							IF t.mod = m THEN INC(n) END
						END
					END;
					INC(i)
				END
			END;
			p := p.next
		END;
		RETURN n
	END CountHookObjects;

	PROCEDURE Unload (IN name: ARRAY OF CHAR; OUT loaded: BOOLEAN; OUT left: INTEGER);
	(* Загрузить модуль, выгрузить, посчитать висячее. loaded — модуль остался (выгрузка отказана).
		Диапазон кода хранится в глобальных negLo/negHi с обратным знаком, а не в локальных: консервативный сбор кладёт
		слова живых рамок стека в Kernel.candidates, и адрес кода в рамке этой процедуры был бы ложной ссылкой в данных
		Kernel (i386). *)
		VAR m: Kernel.Module;
	BEGIN
		loaded := FALSE; left := 0;
		m := Kernel.ThisMod(name);
		IF m = NIL THEN RETURN END;
		UnitAssert.True(m.refcnt = 0, "модуль никто не импортирует");
		negLo := -m.code; negHi := -(m.code + m.csize);
		Kernel.UnloadMod(m);
		Kernel.Collect;
		IF Kernel.ThisLoadedMod(name) # NIL THEN loaded := TRUE
		ELSE left := CountCodeRefs(m, -negLo, -negHi) + CountHookObjects(m)
		END
	END Unload;

	PROCEDURE UnloadFree (IN name: ARRAY OF CHAR);
	(* выгрузить загруженный модуль, которого никто не импортирует *)
		VAR m: Kernel.Module;
	BEGIN
		m := Kernel.ThisLoadedMod(name);
		IF (m # NIL) & (m.refcnt = 0) THEN Kernel.UnloadMod(m) END
	END UnloadFree;

	PROCEDURE Check (IN name: ARRAY OF CHAR);
		VAR loaded: BOOLEAN; left: INTEGER;
	BEGIN
		UnitAssert.True(Kernel.ThisLoadedMod("Kernel").dsize > 0, "данные Kernel видны обходу");
		Unload(name, loaded, left);
		UnitAssert.True(loaded OR (left = 0), "выгрузка не оставила висячего хука")
	END Check;

	PROCEDURE TestProcStdDebugUnload*;
	(** StdDebug ставит Kernel.InstallTrapViewer: после выгрузки обработчик ловушек не указывает в освобождённый код. *)
	BEGIN
		Check("StdDebug")
	END TestProcStdDebugUnload;

	PROCEDURE TestProcStdFilesBrowserUnload*;
	(** StdFilesBrowser ставит Dialog.SetStdGetHook: после выгрузки объект-хук не имеет типа выгруженного модуля. *)
	BEGIN
		Check("StdFilesBrowser")
	END TestProcStdFilesBrowserUnload;

	PROCEDURE TestProcDevLibrarianUnload*;
	(** DevLibrarian.EnableDevLib ставит Librarian.SetLib объект своего типа: после выгрузки DevLibrarian библиотекарь —
		снова Librarian.stdLib, объекта с типом выгруженного модуля в переменных не остаётся. *)
		VAR res: INTEGER;
	BEGIN
		Dialog.Call("DevLibrarian.EnableDevLib('', 'Mod')", "", res);
		UnitAssert.EqualInt(0, res, "команда выполнена интерпретатором");
		UnitAssert.True(Librarian.lib # Librarian.stdLib, "библиотекарь DevLibrarian поставлен");
		(* консоль при старте зовёт DevCompiler.InitLogMarks: DevCompiler и DevCompiler64 держат DevLibrarian *)
		UnloadFree("DevCompiler"); UnloadFree("DevCompiler64");
		Check("DevLibrarian");
		UnitAssert.True(Kernel.ThisLoadedMod("DevLibrarian") = NIL, "DevLibrarian выгружен");
		UnitAssert.True(Librarian.lib = Librarian.stdLib, "библиотекарь возвращён к stdLib")
	END TestProcDevLibrarianUnload;

END System_devHooks.
