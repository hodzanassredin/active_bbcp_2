MODULE DemoFixSeqTrapDirty;
(** Проверка: StdSequencer (StdWindows и Windows) после трапа внутри сценария. Первый вызов секвенсора после
	трапа (CanUndo из охраны меню, BeginScript, Do...) делает Reset; если трап был внутри сценария
	(nestLevel # 0), Reset обнулял modLevel: документ с несохранёнными правками, сделанными до сценария или
	внутри него, становился чистым и закрывался без вопроса о сохранении. Трап настоящий (HALT внутри
	Kernel.Try), поэтому в выводе есть отчёт о трапе — это ожидаемо (по одному на сценарий).
	До правки — "FAILED" в сценариях с правками; после — "all ok". *)

	IMPORT SYSTEM, Kernel, Dialog, Stores, Sequencers, Log;

	TYPE
		Store = POINTER TO RECORD (Stores.Store) END;
		Op = POINTER TO RECORD (Stores.Operation) END;

	VAR fails: INTEGER; mod: ARRAY 16 OF CHAR;
		seq: Sequencers.Sequencer; st: Store; editInside: BOOLEAN;

	PROCEDURE (op: Op) Do;
	BEGIN
	END Do;

	PROCEDURE Check (IN what: ARRAY OF CHAR; s: Sequencers.Sequencer; dirty: BOOLEAN);
	BEGIN
		Log.String(mod); Log.String(": "); Log.String(what); Log.String(": ");
		IF s.Dirty() = dirty THEN Log.String("ok")
		ELSE Log.String("FAILED, Dirty() = "); Log.Bool(s.Dirty()); INC(fails)
		END;
		Log.Ln
	END Check;

	PROCEDURE Edit (s: Sequencers.Sequencer);
		VAR op: Op;
	BEGIN
		NEW(op); s.Do(st, "edit", op)
	END Edit;

	PROCEDURE TrappingScript (a, b, c: SYSTEM.ADDRESS);
		VAR script: Stores.Operation;
	BEGIN
		seq.BeginScript("script", script);
		IF editInside THEN Edit(seq) END;
		HALT(99)
	END TrappingScript;

	PROCEDURE TrapIn (s: Sequencers.Sequencer; inside: BOOLEAN);
		VAR n: INTEGER; ok: BOOLEAN;
	BEGIN
		seq := s; editInside := inside; n := Kernel.trapCount;
		Kernel.Try(TrappingScript, 0, 0, 0);
		IF Kernel.trapCount = n THEN Log.String("no trap: FAILED"); Log.Ln; INC(fails) END;
		ok := s.CanUndo()	(* first call after the trap: Reset *)
	END TrapIn;

	PROCEDURE Run;
		VAR s: Sequencers.Sequencer;
	BEGIN
		NEW(st);
		s := Sequencers.dir.New();
		Edit(s); Check("edit", s, TRUE);
		TrapIn(s, FALSE); Check("edit, trapped script", s, TRUE);
		s := Sequencers.dir.New();
		TrapIn(s, FALSE); Check("clean, trapped empty script", s, FALSE);
		s := Sequencers.dir.New();
		TrapIn(s, TRUE); Check("clean, trapped script with edit", s, TRUE);
		s.SetDirty(FALSE); Check("clean, trapped script with edit, save", s, FALSE);
		s := Sequencers.dir.New();
		Edit(s); s.SetDirty(FALSE);
		TrapIn(s, FALSE); Check("edit, save, trapped empty script", s, FALSE)
	END Run;

	PROCEDURE Do*;
		VAR res: INTEGER;
	BEGIN
		fails := 0;
		mod := "Windows"; Dialog.Call("Windows.Init", "", res);
		IF res = 0 THEN Run ELSE Log.String("Windows.Init: FAILED"); Log.Ln; INC(fails) END;
		mod := "StdWindows"; Dialog.Call("StdWindows.Init", "", res);
		IF res = 0 THEN Run ELSE Log.String("StdWindows.Init: FAILED"); Log.Ln; INC(fails) END;
		IF fails = 0 THEN Log.String("all ok") ELSE Log.String("FAILED: "); Log.Int(fails) END;
		Log.Ln
	END Do;

END DemoFixSeqTrapDirty.
