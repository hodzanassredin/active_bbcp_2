MODULE ActorVSimNet;
(** Провод ActorVNet поверх модельной сети ActorVSim (ADR 0130).

	Актор шлёт обычным путём: ActorVGrain.Tell чужому ключу, ActorVNet собирает кадр, Flush отдаёт его проводу. Здесь провод —
	Wire, который не пишет в сокет, а ставит кадр в модельную сеть ActorVSim (SendFrame): задержка, потеря, дубль,
	перестановка, разрыв и разделение решаются по зерну, как для писем (Send); кадр доходит до получателя узла в модельное
	время (Advance, RunTo, Settle). Код ядра и ActorVNet не меняется: под симуляцией различается только то, какой провод
	передан Join.

	Узлы сети — числа 0..ActorVSim.maxNodes-1; имя узла ActorVNet связывается с числом Name. Провод знает свой узел (src);
	получатель кадров узла — Bind (ActorVSim.Bind): обычно он «становится» узлом (Leave, Join под его именем) и отдаёт кадр
	ActorVNet.Deliver, как это делают тесты одного процесса. Рукопожатие (HelloFrame, Accept) в модель не входит.

	Провод один на процесс, как и ActorVNet; имена узлов Begin ActorVSim не сбрасывает — Clear. *)

	IMPORT VN := ActorVNet, Sim := ActorVSim;

	CONST maxNodes = Sim.maxNodes;

	TYPE
		(** Провод узла node модельной сети. *)
		Wire* = POINTER TO RECORD (VN.Wire) node-: INTEGER END;

	VAR
		names: ARRAY maxNodes OF VN.Name;
		refused-: LONGINT;	(** кадров не принято: имя узла неизвестно или сеть отказала (пул, размер) *)

	PROCEDURE Clear*;
	(** Имена узлов забыты. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO maxNodes - 1 DO names[i] := "" END;
		refused := 0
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
	(** Провод узла node для ActorVNet.Join. Пред: node в 0..maxNodes-1 — 20. *)
		VAR w: Wire;
	BEGIN
		ASSERT((node >= 0) & (node < maxNodes), 20);
		NEW(w); w.node := node;
		RETURN w
	END New;

	PROCEDURE (w: Wire) Send* (IN to: ARRAY OF CHAR; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
		VAR dst: INTEGER;
	BEGIN
		dst := NodeOf(to);
		IF (dst < 0) OR ~Sim.SendFrame(w.node, dst, b, len) THEN INC(refused); RETURN FALSE END;
		RETURN TRUE
	END Send;

BEGIN
	Clear
END ActorVSimNet.
