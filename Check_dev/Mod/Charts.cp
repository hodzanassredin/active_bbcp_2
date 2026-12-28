MODULE Check_devCharts;
(** CheckCharts.Logos.HandlePropMsg (FIXES.md, А28): метка Controls.Prop длиной 64 и более
	символов. Было: term = LEN(LogosStr) = 64, p.label[64] := 0X оставлял 64 символа,
	v.str := p.label$ (ARRAY 64) не вмещал их с 0X — трап 136 (string too long).
	Стало: term = LEN(LogosStr) - 1, метка обрезается до 63 символов; p.label не меняется. *)

	IMPORT Dialog, Views, Properties, Controls, CheckCharts, UnitAssert;

	PROCEDURE Set (v: Views.View; n: INTEGER);
		VAR p: Controls.Prop; m: Properties.SetMsg; i: INTEGER;
	BEGIN
		NEW(p); p.valid := {Controls.label}; p.known := p.valid;
		FOR i := 0 TO n - 1 DO p.label[i] := "A" END; p.label[n] := 0X;
		m.prop := p;
		Views.HandlePropMsg(v, m);
		UnitAssert.EqualInt(n, LEN(p.label$), "label kept")
	END Set;

	PROCEDURE TestLongLabel*;
		VAR v: Views.View;
	BEGIN
		v := CheckCharts.NewLogos();
		Set(v, 10); Set(v, 63); Set(v, 64); Set(v, 65); Set(v, 100); Set(v, LEN(Dialog.String) - 1);
		UnitAssert.True(TRUE, "no trap on labels up to 255 chars")
	END TestLongLabel;

END Check_devCharts.
