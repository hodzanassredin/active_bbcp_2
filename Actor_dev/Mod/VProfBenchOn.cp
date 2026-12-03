MODULE Actor_devVProfBenchOn;
(** Включает профиль акторов для замера Actor_devVProfBench (ADR 0080); грузится по BENCH_PROF=1. *)
	IMPORT ActorV, Bench := Actor_devVProfBench;

	PROCEDURE On (on: BOOLEAN);
		VAR ok: BOOLEAN;
	BEGIN
		ok := ActorV.ProfileOn(on); ASSERT(ok, 100)
	END On;

BEGIN
	Bench.onProf := On
END Actor_devVProfBenchOn.
