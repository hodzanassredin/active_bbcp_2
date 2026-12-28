MODULE DemoFixCheckChartsLabel;
(** Проверка: CheckCharts.Logos.HandlePropMsg, ветка Controls.Prop с меткой. term = LEN(LogosStr) = 64:
	p.label[64] := 0X оставляет 64 символа, v.str := p.label$ (ARRAY 64) не вмещает их с 0X — трап.
	Метод относится к подсистеме Check, которую tools/fix-examples.sh не собирает, поэтому здесь копия
	ветки из Check/Mod/Charts.cp. До правки — трап на метке из 64 и более символов; после — "ok",
	метка обрезана до 63 символов, p.label не изменена. *)

	IMPORT Log, Dialog, Controls;

	TYPE LogosStr = ARRAY 64 OF CHAR;

	CONST term = LEN(LogosStr) - 1;	(* как в Check/Mod/Charts.cp после правки *)

	VAR fails: INTEGER;

	(* копия ветки | p: Controls.Prop из CheckCharts.Logos.HandlePropMsg *)
	PROCEDURE SetLabel (p: Controls.Prop; VAR str: LogosStr);
		VAR ch: CHAR;
	BEGIN
		IF Controls.label IN p.valid THEN ch := p.label[term]; p.label[term] := 0X;
			str := p.label$; p.label[term] := ch
		END
	END SetLabel;

	PROCEDURE Check (n: INTEGER);
		VAR p: Controls.Prop; s: LogosStr; i, want: INTEGER;
	BEGIN
		NEW(p); p.valid := {Controls.label}; p.known := p.valid;
		FOR i := 0 TO n - 1 DO p.label[i] := "A" END; p.label[n] := 0X;
		SetLabel(p, s);
		want := MIN(n, LEN(LogosStr) - 1);
		Log.Int(n); Log.Int(LEN(s$)); Log.Int(LEN(p.label$));
		IF (LEN(s$) = want) & (LEN(p.label$) = n) THEN Log.String("  ok") ELSE Log.String("  FAILED"); INC(fails) END;
		Log.Ln
	END Check;

	PROCEDURE Do*;
	BEGIN
		fails := 0;
		Check(0); Check(10); Check(63); Check(64); Check(65); Check(100); Check(LEN(Dialog.String) - 1);
		IF fails = 0 THEN Log.String("ok") ELSE Log.String("FAILED") END; Log.Ln
	END Do;

END DemoFixCheckChartsLabel.
