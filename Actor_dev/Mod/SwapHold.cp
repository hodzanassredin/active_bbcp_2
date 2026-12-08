MODULE Actor_devSwapHold;
(** Вид A другого модуля (ADR 0154): держит адрес поля x ячейки вида B модуля Actor_devSwapK1 — ссылку между видами
	разных модулей. Сам не заменяется; SwapKindsWith переводит его адрес, когда B заменяют K1 -> K2. *)

	IMPORT S := SYSTEM, ActorV, M := Actor_devSwapMsg;

	TYPE
		A* = RECORD (ActorV.State) count: INTEGER; p: S.ADDRESS END;

	PROCEDURE (VAR s: A) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: M.Link DO s.p := M.addr
		| m: M.Peek DO M.version := 7; M.addr := s.p
		ELSE
		END
	END Receive;

END Actor_devSwapHold.
