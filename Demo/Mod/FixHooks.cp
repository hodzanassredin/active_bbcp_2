MODULE DemoFixHooks;
(** Проверка: выгрузка модуля Std* не оставляет в чужих модулях ссылки на освобождённый код.
	StdDebug ставит Kernel.InstallTrapViewer, StdFilesBrowser — Dialog.SetStdGetHook;
	StdStdCFrames — StdCFrames.SetDir и StdCFrames.setFocus, снять их нечем, модуль закреплён Kernel.PinMod;
	у первых двух нет CLOSE, и после Kernel.UnloadMod обработчик или объект-хук указывает в выгруженный модуль, а следующий
	трап или вызов хука исполняет освобождённую память.
	Проверка: после выгрузки обходятся переменные всех загруженных модулей — слово в диапазоне кода выгруженного
	модуля (процедурные переменные) и глобальный указатель на объект с описателем типа выгруженного модуля
	(объекты-хуки). До правки для каждого модуля печатается "FAILED: dangling hook"; после — "ok" по каждому. *)

IMPORT SYSTEM, Kernel, Log;

CONST wordSize = SIZE(SYSTEM.ADDRESS);

PROCEDURE CountCodeRefs (m: Kernel.Module; lo, hi: SYSTEM.ADDRESS): INTEGER;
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
	VAR p: Kernel.Module; i: INTEGER; w, tg: SYSTEM.ADDRESS; t: Kernel.Type; n: INTEGER;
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

PROCEDURE Check (IN name: ARRAY OF CHAR; VAR bad: BOOLEAN);
	VAR m: Kernel.Module; lo, hi: SYSTEM.ADDRESS; left: INTEGER;
BEGIN
	m := Kernel.ThisMod(name);
	IF m = NIL THEN Log.String(name); Log.String(": FAILED, module not loaded"); Log.Ln; bad := TRUE; RETURN END;
	lo := m.code; hi := m.code + m.csize;
	Kernel.UnloadMod(m);
	Kernel.Collect;
	IF Kernel.ThisLoadedMod(name) # NIL THEN
		Log.String(name); Log.String(": ok, not unloaded (pinned)"); Log.Ln
	ELSE
		left := CountCodeRefs(m, lo, hi) + CountHookObjects(m);
		IF left = 0 THEN Log.String(name); Log.String(": ok, no dangling hook")
		ELSE
			Log.String(name); Log.String(": FAILED: dangling hook, references left: "); Log.Int(left); bad := TRUE
		END;
		Log.Ln
	END
END Check;

PROCEDURE Do*;
	VAR bad: BOOLEAN;
BEGIN
	bad := FALSE;
	Check("StdDebug", bad);
	Check("StdFilesBrowser", bad);
	Check("StdStdCFrames", bad);	(* хук нечем снять: модуль закреплён (Kernel.PinMod), выгрузка отказывает *)
	IF ~bad THEN Log.String("all ok"); Log.Ln END
END Do;

END DemoFixHooks.
