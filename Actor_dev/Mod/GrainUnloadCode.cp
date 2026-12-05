MODULE Actor_devGrainUnloadCode;
(** Мишень Actor_devGrainUnload: модуль сохраняемой части вида ActorVGrain, который никто не импортирует (refcnt = 0).
	Тело регистрирует вид без хранилища; акторов не заводит — пассивный вид держит модуль и без ячеек. *)

	IMPORT ActorV, ActorVGrain;

	TYPE S = RECORD (ActorVGrain.State) n: INTEGER END;

	VAR k: ActorVGrain.Kind; s: S; t: ActorVGrain.NoTemp; res: INTEGER;

	PROCEDURE (VAR s: S) Handle* (IN self: ActorVGrain.Id; VAR t: ActorVGrain.Temp; IN m: ActorV.Msg);
	BEGIN
		INC(s.n)
	END Handle;

BEGIN
	ActorVGrain.RegisterKind("Actor_devGrainUnloadCode", s, t, NIL, k, res); ASSERT(res = ActorVGrain.ok, 100)
END Actor_devGrainUnloadCode.
