MODULE DemoFixSeqUndoSave;
(** Проверка: StdSequencer (StdWindows и Windows) и отмена за точкой сохранения. Undo уменьшал modLevel только
	пока он > 0, а стек отмены переживает сохранение (clearSeqOnSave = FALSE): ввести символ, сохранить, Undo —
	modLevel остаётся 0, окно чистое, хотя документ не совпадает с файлом, и закрывается без вопроса; Redo
	возвращает документ к файлу, но помечает его грязным. Сценарии: Undo/Redo через точку сохранения, новая
	операция и пустой сценарий после Undo за неё, обычные Undo/Redo без сохранения.
	До правки — "FAILED" в сценариях с Undo за точкой сохранения; после — "ok" во всех. *)

	IMPORT Dialog, Stores, Sequencers, Log;

	TYPE
		Store = POINTER TO RECORD (Stores.Store) END;
		Op = POINTER TO RECORD (Stores.Operation) END;

	VAR fails: INTEGER; mod: ARRAY 16 OF CHAR;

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

	PROCEDURE Edit (s: Sequencers.Sequencer; st: Store);
		VAR op: Op;
	BEGIN
		NEW(op); s.Do(st, "edit", op)
	END Edit;

	PROCEDURE Run;
		VAR s: Sequencers.Sequencer; st: Store; script: Stores.Operation;
	BEGIN
		NEW(st);
		(* без сохранения *)
		s := Sequencers.dir.New();
		Edit(s, st); Check("edit", s, TRUE);
		s.Undo; Check("edit, undo", s, FALSE);
		s.Redo; Check("edit, undo, redo", s, TRUE);
		(* Undo и Redo через точку сохранения *)
		s := Sequencers.dir.New();
		Edit(s, st); s.SetDirty(FALSE); Check("edit, save", s, FALSE);
		s.Undo; Check("edit, save, undo", s, TRUE);
		s.Redo; Check("edit, save, undo, redo", s, FALSE);
		s := Sequencers.dir.New();
		Edit(s, st); Edit(s, st); s.SetDirty(FALSE);
		s.Undo; s.Undo; Check("2 edits, save, 2 undo", s, TRUE);
		s.Redo; Check("2 edits, save, 2 undo, redo", s, TRUE);
		s.Redo; Check("2 edits, save, 2 undo, 2 redo", s, FALSE);
		(* новая операция после Undo за точку сохранения: точка недостижима *)
		s := Sequencers.dir.New();
		Edit(s, st); s.SetDirty(FALSE); s.Undo; Edit(s, st);
		Check("edit, save, undo, edit", s, TRUE);
		s.Undo; Check("edit, save, undo, edit, undo", s, TRUE);
		s.Undo; Check("edit, save, undo, edit, 2 undo", s, TRUE);
		(* пустой сценарий после Undo за точку сохранения *)
		s := Sequencers.dir.New();
		Edit(s, st); s.SetDirty(FALSE); s.Undo;
		s.BeginScript("empty", script); s.EndScript(script);
		Check("edit, save, undo, empty script", s, TRUE);
		s.Redo; Check("edit, save, undo, empty script, redo", s, FALSE);
		(* непустой сценарий после Undo за точку сохранения *)
		s := Sequencers.dir.New();
		Edit(s, st); s.SetDirty(FALSE); s.Undo;
		s.BeginScript("script", script); Edit(s, st); s.EndScript(script);
		Check("edit, save, undo, script", s, TRUE);
		s.Undo; Check("edit, save, undo, script, undo", s, TRUE);
		(* SetDirty(TRUE) после Undo за точку сохранения *)
		s := Sequencers.dir.New();
		Edit(s, st); s.SetDirty(FALSE); s.Undo; s.SetDirty(TRUE);
		Check("edit, save, undo, SetDirty(TRUE)", s, TRUE)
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

END DemoFixSeqUndoSave.
