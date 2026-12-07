MODULE Actor_devSwapK2;
(** Модуль поведения с двумя видами, версия 2 (ADR 0142): B хранит x (в версии 2 поля переставлены и спереди pad),
	A хранит адрес поля x ячейки B — ссылку между состояниями двух видов одного модуля. SwapKinds заменяет оба вида:
	адрес в A переводится по карте полей B. Его никто не импортирует. *)

	IMPORT S := SYSTEM, ActorV, M := Actor_devSwapMsg;

	TYPE
		A* = RECORD (ActorV.State) count: INTEGER; p: S.ADDRESS END;
		B* = RECORD (ActorV.State) pad: LONGINT; y, x: INTEGER END;

	PROCEDURE (VAR s: A) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: M.Link DO s.p := M.addr
		| m: M.Peek DO M.version := 2; M.addr := s.p
		| m: M.HangFor DO M.count := 1; M.Spin(m.ms)
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: B) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: M.Expose DO M.version := 2; M.addr := S.ADR(s.x)
		| m: M.HangFor DO M.gone := 1; M.Spin(m.ms)
		ELSE
		END
	END Receive;

END Actor_devSwapK2.
