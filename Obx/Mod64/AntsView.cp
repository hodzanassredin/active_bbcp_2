MODULE ObxAntsView;
(** Окно кластера муравьёв ObxAnts: поле, узлы и переезды.

	Команды запускают узлы ObxAntsNode дочерними процессами
	blackbox-console (AsyncComputon.Launch) и показывают, что с ними
	происходит. Слева — поле: гнездо в середине, места с едой по краям,
	муравьи цвета узла, который их сейчас водит. Справа — ящики узлов:
	значок в ящике — стадо (актор), подпись — сколько у узла муравьёв и
	стад. Когда состав кластера меняется, стадо за полсекунды перелетает
	из ящика прежнего узла в ящик нового, а его муравьи на поле на то же
	время обведены чёрным и меняют цвет; ящик убитого узла сереет, и его
	стада разлетаются по живым.

	Картину собирает наблюдатель — актор "V" на своём узле ActorNet в
	процессе окна: пастухи узлов шлют ему сводки ObxAnts.Report
	несколько раз в секунду. В сводке — все стада узла и клетки первых
	муравьёв каждого стада, всего не больше ObxAnts.maxDots на кластер:
	когда муравьёв больше, поле показывает выборку, и строка состояния
	говорит, сколько муравьёв за одной точкой. Наблюдатель верит сводке
	с большим счётчиком шагов: запоздавшая сводка прежнего владельца
	стадо назад не вернёт.

	Команды:
		ObxAntsView.Start	кластер из трёх узлов и окно: 60 муравьёв, каждый — актор;
		ObxAntsView.Start1k	1000 муравьёв, каждый — актор;
		ObxAntsView.Start100k	100 000 муравьёв в 100 стадах;
		ObxAntsView.Start1m	1 000 000 муравьёв в 200 стадах;
		ObxAntsView.AddNode	ещё один узел;
		ObxAntsView.RemoveNode	последний узел выходит из состава и завершается;
		ObxAntsView.KillNode	последний узел убит (kill -9);
		ObxAntsView.Stop	остановить все узлы.

	Параметры командной строки BlackBox: --STEP, --HOST, --REMOTE, --PORT,
	--TLS и --CERTDIR — те же, что у ObxAntsNode, они передаются узлам;
	--ANTS и --HERDS задают числа для команды Start. *)

	IMPORT S := SYSTEM, Libc := LinLibc, LinNative, Utf, Services, Dialog, Strings, StdLog,
		Views, Ports, Properties, Fonts,
		AsyncIO, AsyncComputon, ActorCore, ActorRun, ActorNet, ObxAnts, ObxAntsNode;

	CONST
		slots = ObxAntsNode.slots;
		maxHerds = ObxAnts.maxHerds; maxDots = ObxAnts.maxDots;
		flyMs = 500;	(* перелёт стада между ящиками *)
		walkMs = 250;	(* переход муравья в соседнюю клетку *)
		silentMs = 2500;	(* без сводок дольше — узел не на связи *)
		redrawMs = 50;
		minNodes = 2;	(* из трёх узлов журнала живы хотя бы два *)
		fewDots = 600;	(* точек не больше — муравьи крупные, ноша видна *)
		(* состояние ящика *)
		none = 0; starting = 1; alive = 2; silent = 3;

	TYPE
		View = POINTER TO RECORD (Views.View) END;

		Observer = POINTER TO RECORD (ActorCore.Actor) END;

		Timer = POINTER TO RECORD (Services.Action) END;

	VAR
		view: View; timer: Timer; timerOn: BOOLEAN;
		running: BOOLEAN;
		dir: ARRAY 256 OF CHAR;
		ants-, herds-: INTEGER;	(** муравьёв и стад в запущенном кластере *)
		per, stepMs: INTEGER;	(* per — мест на стадо в x, y *)
		vNet: ObxAntsNode.Net; vNd: ActorNet.Node; observer: ActorCore.Ref;
		pool: ActorCore.Dispatcher;
		beat: INTEGER; beatAt, stopAt: LONGINT;
		(* узлы *)
		pid: ARRAY slots OF INTEGER;	(* дочерний процесс; 0 — нет *)
		seenAt: ARRAY slots OF LONGINT;	(* время последней сводки; 0 — не было *)
		reports-: INTEGER;	(** сводок получено *)
		moves-: INTEGER;	(** переездов стад между узлами показано *)
		food-: INTEGER;	(** еды в гнезде *)
		frames-: INTEGER;	(** кадров нарисовано *)
		drawMs-: LONGINT;	(** время рисования всех кадров *)
		(* стада *)
		known: ARRAY maxHerds OF BOOLEAN;
		steps, size, owner, prev, dots: ARRAY maxHerds OF INTEGER;
		stepAt, movedAt: ARRAY maxHerds OF LONGINT;
		(* муравьи выборки: место стада h — с h * per *)
		x, y, fromX, fromY: ARRAY maxDots OF BYTE;
		carry: ARRAY maxDots OF BOOLEAN;
		jx, jy: ARRAY maxDots OF BYTE;	(* сдвиг точки в клетке, восьмые доли *)
		color: ARRAY slots OF Ports.Color;

	(* --- наблюдатель ----------------------------------------------------------- *)

	PROCEDURE Take (m: ObxAnts.Report);
		VAR i, j, a, s, k, n, at: INTEGER; now: LONGINT; fresh: BOOLEAN;
	BEGIN
		s := m.slot;
		IF (s < 0) OR (s >= slots) OR (per = 0) THEN RETURN END;
		now := Services.Ticks();
		seenAt[s] := now; INC(reports);
		IF m.total > food THEN food := m.total END;
		k := 0;
		FOR i := 0 TO m.n - 1 DO
			a := m.herd[i]; n := m.dots[i];
			IF (a >= 0) & (a < herds) & (~known[a] OR (m.steps[i] >= steps[a])) THEN
				fresh := ~known[a];
				IF fresh THEN
					known[a] := TRUE; owner[a] := s; prev[a] := -1
				ELSIF owner[a] # s THEN
					prev[a] := owner[a]; owner[a] := s; movedAt[a] := now; INC(moves)
				END;
				IF n > per THEN n := per END;
				at := a * per;
				IF fresh OR (m.steps[i] > steps[a]) THEN
					FOR j := 0 TO n - 1 DO
						IF fresh OR (j >= dots[a]) THEN fromX[at + j] := m.x[k + j]; fromY[at + j] := m.y[k + j]
						ELSE fromX[at + j] := x[at + j]; fromY[at + j] := y[at + j]
						END;
						x[at + j] := m.x[k + j]; y[at + j] := m.y[k + j]; carry[at + j] := m.carry[k + j]
					END;
					stepAt[a] := now; dots[a] := n
				END;
				steps[a] := m.steps[i]; size[a] := m.size[i]
			END;
			INC(k, m.dots[i])
		END
	END Take;

	PROCEDURE (o: Observer) Receive (c: ActorCore.Context; m: ActorCore.Msg);
	BEGIN
		WITH m: ObxAnts.Report DO Take(m) ELSE END
	END Receive;

	PROCEDURE NewObserver (): ActorCore.Actor;
		VAR o: Observer;
	BEGIN
		NEW(o); RETURN o
	END NewObserver;

	(* --- состояние узлов ------------------------------------------------------- *)

	PROCEDURE Alive (p: INTEGER): BOOLEAN;
	BEGIN
		RETURN (p > 0) & (LinNative.kill(p, 0) = 0)
	END Alive;

	PROCEDURE State (s: INTEGER): INTEGER;
		VAR now: LONGINT;
	BEGIN
		now := Services.Ticks();
		IF (seenAt[s] > 0) & (now - seenAt[s] < silentMs) THEN RETURN alive
		ELSIF pid[s] > 0 THEN
			IF seenAt[s] = 0 THEN RETURN starting ELSE RETURN silent END
		ELSIF seenAt[s] > 0 THEN RETURN silent
		ELSE RETURN none
		END
	END State;

	PROCEDURE Count* (slot: INTEGER): INTEGER;
	(** Пост: сколько муравьёв окно числит за узлом slot. *)
		VAR a, n: INTEGER;
	BEGIN
		n := 0;
		FOR a := 0 TO herds - 1 DO
			IF known[a] & (owner[a] = slot) THEN INC(n, size[a]) END
		END;
		RETURN n
	END Count;

	PROCEDURE Herds* (slot: INTEGER): INTEGER;
	(** Пост: сколько стад окно числит за узлом slot. *)
		VAR a, n: INTEGER;
	BEGIN
		n := 0;
		FOR a := 0 TO herds - 1 DO
			IF known[a] & (owner[a] = slot) THEN INC(n) END
		END;
		RETURN n
	END Herds;

	PROCEDURE Nodes* (): INTEGER;
	(** Пост: сколько узлов сейчас шлют сводки. *)
		VAR s, n: INTEGER;
	BEGIN
		n := 0;
		FOR s := 0 TO slots - 1 DO IF State(s) = alive THEN INC(n) END END;
		RETURN n
	END Nodes;

	(* --- рисование ------------------------------------------------------------- *)

	PROCEDURE Mix (a, b: Ports.Color; t, max: INTEGER): Ports.Color;
		VAR ar, ag, ab, br, bg, bb: INTEGER;
	BEGIN
		ar := a MOD 256; ag := a DIV 256 MOD 256; ab := a DIV 65536 MOD 256;
		br := b MOD 256; bg := b DIV 256 MOD 256; bb := b DIV 65536 MOD 256;
		RETURN Ports.RGBColor(ar + (br - ar) * t DIV max, ag + (bg - ag) * t DIV max, ab + (bb - ab) * t DIV max)
	END Mix;

	PROCEDURE Lerp (a, b: INTEGER; t, max: LONGINT): INTEGER;
	BEGIN
		IF t <= 0 THEN RETURN a ELSIF t >= max THEN RETURN b END;
		RETURN a + SHORT((b - a) * t DIV max)
	END Lerp;

	PROCEDURE NodeColor (s: INTEGER): Ports.Color;
	BEGIN
		IF (s < 0) OR (s >= slots) THEN RETURN Ports.grey50
		ELSIF State(s) = alive THEN RETURN color[s]
		ELSE RETURN Ports.grey50
		END
	END NodeColor;

	PROCEDURE Group (x: LONGINT; OUT t: ARRAY OF CHAR);
	(* Пост: t — число x с пробелами между тройками цифр. *)
		VAR d: ARRAY 32 OF CHAR; i, k, n: INTEGER;
	BEGIN
		Strings.IntToString(x, d); n := LEN(d$); k := 0;
		FOR i := 0 TO n - 1 DO
			IF (i > 0) & ((n - i) MOD 3 = 0) & (d[i - 1] # "-") THEN t[k] := " "; INC(k) END;
			t[k] := d[i]; INC(k)
		END;
		t[k] := 0X
	END Group;

	PROCEDURE Label (s: INTEGER; OUT t, sub: ARRAY OF CHAR);
	(* Пост: t — подпись ящика узла s, sub — вторая строка: сколько у узла стад. *)
		VAR d: ARRAY 32 OF CHAR;
	BEGIN
		ObxAntsNode.NodeName("N", s, t); sub := "";
		Group(Count(s), d);
		CASE State(s) OF
		| starting: t := t + ": starting"
		| silent: t := t + ": no reports, ants " + d
		| alive: t := t + ": ants " + d
		ELSE
		END;
		IF (herds # ants) & (State(s) # starting) THEN Strings.IntToString(Herds(s), d); sub := "herds " + d END
	END Label;

	PROCEDURE (v: View) Restore* (f: Views.Frame; l, t, r, b: INTEGER);
		VAR w, h, u, gap, statusH, side, cs, ox, oy, px, py, bw, bh, a, s, i, j, at, d, k, cols, perRow, room: INTEGER;
			cx, cy, tx, ty, sx, sy, n, shown, ring: INTEGER; total: LONGINT; now, t0, age: LONGINT; font: Fonts.Font;
			bx, by, rank, cnt, dot: ARRAY slots OF INTEGER; line, num: ARRAY 256 OF CHAR; c: Ports.Color;
			top: INTEGER;	(* от верха ящика до значков стад *)
			moving, big: BOOLEAN;
	BEGIN
		v.context.GetSize(w, h);
		t0 := Services.Ticks(); now := t0; font := Fonts.dir.Default();
		u := Ports.mm; gap := 3 * u; statusH := 8 * u;
		f.DrawRect(0, 0, w, h, Ports.fill, Ports.white);
		(* широкое окно: поле слева, ящики узлов справа в две колонки;
		   узкое: поле сверху, ящики под ним в четыре колонки *)
		IF w >= h + h DIV 3 THEN
			side := h - statusH - 2 * gap;
			IF side > (w - 3 * gap) * 3 DIV 5 THEN side := (w - 3 * gap) * 3 DIV 5 END;
			cols := 2
		ELSE
			side := (h - statusH - 3 * gap) * 3 DIV 5;
			IF side > w - 2 * gap THEN side := w - 2 * gap END;
			cols := 4
		END;
		cs := side DIV ObxAnts.size; IF cs < Ports.point THEN cs := Ports.point END;
		side := cs * ObxAnts.size;
		ox := gap; oy := statusH + gap;
		IF cols = 2 THEN px := ox + side + gap; py := oy; bw := (w - px - gap) DIV 2 - gap DIV 2; bh := (h - py) DIV 4 - gap
		ELSE px := ox; py := oy + side + gap; bw := (w - gap) DIV 4 - gap; bh := (h - py) DIV 2 - gap
		END;
		IF bw < 10 * u THEN bw := 10 * u END;
		IF bh < 10 * u THEN bh := 10 * u END;
		f.DrawRect(ox, oy, ox + side, oy + side, Ports.fill, Ports.RGBColor(245, 240, 225));
		f.DrawRect(ox, oy, ox + side, oy + side, 0, Ports.grey50);
		FOR i := 0 TO 7 DO	(* места с едой *)
			ObxAnts.Place(i, cx, cy);
			f.DrawRect(ox + (cx - 1) * cs, oy + (cy - 1) * cs, ox + (cx + 2) * cs, oy + (cy + 2) * cs,
				Ports.fill, Ports.RGBColor(150, 205, 120))
		END;
		f.DrawOval(ox + (ObxAnts.nest - 1) * cs, oy + (ObxAnts.nest - 1) * cs,
			ox + (ObxAnts.nest + 2) * cs, oy + (ObxAnts.nest + 2) * cs, Ports.fill, Ports.RGBColor(150, 100, 60));
		top := 6 * u; IF herds # ants THEN top := 10 * u END;
		total := 0; n := 0; shown := 0;
		FOR s := 0 TO slots - 1 DO cnt[s] := 0 END;
		FOR a := 0 TO herds - 1 DO
			IF known[a] THEN INC(shown, dots[a]) END
		END;
		big := shown <= fewDots;
		IF big THEN d := cs * 3 DIV 4 ELSE d := cs DIV 5; IF d < 2 * f.dot THEN d := 2 * f.dot END END;
		ring := d DIV 3; IF ring < f.dot THEN ring := f.dot END;
		FOR a := 0 TO herds - 1 DO
			IF known[a] THEN
				INC(n, size[a]); INC(total, LONG(steps[a]) * size[a]); INC(cnt[owner[a]]);
				c := NodeColor(owner[a]); age := now - stepAt[a];
				moving := (prev[a] >= 0) & (now - movedAt[a] < flyMs);
				at := a * per;
				FOR j := at TO at + dots[a] - 1 DO
					(* муравьи одной клетки не закрывают друг друга: сдвиг по номеру *)
					cx := ox + Lerp(fromX[j] * cs, x[j] * cs, age, walkMs) + jx[j] * (cs - d) DIV 8;
					cy := oy + Lerp(fromY[j] * cs, y[j] * cs, age, walkMs) + jy[j] * (cs - d) DIV 8;
					IF moving THEN	(* стадо только что сменило узел *)
						f.DrawOval(cx - ring, cy - ring, cx + d + ring, cy + d + ring, Ports.fill, Ports.black)
					END;
					f.DrawOval(cx, cy, cx + d, cy + d, Ports.fill, c);
					IF big & carry[j] THEN	(* несёт еду *)
						f.DrawOval(cx + d DIV 4, cy + d DIV 4, cx + d * 3 DIV 4, cy + d * 3 DIV 4,
							Ports.fill, Ports.RGBColor(40, 120, 30))
					END
				END
			END
		END;
		(* ящики узлов *)
		FOR s := 0 TO slots - 1 DO
			bx[s] := px + (s MOD cols) * (bw + gap); by[s] := py + (s DIV cols) * (bh + gap);
			rank[s] := 0;
			(* значок мельче, если стада узла не помещаются в ящик *)
			dot[s] := 3 * u; room := bh - top - u;
			LOOP
				perRow := (bw - 2 * u) DIV (dot[s] + dot[s] DIV 4); IF perRow < 1 THEN perRow := 1 END;
				IF (dot[s] <= u DIV 2) OR ((cnt[s] + perRow - 1) DIV perRow * (dot[s] + dot[s] DIV 4) <= room) THEN EXIT END;
				dot[s] := dot[s] * 3 DIV 4
			END;
			k := State(s);
			IF k # none THEN
				c := NodeColor(s);
				f.DrawRect(bx[s], by[s], bx[s] + bw, by[s] + bh, Ports.fill, Mix(c, Ports.white, 5, 6));
				f.DrawRect(bx[s], by[s], bx[s] + bw, by[s] + bh, u DIV 3, c);
				Label(s, line, num);
				f.DrawString(bx[s] + u, by[s] + 4 * u, Ports.black, line, font);
				f.DrawString(bx[s] + u, by[s] + 8 * u, Ports.black, num, font)
			ELSE
				f.DrawRect(bx[s], by[s], bx[s] + bw, by[s] + bh, 0, Ports.grey12)
			END
		END;
		FOR a := 0 TO herds - 1 DO
			IF known[a] THEN
				s := owner[a]; d := dot[s];
				perRow := (bw - 2 * u) DIV (d + d DIV 4); IF perRow < 1 THEN perRow := 1 END;
				tx := bx[s] + u + (rank[s] MOD perRow) * (d + d DIV 4);
				ty := by[s] + top + (rank[s] DIV perRow) * (d + d DIV 4);
				INC(rank[s]);
				IF (prev[a] >= 0) & (now - movedAt[a] < flyMs) THEN	(* перелёт из ящика прежнего узла *)
					sx := bx[prev[a]] + bw DIV 2; sy := by[prev[a]] + bh DIV 2;
					tx := Lerp(sx, tx, now - movedAt[a], flyMs); ty := Lerp(sy, ty, now - movedAt[a], flyMs);
					f.DrawOval(tx - u DIV 2, ty - u DIV 2, tx + d + u DIV 2, ty + d + u DIV 2, Ports.fill, Ports.black)
				END;
				IF herds = ants THEN f.DrawOval(tx, ty, tx + d, ty + d, Ports.fill, NodeColor(s))
				ELSE f.DrawRect(tx, ty, tx + d, ty + d, Ports.fill, NodeColor(s))
				END
			END
		END;
		Strings.IntToString(Nodes(), num); line := "nodes " + num;
		Group(n, num); line := line + "   ants " + num;
		IF herds # ants THEN Strings.IntToString(herds, num); line := line + " in " + num + " herds" END;
		IF (shown > 0) & (n > shown) THEN Group(n DIV shown, num); line := line + "   1 dot = " + num + " ants" END;
		Group(total, num); line := line + "   steps " + num;
		Group(food, num); line := line + "   food in nest " + num;
		Strings.IntToString(moves, num);
		IF herds = ants THEN line := line + "   moves " + num ELSE line := line + "   herd moves " + num END;
		IF ~running THEN line := line + "   stopped" END;
		f.DrawString(gap, 6 * u, Ports.black, line, font);
		INC(frames); INC(drawMs, Services.Ticks() - t0)
	END Restore;

	PROCEDURE (v: View) HandlePropMsg- (VAR msg: Properties.Message);
	BEGIN
		WITH msg: Properties.SizePref DO
			IF (msg.w = Views.undefined) OR (msg.h = Views.undefined) THEN
				msg.w := 175 * Ports.mm; msg.h := 170 * Ports.mm
			END
		| msg: Properties.ResizePref DO
			msg.horFitToWin := TRUE; msg.verFitToWin := TRUE	(* вид занимает всё окно *)
		ELSE
		END
	END HandlePropMsg;

	(* --- процессы узлов -------------------------------------------------------- *)

	PROCEDURE GetPar (IN key: ARRAY OF CHAR; OUT val: ARRAY OF CHAR);
		VAR res: INTEGER;
	BEGIN
		Dialog.GetPar(key, val, res);
		IF res # 0 THEN val := "" END
	END GetPar;

	PROCEDURE ParInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; v, res: INTEGER;
	BEGIN
		GetPar(key, s);
		IF s = "" THEN RETURN def END;
		Strings.StringToInt(s, v, res);
		IF res # 0 THEN RETURN def END;
		RETURN v
	END ParInt;

	PROCEDURE MakeDir (IN path: ARRAY OF CHAR);
		VAR p: ARRAY 512 OF SHORTCHAR; res: INTEGER;
	BEGIN
		Utf.StringToUtf8(path, p, res);
		IF res = 0 THEN res := Libc.mkdir(p, {0, 2, 3, 5 .. 8}) END	(* 0755; каталог уже есть — не ошибка *)
	END MakeDir;

	PROCEDURE Console (OUT exe: ARRAY OF CHAR);
	(* blackbox-console лежит рядом с исполняемым файлом окна. *)
		VAR self: ARRAY 16 OF SHORTCHAR; buf: ARRAY 512 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		self := "/proc/self/exe";
		n := SHORT(Libc.readlink(self, buf, LEN(buf) - 1));
		IF n < 0 THEN n := 0 END;
		buf[n] := 0X;
		i := n; WHILE (i > 0) & (buf[i - 1] # "/") DO DEC(i) END;
		n := 0; WHILE n < i DO exe[n] := buf[n]; INC(n) END;
		exe[n] := 0X; exe := exe + "blackbox-console"
	END Console;

	PROCEDURE Say (IN text: ARRAY OF CHAR; s: INTEGER; IN tail: ARRAY OF CHAR);
		VAR name: ARRAY 8 OF CHAR;
	BEGIN
		StdLog.String("ObxAnts: "); StdLog.String(text);
		IF s >= 0 THEN ObxAntsNode.NodeName("N", s, name); StdLog.String(name) END;
		StdLog.String(tail); StdLog.Ln
	END Say;

	PROCEDURE Launch (s: INTEGER);
		VAR exe, log: ARRAY 512 OF CHAR; args: ARRAY 2048 OF CHAR; name: ARRAY 8 OF CHAR;
			par: ARRAY 256 OF CHAR; d: ARRAY 16 OF CHAR; lf: ARRAY 2 OF CHAR; p: INTEGER;
	BEGIN
		lf[0] := 0AX; lf[1] := 0X;
		ObxAntsNode.NodeName("N", s, name);
		ObxAntsNode.Delete("leave-" + name);	(* прежний выход этого номера *)
		Console(exe); log := dir + "/log-" + name + ".txt";
		Strings.IntToString(s, d); args := "--DIR=" + dir + lf + "--IDX=" + d;
		Strings.IntToString(ants, d); args := args + lf + "--ANTS=" + d;
		Strings.IntToString(herds, d); args := args + lf + "--HERDS=" + d;
		Strings.IntToString(stepMs, d); args := args + lf + "--STEP=" + d;
		args := args + lf + "--WATCH=1";
		GetPar("HOST", par); IF par # "" THEN args := args + lf + "--HOST=" + par END;
		GetPar("REMOTE", par); IF par # "" THEN args := args + lf + "--REMOTE=" + par END;
		GetPar("PORT", par); IF par # "" THEN args := args + lf + "--PORT=" + par END;
		IF ParInt("TLS", 0) # 0 THEN
			GetPar("CERTDIR", par); args := args + lf + "--TLS=1" + lf + "--CERTDIR=" + par
		END;
		AsyncComputon.Launch(exe, args, "ObxAntsNode.Run" + lf, log, p);
		IF p > 0 THEN
			pid[s] := p; seenAt[s] := 0;
			Strings.IntToString(p, d); Say("node ", s, " started, pid " + d)
		ELSE Say("node ", s, " did not start: " + exe)
		END
	END Launch;

	PROCEDURE Last (): INTEGER;
	(* Пост: старший номер узла с живым процессом; -1 — нет. *)
		VAR s: INTEGER;
	BEGIN
		s := slots - 1;
		WHILE (s >= 0) & ~Alive(pid[s]) DO DEC(s) END;
		RETURN s
	END Last;

	PROCEDURE Live (): INTEGER;
		VAR s, n: INTEGER;
	BEGIN
		n := 0;
		FOR s := 0 TO slots - 1 DO IF Alive(pid[s]) THEN INC(n) END END;
		RETURN n
	END Live;

	(* --- часы окна ------------------------------------------------------------- *)

	PROCEDURE Halt;
	(* Узлы, не вышедшие по файлу stop, гасятся по номеру процесса. *)
		VAR s, res: INTEGER;
	BEGIN
		FOR s := 0 TO slots - 1 DO
			IF Alive(pid[s]) THEN res := LinNative.kill(pid[s], 9) END;
			pid[s] := 0
		END;
		ObxAntsNode.Close(vNet); vNet := NIL;
		IF observer # NIL THEN ActorCore.StopActor(observer); observer := NIL END;
		stopAt := 0
	END Halt;

	PROCEDURE (t: Timer) Do;
		VAR s: INTEGER; d: ARRAY 16 OF CHAR; now: LONGINT;
	BEGIN
		now := Services.Ticks();
		AsyncIO.Poll(0);	(* сеть наблюдателя: главный цикл окна дескрипторы не опрашивает *)
		IF running & (now - beatAt >= 1000) THEN
			(* узлы следят за файлом gui: закрытое окно не оставит процессов *)
			beatAt := now; INC(beat); Strings.IntToString(beat, d); ObxAntsNode.PutText("gui", d);
			FOR s := 0 TO slots - 1 DO
				IF (pid[s] > 0) & ~Alive(pid[s]) THEN pid[s] := 0 END
			END
		END;
		IF (stopAt > 0) & (now - stopAt >= 800) THEN Halt END;
		IF (view # NIL) & (view.context # NIL) THEN Views.Update(view, Views.keepFrames) END;
		IF running OR (stopAt > 0) OR (view # NIL) & (view.context # NIL) THEN
			Services.DoLater(t, now + redrawMs)
		ELSE timerOn := FALSE
		END
	END Do;

	PROCEDURE Clock;
	BEGIN
		IF ~timerOn THEN
			NEW(timer); timerOn := TRUE; Services.DoLater(timer, Services.Ticks() + redrawMs)
		END
	END Clock;

	(* --- команды --------------------------------------------------------------- *)

	PROCEDURE Open*;
	(** Открыть окно кластера. *)
	BEGIN
		IF (view = NIL) OR (view.context = NIL) THEN
			NEW(view); Views.OpenAux(view, "ObxAnts")
		END;
		Clock
	END Open;

	PROCEDURE StartWith (nAnts, nHerds: INTEGER);
	(* Кластер из трёх узлов: каталог прогона /tmp/ObxAnts/run-<время>,
		наблюдатель, процессы N0 .. N2, окно. Работающий кластер не трогает. *)
		VAR a, j, s: INTEGER; d: ARRAY 32 OF CHAR; host, remote, certs: ARRAY 256 OF CHAR;
	BEGIN
		IF running THEN Say("the cluster is running: ObxAntsView.Stop first", -1, ""); Open; RETURN END;
		IF stopAt > 0 THEN Halt END;
		IF ActorCore.dir.Lookup(ActorCore.node, "V") # NIL THEN
			Say("the previous observer is still stopping, repeat the command", -1, ""); RETURN
		END;
		IF nAnts < 1 THEN nAnts := 60 END;
		IF (nHerds < 1) OR (nHerds > maxHerds) OR (nHerds > nAnts) THEN nHerds := MIN(nAnts, 100) END;
		ants := nAnts; herds := nHerds; per := maxDots DIV herds;
		stepMs := ParInt("STEP", 300);
		MakeDir("/tmp/ObxAnts");
		Strings.IntToString(ObxAntsNode.Now(), d);
		dir := "/tmp/ObxAnts/run-" + d; MakeDir(dir);
		GetPar("HOST", host); GetPar("REMOTE", remote);
		IF ParInt("TLS", 0) # 0 THEN GetPar("CERTDIR", certs) ELSE certs := "" END;
		ObxAntsNode.Setup(dir, host, remote, certs, ParInt("PORT", 21000));
		FOR a := 0 TO maxHerds - 1 DO known[a] := FALSE; steps[a] := 0; size[a] := 0; prev[a] := -1; dots[a] := 0 END;
		FOR j := 0 TO maxDots - 1 DO
			jx[j] := SHORT(SHORT(ObxAnts.Rand(j, 1, 5) MOD 9)); jy[j] := SHORT(SHORT(ObxAnts.Rand(j, 2, 6) DIV 16 MOD 9))
		END;
		FOR s := 0 TO slots - 1 DO pid[s] := 0; seenAt[s] := 0 END;
		reports := 0; moves := 0; food := 0; beat := 0; beatAt := 0; frames := 0; drawMs := 0;
		(* исполнитель акторов окна: короткие прогоны (ObxAnts.Do) ставят свой *)
		IF (pool = NIL) OR (ActorCore.dispatcher # pool) THEN
			ActorRun.Stop; ActorRun.Start(2); pool := ActorCore.dispatcher
		END;
		ObxAntsNode.OpenNode("V", vNet, vNd);
		IF vNet = NIL THEN
			Say("the observer port is busy: another cluster is running on this machine", -1, ""); RETURN
		END;
		ObxAntsNode.PeerAll(vNet, "V");
		observer := ActorCore.Spawn(NIL, ActorCore.NewProps(NewObserver), "V");
		ObxAntsNode.PutText("gui", "0");
		running := TRUE;
		Say("run directory " + dir, -1, "");
		FOR s := 0 TO ObxAntsNode.voters - 1 DO Launch(s) END;
		Open
	END StartWith;

	PROCEDURE Start*;
	(** Кластер из трёх узлов и окно: 60 муравьёв, каждый — отдельный
		актор; параметры --ANTS и --HERDS задают другие числа. *)
		VAR n: INTEGER;
	BEGIN
		n := ParInt("ANTS", 60); StartWith(n, ParInt("HERDS", MIN(n, 100)))
	END Start;

	PROCEDURE Start1k*;
	(** 1000 муравьёв, каждый — отдельный актор. *)
	BEGIN
		StartWith(1000, 1000)
	END Start1k;

	PROCEDURE Start100k*;
	(** 100 000 муравьёв в 100 стадах: актор — стадо из тысячи муравьёв. *)
	BEGIN
		StartWith(100000, 100)
	END Start100k;

	PROCEDURE Start1m*;
	(** 1 000 000 муравьёв в 200 стадах: актор — стадо из пяти тысяч муравьёв. *)
	BEGIN
		StartWith(1000000, 200)
	END Start1m;

	PROCEDURE AddNode*;
	(** Ещё один узел: младший свободный номер на этой машине. *)
		VAR s: INTEGER;
	BEGIN
		IF ~running THEN Say("no cluster: ObxAntsView.Start first", -1, ""); RETURN END;
		s := 0;
		WHILE (s < ObxAntsNode.remoteFrom) & (Alive(pid[s]) OR (State(s) = alive)) DO INC(s) END;
		IF s < ObxAntsNode.remoteFrom THEN Launch(s)
		ELSE Say("all node numbers of this machine are in use", -1, "")
		END
	END AddNode;

	PROCEDURE RemoveNode*;
	(** Последний узел выходит из состава службы и завершается; его
		стада забирают остальные. *)
		VAR s: INTEGER; name: ARRAY 8 OF CHAR;
	BEGIN
		IF ~running THEN Say("no cluster: ObxAntsView.Start first", -1, ""); RETURN END;
		s := Last();
		IF (s < 0) OR (Live() <= minNodes) THEN Say("two nodes must stay: the journal needs a majority", -1, ""); RETURN END;
		ObxAntsNode.NodeName("N", s, name);
		ObxAntsNode.PutText("leave-" + name, "1");
		Say("node ", s, " leaves")
	END RemoveNode;

	PROCEDURE KillNode*;
	(** Последний узел убит (kill -9): его стада поднимаются у остальных. *)
		VAR s, res: INTEGER;
	BEGIN
		IF ~running THEN Say("no cluster: ObxAntsView.Start first", -1, ""); RETURN END;
		s := Last();
		IF (s < 0) OR (Live() <= minNodes) THEN Say("two nodes must stay: the journal needs a majority", -1, ""); RETURN END;
		res := LinNative.kill(pid[s], 9); pid[s] := 0;
		Say("node ", s, " killed")
	END KillNode;

	PROCEDURE Stop*;
	(** Остановить узлы: файл stop, через 0.8 с оставшиеся процессы гасятся. *)
	BEGIN
		IF ~running THEN RETURN END;
		ObxAntsNode.PutText("stop", "1");
		running := FALSE; stopAt := Services.Ticks();
		Clock;
		Say("stopping the nodes", -1, "")
	END Stop;

BEGIN
	color[0] := Ports.RGBColor(214, 69, 65); color[1] := Ports.RGBColor(47, 128, 237);
	color[2] := Ports.RGBColor(39, 174, 96); color[3] := Ports.RGBColor(242, 153, 74);
	color[4] := Ports.RGBColor(155, 81, 224); color[5] := Ports.RGBColor(0, 172, 193);
	color[6] := Ports.RGBColor(198, 120, 40); color[7] := Ports.RGBColor(216, 67, 161)
END ObxAntsView.
