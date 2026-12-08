MODULE IfaceIfaces;
(** Реестр реализаций интерфейса: слот по имени типа, поколение слота, номер реестра. *)

	CONST Max* = 64;

	TYPE
		Kind* = RECORD iface-, slot-, gen-: INTEGER END;
		Registry* = RECORD
			id: INTEGER;
			names: ARRAY Max OF ARRAY 32 OF CHAR;
			gens: ARRAY Max OF INTEGER;
			live: ARRAY Max OF BOOLEAN
		END;

	VAR nextId: INTEGER;

	PROCEDURE (VAR r: Registry) Alive* (IN k: Kind): BOOLEAN, NEW;
	BEGIN
		RETURN (k.iface # 0) & (k.iface = r.id) & (k.slot >= 0) & (k.slot < Max)
			& r.live[k.slot] & (r.gens[k.slot] = k.gen)
	END Alive;

	PROCEDURE (VAR r: Registry) Remove* (IN k: Kind), NEW;
	BEGIN
		ASSERT(r.Alive(k), 21);
		r.live[k.slot] := FALSE
	END Remove;

	PROCEDURE (VAR r: Registry) Add* (IN name: ARRAY OF CHAR; OUT k: Kind), NEW;
		VAR i, free: INTEGER;
	BEGIN
		IF r.id = 0 THEN INC(nextId); r.id := nextId END;
		i := 0; free := -1;
		WHILE (i < Max) & (r.names[i] # name) DO
			IF (free < 0) & (r.names[i] = "") THEN free := i END;
			INC(i)
		END;
		IF i = Max THEN ASSERT(free >= 0, 22); i := free; r.names[i] := name$ END;
		IF ~r.live[i] THEN INC(r.gens[i]); r.live[i] := TRUE END;
		k.iface := r.id; k.slot := i; k.gen := r.gens[i]
	END Add;

	PROCEDURE (VAR r: Registry) Find* (IN name: ARRAY OF CHAR; OUT k: Kind): BOOLEAN, NEW;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < Max) & (r.names[i] # name) DO INC(i) END;
		IF (i < Max) & r.live[i] THEN k.iface := r.id; k.slot := i; k.gen := r.gens[i]; RETURN TRUE
		ELSE k.iface := 0; k.slot := -1; k.gen := 0; RETURN FALSE
		END
	END Find;

END IfaceIfaces.
