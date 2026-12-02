MODULE ObxLifeView;
(** Окно Particle Life: мир ObxLife (виртуальные акторы — клетки поля)
	считается в процессе окна, раз в кадр окно рисует снимок положений
	частиц цветом вида. Кадр — актор ActorV и его таймер: письмо «Кадр»
	приходит через frameMs мс (ActorV.After), актор, если мир замер на
	шаге, снимает снимок, заказывает клеткам следующий шаг (ObxLife.Launch)
	и перерисовывает окно; считают клетки в том же исполнителе ActorV
	порциями по несколько мс между событиями GTK (ADR 0069), своих
	действий Services и правок Loop.quantum у окна нет. В строке
	состояния — номер шага, шагов в секунду и число частиц, которое не
	должно меняться.

	Команды:
		ObxLifeView.Start	мир 12 x 12 клеток, 5 видов, 24 частицы на клетку, зерно 2 (клетки с оболочкой);
		ObxLifeView.NextSeed	тот же мир с зерном на единицу больше: другая матрица притяжения;
		ObxLifeView.Stop	остановить счёт (окно остаётся).

	Параметры командной строки BlackBox: --G клеток по стороне, --K видов,
	--PER частиц на клетку, --SEED зерно — для команды Start. *)

	IMPORT Services, Dialog, Strings, Views, Ports, Properties, Fonts, ActorV, ObxLife;

	CONST
		frameMs = 16;	(* между кадрами: около 60 в секунду *)

	TYPE
		View = POINTER TO RECORD (Views.View) END;
		Beat = RECORD (ActorV.Msg) chain, pad: INTEGER END;	(* письмо «Кадр»; chain — поколение цепочки кадров *)
		Painter = RECORD (ActorV.State) pad: INTEGER END;

	VAR
		view: View; kind: ActorV.Kind; painter: ActorV.Ref; chain: INTEGER;
		running: BOOLEAN;
		g, k, per, seed: INTEGER;
		step-: INTEGER;	(** номер шага мира *)
		total-: LONGINT;	(** частиц в мире *)
		frames-: INTEGER;	(** кадров нарисовано *)
		rate: INTEGER;	(* шагов в секунду по последним кадрам *)
		rateAt: LONGINT; rateStep: INTEGER;
		color: ARRAY 8 OF Ports.Color;

	PROCEDURE (v: View) Restore* (f: Views.Frame; l, t, r, b: INTEGER);
		VAR w, h, u, statusH, side, ox, oy, i, d, x, y, c: INTEGER; line, num: ARRAY 128 OF CHAR; font: Fonts.Font;
	BEGIN
		v.context.GetSize(w, h);
		u := Ports.mm; statusH := 8 * u; font := Fonts.dir.Default();
		f.DrawRect(0, 0, w, h, Ports.fill, Ports.black);
		side := h - statusH; IF side > w THEN side := w END;
		ox := (w - side) DIV 2; oy := statusH;
		d := 2 * Ports.point;
		FOR i := 0 TO ObxLife.snapN - 1 DO
			x := ox + SHORT(LONG(ObxLife.px[i]) * side DIV ObxLife.Side());
			y := oy + SHORT(LONG(ObxLife.py[i]) * side DIV ObxLife.Side());
			c := ObxLife.pt[i];
			f.DrawRect(x, y, x + d, y + d, Ports.fill, color[c])
		END;
		line := "шаг "; Strings.IntToString(step, num); line := line + num;
		line := line + ", шагов в секунду "; Strings.IntToString(rate, num); line := line + num;
		line := line + ", частиц "; Strings.IntToString(total, num); line := line + num;
		line := line + ", зерно "; Strings.IntToString(seed, num); line := line + num;
		f.DrawString(3 * u, 6 * u, Ports.white, line, font);
		INC(frames)
	END Restore;

	PROCEDURE (v: View) HandlePropMsg- (VAR msg: Properties.Message);
	BEGIN
		WITH msg: Properties.SizePref DO
			IF (msg.w = Views.undefined) OR (msg.h = Views.undefined) THEN
				msg.w := 170 * Ports.mm; msg.h := 178 * Ports.mm
			END
		| msg: Properties.ResizePref DO
			msg.horFitToWin := TRUE; msg.verFitToWin := TRUE
		ELSE
		END
	END HandlePropMsg;

	PROCEDURE Tick (IN self: ActorV.Ref);
	(* Кадр: мир замер на шаге — снимок и заказ следующего шага; потом окно и следующий кадр. *)
		VAR now: LONGINT; o, lo, hi, id: INTEGER; by: ARRAY ObxLife.maxK OF LONGINT; h1, h2: LONGINT;
			fresh, ok: BOOLEAN; b: Beat;
	BEGIN
		fresh := FALSE;
		IF running & (ActorV.Ready() = 0) THEN
			ObxLife.Audit(total, by, h1, h2, o, lo, hi);
			step := lo; now := Services.Ticks();
			IF now - rateAt >= 1000 THEN
				rate := SHORT((step - rateStep) * 1000 DIV (now - rateAt)); rateAt := now; rateStep := step
			END;
			ObxLife.Launch(step + 1); fresh := TRUE
		END;
		IF (view # NIL) & (view.context # NIL) THEN
			IF fresh THEN Views.Update(view, Views.keepFrames) END;
			b.chain := chain; b.pad := 0; ok := ActorV.After(self, frameMs, b, id)
		ELSE running := FALSE
		END
	END Tick;

	PROCEDURE (VAR s: Painter) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: Beat DO
			IF m.chain = chain THEN Tick(self) END	(* письмо прежней цепочки (Start заново) гаснет *)
		ELSE
		END
	END Receive;

	PROCEDURE StartChain;
	(* Одна цепочка кадров: новое поколение, прежняя гаснет на ближайшем письме. *)
		VAR b: Beat; id, res: INTEGER; ok: BOOLEAN; none: ActorV.Ref; s: Painter;
	BEGIN
		IF kind = NIL THEN
			ActorV.RegisterKind(s, kind, res); ASSERT(res = ActorV.ok, 100);
			ActorV.RegisterMsg(b, res); ASSERT(res = ActorV.ok, 101)
		END;
		IF ~ActorV.Alive(painter) THEN ActorV.Clear(none); ok := ActorV.Spawn(kind, none, painter); ASSERT(ok, 102) END;
		INC(chain); b.chain := chain; b.pad := 0;
		ActorV.Attach;
		ok := ActorV.After(painter, frameMs, b, id)
	END StartChain;

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res); IF res # 0 THEN RETURN def END;
		Strings.StringToInt(s, x, res); IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE Create;
		VAR res, n: INTEGER;
	BEGIN
		ObxLife.Init(g, k, per, seed, res); ASSERT(res = 0, 100);
		n := ObxLife.Run(0); step := 0; rate := 0; rateAt := Services.Ticks(); rateStep := 0;
		ObxLife.Snapshot; total := ObxLife.snapN;
		running := TRUE;
		IF (view = NIL) OR (view.context = NIL) THEN NEW(view); Views.OpenAux(view, "ObxLife") END;
		StartChain
	END Create;

	PROCEDURE Start*;
	(** Новый мир и окно. *)
	BEGIN
		g := GetInt("G", 12); k := GetInt("K", 5); per := GetInt("PER", 24); seed := GetInt("SEED", 2);
		IF g < 3 THEN g := 3 ELSIF g > 64 THEN g := 64 END;
		IF k < 1 THEN k := 1 ELSIF k > ObxLife.maxK THEN k := ObxLife.maxK END;
		IF per < 1 THEN per := 1 ELSIF per > 48 THEN per := 48 END;
		Create
	END Start;

	PROCEDURE NextSeed*;
	(** Тот же мир, зерно на единицу больше. *)
	BEGIN
		IF g = 0 THEN Start ELSE INC(seed); Create END
	END NextSeed;

	PROCEDURE Stop*;
	BEGIN
		running := FALSE
	END Stop;

BEGIN
	color[0] := Ports.RGBColor(255, 70, 70); color[1] := Ports.RGBColor(70, 140, 255);
	color[2] := Ports.RGBColor(60, 220, 110); color[3] := Ports.RGBColor(255, 190, 60);
	color[4] := Ports.RGBColor(190, 100, 255); color[5] := Ports.RGBColor(40, 220, 230);
	color[6] := Ports.RGBColor(235, 130, 40); color[7] := Ports.RGBColor(240, 90, 190)
END ObxLifeView.
