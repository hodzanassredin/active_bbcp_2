MODULE Actor_devDenseUnloadCode;
(** Мишень Actor_devDenseUnload: модуль поведения, который никто не импортирует (refcnt = 0). Тело регистрирует вид
	ActorDense со своим типом состояния и заводит одну ячейку. *)

	IMPORT ActorDense;

	TYPE S = RECORD (ActorDense.State) n: INTEGER END;

	VAR k: ActorDense.Kind; r: ActorDense.Ref; s: S; res: INTEGER; ok: BOOLEAN;

	PROCEDURE (VAR s: S) Receive* (IN self: ActorDense.Ref; IN m: ActorDense.Msg);
	BEGIN
		INC(s.n)
	END Receive;

	PROCEDURE CloseKind*;
	BEGIN
		ActorDense.Close(k)
	END CloseKind;

BEGIN
	ActorDense.Register(s, k, res); ASSERT(res = ActorDense.ok, 100);
	ok := ActorDense.Spawn(k, r); ASSERT(ok, 101)
END Actor_devDenseUnloadCode.
