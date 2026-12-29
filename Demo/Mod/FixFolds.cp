MODULE DemoFixFolds;
(** Проверка: StdFolds на тексте с непарным сгибом (половина пары после удаления, вставки или копирования).
	FlipNested по непарному левому сгибу читал за концом текста (ReadNext даёт NIL) и обращался к fold.leftSide;
	ExpandFolds(nested = FALSE) после Flip непарного левого сгиба брал r.context при r = NIL; CollapseFolds по
	непарному правому сгибу звал GetPair(l, ...) при l = NIL. Сценарии с парой: Flip; Flip возвращает текст,
	FlipNested раскрывает и сворачивает вложенные.
	До правки — "FAILED (trap)" в сценариях с непарным сгибом; после — "ok" во всех. *)

	IMPORT SYSTEM, Kernel, Views, TextModels, StdFolds, Log;

	VAR fails, scen: INTEGER; done: BOOLEAN;

	PROCEDURE Left (collapsed: BOOLEAN): StdFolds.Fold;
	BEGIN
		RETURN StdFolds.dir.New(collapsed, "f", TextModels.dir.New())
	END Left;

	PROCEDURE Right (collapsed: BOOLEAN): StdFolds.Fold;
	BEGIN
		RETURN StdFolds.dir.New(collapsed, "", NIL)
	END Right;

	PROCEDURE Put (t: TextModels.Model; v: Views.View; IN s: ARRAY OF CHAR);
		VAR wr: TextModels.Writer; i: INTEGER;
	BEGIN
		wr := t.NewWriter(NIL); wr.SetPos(t.Length());
		IF v # NIL THEN wr.WriteView(v, Views.undefined, Views.undefined) END;
		i := 0; WHILE s[i] # 0X DO wr.WriteChar(s[i]); INC(i) END
	END Put;

	PROCEDURE Collapsed (t: TextModels.Model): INTEGER;
		(* число свёрнутых сгибов в видимом тексте *)
		VAR rd: TextModels.Reader; v: Views.View; n: INTEGER;
	BEGIN
		n := 0; rd := t.NewReader(NIL); rd.ReadView(v);
		WHILE v # NIL DO
			IF (v IS StdFolds.Fold) & v(StdFolds.Fold).collapsed THEN INC(n) END;
			rd.ReadView(v)
		END;
		RETURN n
	END Collapsed;

	PROCEDURE First (t: TextModels.Model): StdFolds.Fold;
		VAR rd: TextModels.Reader; v: Views.View;
	BEGIN
		rd := t.NewReader(NIL); rd.ReadView(v); RETURN v(StdFolds.Fold)
	END First;

	PROCEDURE Run (a, b, c: SYSTEM.ADDRESS);
		VAR t: TextModels.Model; l, r, l2, r2: StdFolds.Fold; len: INTEGER;
	BEGIN
		t := TextModels.dir.New();
		CASE scen OF
		| 0: l := Left(FALSE); Put(t, NIL, "ab"); Put(t, l, "cd"); l.FlipNested
		| 1: l := Left(TRUE); Put(t, l, "cd"); l.FlipNested
		| 2: l := Left(TRUE); Put(t, l, "cd"); StdFolds.ExpandFolds(t, FALSE, "")
		| 3: r := Right(FALSE); Put(t, NIL, "ab"); Put(t, r, "cd"); StdFolds.CollapseFolds(t, TRUE, "")
		| 4: r := Right(FALSE); Put(t, r, "cd"); StdFolds.CollapseFolds(t, FALSE, "")
		| 5: r := Right(FALSE); Put(t, r, "cd"); r.FlipNested
		| 6: l := Left(FALSE); r := Right(FALSE); Put(t, l, "abc"); Put(t, r, "");
			len := t.Length(); l.Flip; ASSERT(t.Length() = 2, 60); ASSERT(l.collapsed & r.collapsed, 61);
			l.Flip; ASSERT(t.Length() = len, 62); ASSERT(~l.collapsed & ~r.collapsed, 63)
		| 7: l := Left(FALSE); r := Right(FALSE); l2 := Left(FALSE); r2 := Right(FALSE);
			Put(t, l, "a"); Put(t, l2, "b"); Put(t, r2, "c"); Put(t, r, "");
			len := t.Length();
			l.FlipNested; ASSERT(t.Length() = 2, 70); ASSERT(Collapsed(t) = 2, 71);
			First(t).FlipNested; ASSERT(t.Length() = len, 72); ASSERT(Collapsed(t) = 0, 73);
			StdFolds.CollapseFolds(t, TRUE, ""); ASSERT(t.Length() = 2, 74);
			StdFolds.ExpandFolds(t, TRUE, ""); ASSERT(t.Length() = len, 75); ASSERT(Collapsed(t) = 0, 76)
		| 8: l := Left(FALSE); r := Right(FALSE); Put(t, l, "a"); Put(t, r, "b"); Put(t, Left(TRUE), "c");
			StdFolds.ExpandFolds(t, FALSE, ""); StdFolds.CollapseFolds(t, FALSE, ""); l.FlipNested
		END;
		done := TRUE
	END Run;

	PROCEDURE Do*;
	BEGIN
		fails := 0;
		FOR scen := 0 TO 8 DO
			done := FALSE; Kernel.Try(Run, 0, 0, 0);
			Log.String("scenario "); Log.Int(scen); Log.String(": ");
			IF done THEN Log.String("ok") ELSE Log.String("FAILED (trap)"); INC(fails) END;
			Log.Ln
		END;
		IF fails = 0 THEN Log.String("all ok") ELSE Log.String("FAILED: "); Log.Int(fails) END;
		Log.Ln
	END Do;

END DemoFixFolds.
