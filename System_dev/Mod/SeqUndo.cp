MODULE System_devSeqUndo;
(** А21: StdSequencer (Windows и StdWindows) и отмена за точкой сохранения. Undo уменьшал modLevel только пока
	он > 0, а стек отмены переживает сохранение (clearSeqOnSave = FALSE): ввести символ, сохранить, Undo — окно
	чистое, хотя документ отличается от файла; Redo возвращает документ к файлу, но помечает его грязным.
	Секвенсор берётся из Sequencers.dir после Windows.Init / StdWindows.Init; SetDirty(FALSE) — сохранение. *)

	IMPORT Dialog, Stores, Sequencers, UnitAssert;

	TYPE
		Store = POINTER TO RECORD (Stores.Store) END;
		Op = POINTER TO RECORD (Stores.Operation) END;

	PROCEDURE (op: Op) Do;
	BEGIN
	END Do;

	PROCEDURE Edit (s: Sequencers.Sequencer; st: Store);
		VAR op: Op;
	BEGIN
		NEW(op); s.Do(st, "edit", op)
	END Edit;

	PROCEDURE Run (IN mod: ARRAY OF CHAR);
		VAR s: Sequencers.Sequencer; st: Store; script: Stores.Operation; res: INTEGER;
	BEGIN
		Dialog.Call(mod + ".Init", "", res);
		UnitAssert.EqualInt(0, res, "Init выполнен");
		NEW(st);
		s := Sequencers.dir.New();
		Edit(s, st); UnitAssert.True(s.Dirty(), "edit: грязный");
		s.Undo; UnitAssert.True(~s.Dirty(), "edit, undo: чистый");
		s.Redo; UnitAssert.True(s.Dirty(), "edit, undo, redo: грязный");

		s := Sequencers.dir.New();
		Edit(s, st); s.SetDirty(FALSE); UnitAssert.True(~s.Dirty(), "edit, save: чистый");
		s.Undo; UnitAssert.True(s.Dirty(), "edit, save, undo: грязный");
		s.Redo; UnitAssert.True(~s.Dirty(), "edit, save, undo, redo: чистый");

		s := Sequencers.dir.New();
		Edit(s, st); Edit(s, st); s.SetDirty(FALSE);
		s.Undo; s.Undo; UnitAssert.True(s.Dirty(), "2 edit, save, 2 undo: грязный");
		s.Redo; UnitAssert.True(s.Dirty(), "2 edit, save, 2 undo, redo: грязный");
		s.Redo; UnitAssert.True(~s.Dirty(), "2 edit, save, 2 undo, 2 redo: чистый");

		s := Sequencers.dir.New();	(* новая операция: точка сохранения недостижима *)
		Edit(s, st); s.SetDirty(FALSE); s.Undo; Edit(s, st);
		UnitAssert.True(s.Dirty(), "edit, save, undo, edit: грязный");
		s.Undo; UnitAssert.True(s.Dirty(), "edit, save, undo, edit, undo: грязный");
		s.Undo; UnitAssert.True(s.Dirty(), "edit, save, undo, edit, 2 undo: грязный");

		s := Sequencers.dir.New();	(* пустой сценарий снимает только своё приращение *)
		Edit(s, st); s.SetDirty(FALSE); s.Undo;
		s.BeginScript("empty", script); s.EndScript(script);
		UnitAssert.True(s.Dirty(), "edit, save, undo, пустой сценарий: грязный");
		s.Redo; UnitAssert.True(~s.Dirty(), "edit, save, undo, пустой сценарий, redo: чистый");

		s := Sequencers.dir.New();
		Edit(s, st); s.SetDirty(FALSE); s.Undo;
		s.BeginScript("script", script); Edit(s, st); s.EndScript(script);
		UnitAssert.True(s.Dirty(), "edit, save, undo, сценарий: грязный");
		s.Undo; UnitAssert.True(s.Dirty(), "edit, save, undo, сценарий, undo: грязный");

		s := Sequencers.dir.New();
		Edit(s, st); s.SetDirty(FALSE); s.Undo; s.SetDirty(TRUE);
		UnitAssert.True(s.Dirty(), "edit, save, undo, SetDirty(TRUE): грязный")
	END Run;

	PROCEDURE TestWindows*;
	BEGIN
		Run("Windows")
	END TestWindows;

	PROCEDURE TestStdWindows*;
	BEGIN
		Run("StdWindows")
	END TestStdWindows;

END System_devSeqUndo.
