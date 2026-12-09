MODULE ActorVSimNet;
(** Провод ActorVNet поверх модельной сети ActorVSim (ADR 0130, 0204).

	Актор шлёт обычным путём: ActorVGrain.Tell чужому ключу, ActorVNet собирает кадр, Flush отдаёт его проводу. Здесь провод —
	Wire, который не пишет в сокет, а ставит кадр в модельную сеть ActorVSim (SendFrame): задержка, потеря, дубль,
	перестановка, разрыв и разделение решаются по зерну, как для писем (Send); кадр доходит до получателя узла в модельное
	время (Advance, RunTo, Settle). Код ядра и ActorVNet не меняется: под симуляцией различается только то, какой провод
	передан Join.

	Узлы сети — числа 0..ActorVSim.maxNodes-1; имя узла ActorVNet связывается с числом Name.

	Два вида провода.
	- New: провод без узла и без рукопожатия; получатель кадров — Bind (ActorVSim.Bind), он сам отдаёт кадр нужному узлу
		(тесты одного узла на процесс: Leave, Join под другим именем, ActorVNet.Deliver).
	- Attach: провод узла ActorVNet.Node (ADR 0204) — несколько узлов в одном процессе. Получатель кадров ставится сам:
		кадр узлу сети отдаётся его Node (Use, Deliver). Соединение — с рукопожатием, как у TCP-провода: первая отправка
		члену шлёт HelloFrame и не отдаёт кадр (письма кадра теряются: доставка «не более одного раза»); получатель сверяет
		его Accept и отвечает своим HelloFrame с меткой ответа (replyMark; ответ ответа не вызывает; потерянный
		ответ — следующая отправка шлёт рукопожатие снова). Письма уходят члену, только когда
		его рукопожатие принято (Connected). Отвергнутое рукопожатие — соединения нет, следующая отправка пробует снова.

	Имена узлов Begin ActorVSim не сбрасывает — Clear. *)

	IMPORT S := SYSTEM, VN := ActorVNet, Sim := ActorVSim;

	CONST
		maxNodes = Sim.maxNodes;
		helloCap = 16 + 2 * VN.nameLen + 4;
		replyMark = 52504C59H;	(* "RPLY": 4 байта за HelloFrame — ответное рукопожатие *)

		(** порчи для тестов *)
		mutNoHelloWait* = 0;	(** кадр уходит до принятого рукопожатия *)
		mutNoHelloReply* = 1;	(** получатель рукопожатия не отвечает своим *)

	TYPE
		(** Провод узла node модельной сети. *)
		Wire* = POINTER TO RECORD (VN.Wire)
			node-: INTEGER;
			nd: VN.Node;	(* Attach: узел; NIL — провод New, без рукопожатия *)
			conn: SET	(* узлы сети, рукопожатие которых принято *)
		END;

	VAR
		names: ARRAY maxNodes OF VN.Name;
		wires: ARRAY maxNodes OF Wire;	(* провод Attach узла сети *)
		mutations*: SET;
		refused-: LONGINT;	(** кадров не принято: имя узла неизвестно или сеть отказала (пул, размер) *)
		hellos-: LONGINT;	(** рукопожатий отправлено *)
		notConnected-: LONGINT;	(** кадров не отдано: рукопожатие члена ещё не принято *)
		refusedHellos-: LONGINT;	(** рукопожатий отвергнуто (ActorVNet.Accept) или от неназванного узла *)

	PROCEDURE Clear*;
	(** Имена узлов и провода Attach забыты. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO maxNodes - 1 DO names[i] := ""; wires[i] := NIL END;
		refused := 0; hellos := 0; notConnected := 0; refusedHellos := 0
	END Clear;

	PROCEDURE Name* (node: INTEGER; IN name: ARRAY OF CHAR);
	(** Узел сети node зовётся name (имя ActorVNet). Пред: node в 0..maxNodes-1, name # "" и короче VN.nameLen — 20. *)
	BEGIN
		ASSERT((node >= 0) & (node < maxNodes) & (name # "") & (LEN(name$) < VN.nameLen), 20);
		names[node] := name$
	END Name;

	PROCEDURE NodeOf* (IN name: ARRAY OF CHAR): INTEGER;
	(** Пост: номер узла по имени; -1 — имя не названо. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO maxNodes - 1 DO
			IF (names[i] # "") & (names[i] = name$) THEN RETURN i END
		END;
		RETURN -1
	END NodeOf;

	PROCEDURE New* (node: INTEGER): Wire;
	(** Провод узла node для ActorVNet.Join, без рукопожатия. Пред: node в 0..maxNodes-1 — 20. *)
		VAR w: Wire;
	BEGIN
		ASSERT((node >= 0) & (node < maxNodes), 20);
		NEW(w); w.node := node;
		RETURN w
	END New;

	PROCEDURE Hello (w: Wire; dst: INTEGER; reply: BOOLEAN);
	(* HelloFrame узла провода; ответ — с меткой replyMark за ним (Accept байты за именем не читает) *)
		VAR b: ARRAY helloCap OF BYTE; l: INTEGER;
	BEGIN
		w.nd.HelloFrame(b, l);
		IF reply THEN S.PUT(S.ADR(b[l]), replyMark); INC(l, 4) END;
		IF Sim.SendFrame(w.node, dst, b, l) THEN INC(hellos) ELSE INC(refused) END
	END Hello;

	PROCEDURE (w: Wire) Send* (IN to: ARRAY OF CHAR; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
		VAR dst: INTEGER;
	BEGIN
		dst := NodeOf(to);
		IF dst < 0 THEN INC(refused); RETURN FALSE END;
		IF (w.nd # NIL) & ~(dst IN w.conn) & ~(mutNoHelloWait IN mutations) THEN
			Hello(w, dst, FALSE); INC(notConnected); RETURN FALSE
		END;
		IF ~Sim.SendFrame(w.node, dst, b, len) THEN INC(refused); RETURN FALSE END;
		RETURN TRUE
	END Send;

	PROCEDURE Receive (IN b: ARRAY OF BYTE; len: INTEGER);
	(* получатель кадров узлов Attach: рукопожатие или кадр ActorVNet *)
		VAR w: Wire; magic, width, src, l, mark: INTEGER; peer: VN.Name;
	BEGIN
		w := NIL; IF (Sim.rxNode >= 0) & (Sim.rxNode < maxNodes) THEN w := wires[Sim.rxNode] END;
		IF w = NIL THEN INC(refused); RETURN END;
		magic := 0; IF len >= 4 THEN S.GET(S.ADR(b[0]), magic) END;
		IF magic = VN.helloMagic THEN
			src := -1;
			IF VN.Accept(b, len, peer, width) THEN src := NodeOf(peer) END;
			IF src < 0 THEN INC(refusedHellos)
			ELSE
				INCL(w.conn, src);
				S.GET(S.ADR(b[12]), l); mark := 0;
				IF len >= 16 + 2 * l + 4 THEN S.GET(S.ADR(b[16 + 2 * l]), mark) END;
				(* не ответ — отправитель ещё не соединён: ответить (и повторно — прошлый ответ мог потеряться) *)
				IF (mark # replyMark) & ~(mutNoHelloReply IN mutations) THEN Hello(w, src, TRUE) END
			END
		ELSE
			w.nd.Use; w.nd.Deliver(b, 0, len)
		END
	END Receive;

	PROCEDURE Attach* (node: INTEGER; nd: VN.Node): Wire;
	(** Провод узла nd на узле сети node, с рукопожатием; кадры узлу сети отдаются nd (ActorVSim.Bind). Дальше —
		nd.Join(имя, провод) и Name(node, имя). Пред: node в 0..maxNodes-1, nd # NIL — 20. *)
		VAR w: Wire;
	BEGIN
		ASSERT((node >= 0) & (node < maxNodes) & (nd # NIL), 20);
		NEW(w); w.node := node; w.nd := nd; w.conn := {};
		wires[node] := w; Sim.Bind(node, Receive);
		RETURN w
	END Attach;

	PROCEDURE Connected* (w: Wire; IN to: ARRAY OF CHAR): BOOLEAN;
	(** Пост: рукопожатие члена to принято проводом w (у провода New — всегда TRUE). *)
		VAR dst: INTEGER;
	BEGIN
		IF w.nd = NIL THEN RETURN TRUE END;
		dst := NodeOf(to);
		RETURN (dst >= 0) & (dst IN w.conn)
	END Connected;

	PROCEDURE Disconnect* (w: Wire);
	(** Соединения провода w забыты (разрыв, перезапуск узла): следующая отправка начнёт с рукопожатия. *)
	BEGIN
		w.conn := {}
	END Disconnect;

BEGIN
	Clear
END ActorVSimNet.
