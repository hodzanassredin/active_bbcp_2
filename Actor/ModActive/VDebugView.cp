MODULE ActorVDebugView;
(** ОПЫТНЫЙ МОДУЛЬ: ИНТЕРФЕЙС ЖДЁТ ОДОБРЕНИЯ ВЛАДЕЛЬЦА.

	Окна и команды отладчика акторов в стиле DevDebug (ADR 0083, руководство Actor/Docu/ru/Actors.md, раздел 20).
	Данные берёт ActorVDebug; здесь только текст: каждый отчёт — процедура над TextMappers.Formatter
	(её же зовут тесты), команда открывает отчёт в окне (Views.OpenAux) или печатает в консоль (суффикс Log).

	Команды без параметров:
	  ActorVDebugView.TraceOn / TraceOff — включить и выключить трассу писем (кольцо на 65 536 событий);
	  ActorVDebugView.Actors — живые акторы: виды, нити исполнителя, акторы с самыми длинными ящиками;
	  ActorVDebugView.Dead — мёртвая почта; ActorVDebugView.Traps — трапы под надзором со стеком;
	  ActorVDebugView.Graph — граф «кто кому пишет»; ActorVDebugView.Stuck — зависшие (первый вызов снимает срез,
	  следующий через несколько секунд сверяет); ActorVDebugView.LettersTop — письма самого загруженного актора.
	Команда с параметром (ссылка из отчёта «Акторы»): ActorVDebugView.Letters('вид:ячейка:поколение').
	Те же отчёты в консоль: ActorsLog, DeadLog, TrapsLog, GraphLog, StuckLog, LettersTopLog. *)

	IMPORT Console, Strings, Services, Dialog, Views, Containers,
		TextModels, TextViews, TextMappers, StdLinks,
		ActorV, ActorVGrain, ActorVDebug;

	CONST
		topRows = 40;
		letterRows = 60;
		edgeRows = 200;
		ms30 = 40000000H;

	VAR
		links: BOOLEAN;	(* отчёт вставляет ссылки (окно) или нет (консоль, тесты) *)

	PROCEDURE Ago (t: INTEGER): INTEGER;
	(* Сколько мс назад (по часам кольца: мс по модулю 2^30). *)
	BEGIN
		RETURN (SHORT(Services.Ticks() MOD ms30) - t) MOD ms30
	END Ago;

	PROCEDURE Flags (IN inf: ActorV.Info; OUT s: ARRAY OF CHAR);
	BEGIN
		s := "";
		IF ActorV.iRunning IN inf.flags THEN s := s + "идёт " END;
		IF ActorV.iReady IN inf.flags THEN s := s + "готов " END;
		IF ActorV.iSched IN inf.flags THEN s := s + "в очереди " END;
		IF ActorV.iPending IN inf.flags THEN s := s + "не принято " END;
		IF ActorV.iBackoff IN inf.flags THEN s := s + "задержка " END;
		IF ActorV.iWaitKids IN inf.flags THEN s := s + "ждёт детей " END;
		IF ActorV.iStopping IN inf.flags THEN s := s + "останавливается " END;
		IF s = "" THEN s := "ждёт" END
	END Flags;

	PROCEDURE Spec (IN r: ActorV.Ref; OUT s: ARRAY OF CHAR);
		VAR a, b, c: ARRAY 16 OF CHAR;
	BEGIN
		Strings.IntToString(r.kind, a); Strings.IntToString(r.i, b); Strings.IntToString(r.gen, c);
		s := a + ":" + b + ":" + c
	END Spec;

	PROCEDURE ActorName (VAR f: TextMappers.Formatter; IN r: ActorV.Ref);
	(* Имя актора; в окне — ссылка на его письма. *)
		VAR nm: ARRAY 128 OF CHAR; sp: ARRAY 48 OF CHAR; cmd: ARRAY 96 OF CHAR;
	BEGIN
		ActorVDebug.Describe(r, nm);
		IF links & (r.kind # 0) THEN
			Spec(r, sp); cmd := "ActorVDebugView.Letters('" + sp + "')";
			f.WriteView(StdLinks.dir.NewLink(cmd)); f.WriteString(nm); f.WriteView(StdLinks.dir.NewLink(""))
		ELSE f.WriteString(nm)
		END
	END ActorName;

	(* --- отчёты ------------------------------------------------------------------------------- *)

	PROCEDURE WriteActors* (VAR f: TextMappers.Formatter);
	(** Живые акторы: сводка, нити исполнителя, виды, виртуальные виды, акторы с самыми длинными ящиками. *)
		VAR i, n, w: INTEGER; live: LONGINT; k: ActorV.Kind; gk: ActorVGrain.Kind; nm: ARRAY 128 OF CHAR; fl: ARRAY 96 OF CHAR;
			rows: ARRAY topRows OF ActorVDebug.Row; cur: ActorV.Ref; q: INTEGER; sent, done: LONGINT;
	BEGIN
		ActorVDebug.Scan(0, rows, n, live);
		f.WriteString("Акторы ActorV: живых "); f.WriteInt(live);
		f.WriteString(", видов "); f.WriteInt(ActorV.KindCount());
		f.WriteString(", в очереди готовых "); f.WriteInt(ActorV.Ready());
		f.WriteString(", таймеров "); f.WriteInt(ActorV.Timers());
		f.WriteString(", блоков "); f.WriteInt(ActorV.BlocksInUse()); f.WriteLn;
		f.WriteString("Исполнитель: ");
		IF ActorV.Workers() = 0 THEN f.WriteString("последовательный (Run на вызвавшей нити)")
		ELSE f.WriteInt(ActorV.Workers()); f.WriteString(" рабочих нитей")
		END;
		f.WriteLn;
		FOR w := 0 TO ActorV.Workers() - 1 DO
			IF ActorV.WorkerInfo(w, cur, q, sent, done) THEN
				f.WriteString("  нить "); f.WriteInt(w); f.WriteString(": ");
				IF cur.kind = 0 THEN f.WriteString("свободна") ELSE f.WriteString("разбирает "); ActorName(f, cur) END;
				f.WriteString("; в очереди нити "); f.WriteInt(q);
				f.WriteString("; послано "); f.WriteInt(sent); f.WriteString(", разобрано "); f.WriteInt(done); f.WriteLn
			END
		END;
		f.WriteString("Трасса: ");
		IF ActorVDebug.on THEN f.WriteString("включена, записано "); f.WriteInt(ActorVDebug.Recorded()) ELSE f.WriteString("выключена (ActorVDebugView.TraceOn)") END;
		f.WriteLn; f.WriteLn;
		f.WriteString("Виды:"); f.WriteLn;
		f.WriteString("  №"); f.WriteTab; f.WriteString("вид"); f.WriteTab; f.WriteString("живых"); f.WriteTab;
		f.WriteString("писем"); f.WriteTab; f.WriteString("отказов"); f.WriteTab; f.WriteString("перезапусков"); f.WriteLn;
		FOR i := 1 TO ActorV.KindCount() DO
			k := ActorV.KindAt(i); ActorV.KindName(k, nm);
			f.WriteString("  "); f.WriteInt(i); f.WriteTab; f.WriteString(nm); f.WriteTab; f.WriteInt(k.live); f.WriteTab;
			f.WriteInt(k.delivered); f.WriteTab; f.WriteInt(k.failed); f.WriteTab; f.WriteInt(k.restarts); f.WriteLn
		END;
		IF ActorVGrain.KindCount() > 0 THEN
			f.WriteLn; f.WriteString("Виртуальные виды (ActorVGrain):"); f.WriteLn;
			FOR i := 1 TO ActorVGrain.KindCount() DO
				gk := ActorVGrain.KindAt(i); ActorVGrain.KindName(gk, nm);
				f.WriteString("  "); f.WriteString(nm); f.WriteString(": поднято "); f.WriteInt(gk.active);
				f.WriteString(", подъёмов "); f.WriteInt(gk.activations); f.WriteString(", выгрузок "); f.WriteInt(gk.passivations);
				f.WriteString(", отказов "); f.WriteInt(ActorVGrain.Failures(gk)); f.WriteLn
			END
		END;
		f.WriteLn;
		f.WriteString("Акторы с самыми длинными ящиками (до "); f.WriteInt(topRows); f.WriteString("):"); f.WriteLn;
		f.WriteString("  актор"); f.WriteTab; f.WriteString("ящик"); f.WriteTab; f.WriteString("состояние"); f.WriteTab;
		f.WriteString("нить"); f.WriteTab; f.WriteString("отказов"); f.WriteLn;
		FOR i := 0 TO n - 1 DO
			f.WriteString("  "); ActorName(f, rows[i].info.ref); f.WriteTab; f.WriteInt(rows[i].info.mailbox); f.WriteTab;
			Flags(rows[i].info, fl); f.WriteString(fl); f.WriteTab;
			IF rows[i].info.worker >= 0 THEN f.WriteInt(rows[i].info.worker)
			ELSIF rows[i].info.worker = -2 THEN f.WriteString("главная")
			ELSE f.WriteChar("-")
			END;
			f.WriteTab; f.WriteInt(rows[i].info.failures); f.WriteLn
		END;
		IF n = 0 THEN f.WriteString("  живых акторов нет"); f.WriteLn END
	END WriteActors;

	PROCEDURE EventLine (VAR f: TextMappers.Formatter; IN e: ActorVDebug.Event; IN self: ActorV.Ref);
		VAR tn: ARRAY 96 OF CHAR;
	BEGIN
		f.WriteString("  -"); f.WriteInt(Ago(e.t)); f.WriteString(" мс"); f.WriteTab;
		IF e.thr >= 0 THEN f.WriteString("нить "); f.WriteInt(e.thr) ELSE f.WriteString("-") END;
		f.WriteTab;
		ActorV.TypeName(e.mtype, tn);
		CASE e.ev OF
		| ActorV.evSend:
			IF (self.kind # 0) & ActorV.Same(e.from, self) THEN f.WriteString("послал "); ActorName(f, e.to)
			ELSE f.WriteString("получил в ящик от "); ActorName(f, e.from)
			END;
			f.WriteString(": "); f.WriteString(tn)
		| ActorV.evRecv:
			f.WriteString("разбирает от "); ActorName(f, e.from); f.WriteString(": "); f.WriteString(tn)
		| ActorV.evDead:
			f.WriteString("мёртвое письмо "); ActorName(f, e.from); f.WriteString(" -> "); ActorName(f, e.to);
			f.WriteString(": "); f.WriteString(tn); f.WriteString(", причина "); f.WriteInt(e.x)
		| ActorV.evTrap:
			f.WriteString("ТРАП "); f.WriteInt(e.x)
		ELSE f.WriteString("?")
		END;
		f.WriteLn
	END EventLine;

	PROCEDURE WriteLetters* (VAR f: TextMappers.Formatter; IN r: ActorV.Ref);
	(** Последние письма актора: послал, получил в ящик, разбирает, мёртвые, трапы; новые первыми. *)
		VAR ev: ARRAY letterRows OF ActorVDebug.Event; n, i: INTEGER; nm: ARRAY 128 OF CHAR;
	BEGIN
		ActorVDebug.Describe(r, nm);
		f.WriteString("Письма актора "); f.WriteString(nm);
		IF ActorV.Alive(r) THEN f.WriteString(" (жив, ящик "); f.WriteInt(ActorV.Mailbox(r)); f.WriteChar(")")
		ELSE f.WriteString(" (не жив)")
		END;
		f.WriteLn;
		IF ActorVDebug.Capacity() = 0 THEN f.WriteString("  трасса не включена (ActorVDebugView.TraceOn)"); f.WriteLn; RETURN END;
		ActorVDebug.Letters(r, letterRows, ev, n);
		FOR i := 0 TO n - 1 DO EventLine(f, ev[i], r) END;
		IF n = 0 THEN f.WriteString("  в трассе писем этого актора нет"); f.WriteLn END
	END WriteLetters;

	PROCEDURE WriteDead* (VAR f: TextMappers.Formatter);
	(** Мёртвая почта: счётчики ActorV и последние мёртвые письма из трассы. *)
		VAR ev: ARRAY letterRows OF ActorVDebug.Event; n, i: INTEGER; none: ActorV.Ref;
	BEGIN
		f.WriteString("Мёртвая почта"); f.WriteLn;
		f.WriteString("  адресат не жив: "); f.WriteInt(ActorV.dead);
		f.WriteString("; ящик полон: "); f.WriteInt(ActorV.full);
		f.WriteString("; ответ после тайм-аута: "); f.WriteInt(ActorV.late);
		f.WriteString("; отказов (нет памяти, тип): "); f.WriteInt(ActorV.refused); f.WriteLn;
		f.WriteString("  письмом DeadLetter наблюдателю: "); f.WriteInt(ActorV.deadLetters);
		f.WriteString("; сверх предела частоты: "); f.WriteInt(ActorV.deadDropped); f.WriteLn;
		IF ActorVDebug.Capacity() = 0 THEN f.WriteString("  список писем — после ActorVDebugView.TraceOn"); f.WriteLn; RETURN END;
		ActorV.Clear(none);
		ActorVDebug.DeadList(letterRows, ev, n);
		FOR i := 0 TO n - 1 DO EventLine(f, ev[i], none) END;
		IF n = 0 THEN f.WriteString("  в трассе мёртвых писем нет"); f.WriteLn END
	END WriteDead;

	PROCEDURE WriteTraps* (VAR f: TextMappers.Formatter);
	(** Трапы в Receive под надзором: актор, письмо, номер, стек. Кадр в окне — ссылка в исходник процедуры. *)
		VAR t: ActorVDebug.Trap; b, i: INTEGER; nm, tn: ARRAY 128 OF CHAR; cmd: ARRAY 200 OF CHAR; pos: ARRAY 16 OF CHAR;
	BEGIN
		f.WriteString("Трапы актора под надзором: "); f.WriteInt(ActorVDebug.TrapCount()); f.WriteLn;
		IF ActorVDebug.Capacity() = 0 THEN f.WriteString("  трасса не включена (ActorVDebugView.TraceOn)"); f.WriteLn; RETURN END;
		b := 0;
		WHILE ActorVDebug.GetTrap(b, t) DO
			INC(b);
			f.WriteLn;
			f.WriteString("ТРАП "); f.WriteInt(t.err); f.WriteString(" -"); f.WriteInt(Ago(t.t)); f.WriteString(" мс, актор ");
			ActorName(f, t.ref); ActorV.TypeName(t.mtype, tn);
			f.WriteString(", письмо "); f.WriteString(tn);
			IF t.thr >= 0 THEN f.WriteString(", нить "); f.WriteInt(t.thr) END;
			f.WriteLn;
			FOR i := 0 TO t.n - 1 DO
				f.WriteString("    ");
				IF links THEN
					cmd := "DevReferences.ShowText('" + t.frame[i].mod + "', '" + t.frame[i].proc + "', 'Mod')";
					f.WriteView(StdLinks.dir.NewLink(cmd));
					f.WriteString(t.frame[i].mod); f.WriteChar("."); f.WriteString(t.frame[i].proc);
					f.WriteView(StdLinks.dir.NewLink(""))
				ELSE f.WriteString(t.frame[i].mod); f.WriteChar("."); f.WriteString(t.frame[i].proc)
				END;
				f.WriteString("  [+"); f.WriteInt(t.frame[i].off); f.WriteChar("]");
				IF t.frame[i].src >= 0 THEN Strings.IntToString(t.frame[i].src, pos); f.WriteString(" позиция "); f.WriteString(pos) END;
				f.WriteLn
			END;
			IF t.n = 0 THEN f.WriteString("    кадры не сняты (трап на рабочей нити или вне модулей)"); f.WriteLn END
		END;
		IF ActorVDebug.TrapCount() > 0 THEN
			f.WriteLn; f.WriteString("Полное окно стека с переменными открывает DevDebug в момент трапа (окно «Trap»); здесь — след, который остаётся после перезапуска актора."); f.WriteLn
		END
	END WriteTraps;

	PROCEDURE WriteGraph* (VAR f: TextMappers.Formatter);
	(** Граф «кто кому пишет» по трассе: по видам и по акторам, затем в виде Graphviz DOT. *)
		VAR e: ARRAY edgeRows OF ActorVDebug.Edge; n, scanned, lost, i, pass: INTEGER; a, b, tn: ARRAY 128 OF CHAR;
	BEGIN
		IF ActorVDebug.Capacity() = 0 THEN f.WriteString("Граф: трасса не включена (ActorVDebugView.TraceOn)"); f.WriteLn; RETURN END;
		FOR pass := 0 TO 1 DO
			ActorVDebug.Graph(ActorVDebug.Capacity(), pass = 0, e, n, scanned, lost);
			IF pass = 0 THEN f.WriteString("Граф по видам") ELSE f.WriteString("Граф по акторам (первые 40)") END;
			f.WriteString(": событий просмотрено "); f.WriteInt(scanned);
			IF lost > 0 THEN f.WriteString(", пар без места в таблице "); f.WriteInt(lost) END;
			f.WriteLn;
			FOR i := 0 TO n - 1 DO
				IF (pass = 0) OR (i < 40) THEN
					ActorVDebug.Describe(e[i].from, a);
					ActorVDebug.Describe(e[i].to, b);
					IF pass = 0 THEN
						IF e[i].from.kind # 0 THEN ActorV.KindName(ActorV.KindAt(e[i].from.kind), a) END;
						IF e[i].to.kind # 0 THEN ActorV.KindName(ActorV.KindAt(e[i].to.kind), b) END
					END;
					ActorV.TypeName(e[i].mtype, tn);
					f.WriteString("  "); f.WriteString(a); f.WriteString(" -> "); f.WriteString(b); f.WriteString(": ");
					f.WriteInt(e[i].n); f.WriteString(" (тип "); f.WriteString(tn); f.WriteChar(")"); f.WriteLn
				END
			END;
			f.WriteLn
		END;
		ActorVDebug.Graph(ActorVDebug.Capacity(), TRUE, e, n, scanned, lost);
		f.WriteString("Graphviz DOT (по видам):"); f.WriteLn;
		f.WriteString("digraph actors {"); f.WriteLn;
		FOR i := 0 TO n - 1 DO
			IF e[i].from.kind # 0 THEN ActorV.KindName(ActorV.KindAt(e[i].from.kind), a) ELSE a := "внешний" END;
			IF e[i].to.kind # 0 THEN ActorV.KindName(ActorV.KindAt(e[i].to.kind), b) ELSE b := "внешний" END;
			f.WriteString('  "'); f.WriteString(a); f.WriteString('" -> "'); f.WriteString(b);
			f.WriteString('" [label="'); f.WriteInt(e[i].n); f.WriteString('"];'); f.WriteLn
		END;
		f.WriteString("}"); f.WriteLn
	END WriteGraph;

	PROCEDURE WhyText (why: INTEGER; OUT s: ARRAY OF CHAR);
	BEGIN
		CASE why OF
		| ActorVDebug.whyBackoff: s := "ждёт перезапуска (задержка надзора)"
		| ActorVDebug.whyWaitKids: s := "остановлен, ждёт Stopping детей"
		| ActorVDebug.whyStopping: s := "останавливается"
		| ActorVDebug.whyRunning: s := "Receive идёт и не кончается"
		| ActorVDebug.whyQueued: s := "в очереди готовых, исполнитель не дошёл"
		ELSE s := "не в очереди и не в разборе — письма потеряли ход"
		END
	END WhyText;

	PROCEDURE WriteStuck* (VAR f: TextMappers.Formatter; minAgeMs: INTEGER);
	(** Зависшие: ящик не пуст и не короче, чем в прошлом срезе, голова ящика не сдвинулась. Первый вызов (или срез
		моложе minAgeMs) снимает срез; следующий сверяет с ним и снимает новый. *)
		VAR rows: ARRAY topRows OF ActorVDebug.StuckRow; n, i, cnt: INTEGER; why: ARRAY 96 OF CHAR;
	BEGIN
		IF ActorVDebug.Stuck(minAgeMs, rows, n) THEN
			f.WriteString("Зависшие (ящик не пуст, актор не брал писем со времени среза): "); f.WriteInt(n); f.WriteLn;
			FOR i := 0 TO n - 1 DO
				f.WriteString("  "); ActorName(f, rows[i].info.ref); f.WriteString(": ящик "); f.WriteInt(rows[i].was);
				f.WriteString(" -> "); f.WriteInt(rows[i].info.mailbox); f.WriteString(", ");
				WhyText(rows[i].why, why); f.WriteString(why); f.WriteLn
			END;
			IF n = 0 THEN f.WriteString("  зависших нет"); f.WriteLn END;
			cnt := ActorVDebug.Sample();
			f.WriteString("Срез обновлён: в нём акторов с письмами "); f.WriteInt(cnt); f.WriteLn
		ELSE
			cnt := ActorVDebug.Sample();
			f.WriteString("Срез снят: акторов с письмами "); f.WriteInt(cnt);
			f.WriteString(". Повторите команду через несколько секунд: зависшим считается актор, у которого письма лежат и голова ящика не сдвинулась."); f.WriteLn
		END
	END WriteStuck;

	(* --- вывод ------------------------------------------------------------------------------- *)

	PROCEDURE OpenWindow (t: TextModels.Model; title: Views.Title);
		VAR v: TextViews.View; c: Containers.Controller;
	BEGIN
		Dialog.MapString(title, title);
		v := TextViews.dir.New(t);
		c := v.ThisController();
		IF c # NIL THEN c.SetOpts(c.opts - {Containers.noFocus, Containers.noSelection} + {Containers.noCaret}) END;
		Views.OpenAux(v, title)
	END OpenWindow;

	PROCEDURE ToConsole (t: TextModels.Model);
		VAR rd: TextModels.Reader; ch: CHAR;
	BEGIN
		rd := t.NewReader(NIL); rd.ReadChar(ch);
		WHILE ~rd.eot DO
			IF ch = 0DX THEN Console.WriteLn ELSIF ch = 9X THEN Console.WriteChar(" "); Console.WriteChar(" ") ELSIF ch >= " " THEN Console.WriteChar(ch) END;
			rd.ReadChar(ch)
		END
	END ToConsole;

	PROCEDURE Emit (what: INTEGER; IN spec: ARRAY OF CHAR; log: BOOLEAN);
		VAR t: TextModels.Model; f: TextMappers.Formatter; r: ActorV.Ref; k, i, g, p: INTEGER; title: Views.Title;
			rows: ARRAY 1 OF ActorVDebug.Row; n: INTEGER; live: LONGINT;
	BEGIN
		links := ~log;
		t := TextModels.dir.New(); f.ConnectTo(t);
		CASE what OF
		| 0: title := "Акторы"; WriteActors(f)
		| 1: title := "Мёртвая почта"; WriteDead(f)
		| 2: title := "Трапы акторов"; WriteTraps(f)
		| 3: title := "Граф акторов"; WriteGraph(f)
		| 4: title := "Зависшие акторы"; WriteStuck(f, 3000)
		| 5, 6:
			title := "Письма актора";
			IF what = 6 THEN
				ActorVDebug.Scan(0, rows, n, live);
				IF n > 0 THEN r := rows[0].info.ref ELSE ActorV.Clear(r) END
			ELSE
				p := 0; k := 0; i := 0; g := 0;
				WHILE (spec[p] >= "0") & (spec[p] <= "9") DO k := k * 10 + ORD(spec[p]) - ORD("0"); INC(p) END; INC(p);
				WHILE (spec[p] >= "0") & (spec[p] <= "9") DO i := i * 10 + ORD(spec[p]) - ORD("0"); INC(p) END; INC(p);
				WHILE (spec[p] >= "0") & (spec[p] <= "9") DO g := g * 10 + ORD(spec[p]) - ORD("0"); INC(p) END;
				ActorV.MakeRef(k, i, g, r)
			END;
			WriteLetters(f, r)
		END;
		links := FALSE;
		IF log THEN ToConsole(t) ELSE OpenWindow(t, title) END
	END Emit;

	(* --- команды ---------------------------------------------------------------------------- *)

	PROCEDURE TraceOn*;
	BEGIN
		IF ActorVDebug.Enable(0) THEN Console.WriteStr("ActorVDebug: трасса включена"); Console.WriteLn
		ELSE Console.WriteStr("ActorVDebug: нет памяти под кольцо"); Console.WriteLn
		END
	END TraceOn;

	PROCEDURE TraceOff*;
	BEGIN
		ActorVDebug.Disable; Console.WriteStr("ActorVDebug: трасса выключена"); Console.WriteLn
	END TraceOff;

	PROCEDURE Actors*; BEGIN Emit(0, "", FALSE) END Actors;
	PROCEDURE Dead*; BEGIN Emit(1, "", FALSE) END Dead;
	PROCEDURE Traps*; BEGIN Emit(2, "", FALSE) END Traps;
	PROCEDURE Graph*; BEGIN Emit(3, "", FALSE) END Graph;
	PROCEDURE Stuck*; BEGIN Emit(4, "", FALSE) END Stuck;
	PROCEDURE LettersTop*; BEGIN Emit(6, "", FALSE) END LettersTop;
	PROCEDURE Letters* (spec: ARRAY OF CHAR); BEGIN Emit(5, spec, FALSE) END Letters;

	PROCEDURE ActorsLog*; BEGIN Emit(0, "", TRUE) END ActorsLog;
	PROCEDURE DeadLog*; BEGIN Emit(1, "", TRUE) END DeadLog;
	PROCEDURE TrapsLog*; BEGIN Emit(2, "", TRUE) END TrapsLog;
	PROCEDURE GraphLog*; BEGIN Emit(3, "", TRUE) END GraphLog;
	PROCEDURE StuckLog*; BEGIN Emit(4, "", TRUE) END StuckLog;
	PROCEDURE LettersTopLog*; BEGIN Emit(6, "", TRUE) END LettersTopLog;

END ActorVDebugView.
