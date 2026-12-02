MODULE Gl3dAudioSynth;
(**
	Звук 3D-окна города (Gl3dTraffic) без файлов: всё считается из чисел. Модуль чистый — без SDL и без кучи: состояние в
	глобалах, буфер выхода передаёт вызывающий. Устройство и очередь — в Gl3dAudio; здесь только расчёт, поэтому он
	проверяется юнит-тестом (Gl3d_devAudio): одинаковое зерно и одинаковые сцены дают одинаковый буфер.

	Слои (22050 Гц, стерео, 16 бит):
	  гул города  — два шума через фильтры (по каналу свои); громче от числа машин рядом с камерой, тише с высотой и ночью;
	  моторы      — до 8 голосов на ближайшие машины: тон от скорости (40 + 3,5 Гц на м/с и три обертона), шум шин от
	                скорости, громкость 1 / (1 + (d / 12)^2) с обрезкой на 160 м, панорама от направления к камере (равная
	                мощность); голос закреплён за машиной по id, поэтому фаза и тон не рвутся, когда порядок списка меняется;
	  гудки       — когда рядом (до 120 м) стоят не менее трёх машин (скорость меньше 0,8 м/с), редко (в среднем раз в 8 с,
	                не чаще раза в 1,5 с) одна из стоящих гудит один-два раза двумя тонами 400 и 500 Гц;
	  птицы       — днём и на рассвете (солнце выше -8 градусов), ниже 250 м: щебет из 2–4 коротких свистов с подъёмом или спадом тона, в случайной панораме;
	  ветер       — полосовой шум с порывами; сильнее с высотой, тише ночью.
	Дневной свет — от высоты солнца (ObxSun, как у неба в Gl3dTraffic): ночью (солнце ниже -6 градусов) птиц нет, ветер и гул тише.

	Расчёт сцены (Scene, раз в кадр) только ставит цели; Render их сглаживает по отсчётам (без щелчков) и пишет буфер.
	Синус — параболическое приближение без libm, шум — линейный конгруэнтный: результат одинаков на всех машинах.
	Выделений из кучи нет: ни в Scene, ни в Render.
**)

	IMPORT Math;

	CONST
		Rate* = 22050; HashInit* = 2166136261; M31 = 2147483648; M32 = 4294967296;
		MaxCars* = 16;	(** сколько машин из списка Scene читает (первые, список — от ближней) *)
		Voices* = 8;
		Reach = 160.0;	(* дальше моторы не слышны, м *)
		HornDist = 120.0; JamCars = 3; JamSpeed = 0.8;
		SmoothG = 0.002; SmoothF = 0.004; SmoothS = 0.0003;
		BirdSlot = 2646; BirdOn = 1543;	(* 0,12 с на свист, из них 0,07 с звук *)
		BeepOn = 4851; BeepGap = 2646;	(* гудок 0,22 с, пауза 0,12 с *)

	TYPE
		Car* = RECORD
			id*: INTEGER;	(** постоянный номер машины: за ним закреплён голос мотора *)
			x*, z*: REAL;	(** метры, мировые координаты Gl3dTraffic (X — восток, Z — на юг) *)
			v*: REAL	(** скорость, м/с, не меньше 0 *)
		END;
		Voice = RECORD id: INTEGER; on: BOOLEAN; ph, f, ft, gl, gr, tl, tr, lp, ta: REAL END;
		Horn = RECORD on: BOOLEAN; p1, p2, f1, f2, gl, gr: REAL; n, beeps: INTEGER END;
		Bird = RECORD on: BOOLEAN; ph, f0, f1, g, gl, gr: REAL; n, len: INTEGER END;

	VAR
		rng: LONGINT;
		vo: ARRAY Voices OF Voice;
		ho: ARRAY 2 OF Horn;
		bi: ARRAY 2 OF Bird;
		hA, hB, wA, wB: ARRAY 2 OF REAL;	(* состояния фильтров гула и ветра по каналам *)
		humG, humT, windG, windT, gustPh, swellPh, birdIn, hornIn: REAL;
		busy-: REAL;	(** 0..1: сколько машин рядом, как её слышит гул (для проверок) *)
		day-: REAL;	(** 0..1: дневной свет по высоте солнца *)
		nearest-: REAL;	(** расстояние до ближайшей машины в списке последнего Scene, м (1000, если машин нет) *)
	engine-: REAL;	(** наибольшая цель громкости мотора последнего Scene, 0..1 (для HUD) *)
	voicesOn-, hornsOn-, birdsOn-: INTEGER;	(** занято голосов, гудков и птиц сейчас *)
		hornsStarted-, birdsStarted-: INTEGER;	(** сколько запущено с Reset *)

	PROCEDURE Noise (): REAL;
	(* белый шум -1..1; старшие биты конгруэнтного генератора (младшие периодичны) *)
	BEGIN
		rng := (rng * 1103515245 + 12345) MOD M31;
		RETURN (rng DIV 256) / 4194304.0 - 1.0
	END Noise;

	PROCEDURE Rnd (): REAL;
	(* 0..1 *)
	BEGIN
		RETURN (Noise() + 1.0) * 0.5
	END Rnd;

	PROCEDURE SinP (x: REAL): REAL;
	(* синус периода 1 (знак обратный обычному), x в 0..1; погрешность около 0,1 % *)
		VAR p, y: REAL;
	BEGIN
		p := 2 * x - 1;
		y := 4 * p * (1 - ABS(p));
		RETURN y * (0.775 + 0.225 * ABS(y))
	END SinP;

	PROCEDURE Wrap (x: REAL): REAL;
	BEGIN
		IF x >= 1 THEN RETURN x - 1 ELSE RETURN x END
	END Wrap;

	PROCEDURE Frac (x: REAL): REAL;
	(* дробная часть, x >= 0; SinP ждёт аргумент строго в 0..1, иначе в звуке разрывы (треск) *)
	BEGIN
		RETURN x - ENTIER(x)
	END Frac;

	PROCEDURE Pan (p: REAL; OUT l, r: REAL);
	(* равная мощность: p в -1 (слева) .. 1 (справа); корень — Math.Sqrt, он точен по IEEE *)
	BEGIN
		IF p < -1 THEN p := -1 ELSIF p > 1 THEN p := 1 END;
		l := Math.Sqrt((1 - p) * 0.5); r := Math.Sqrt((1 + p) * 0.5)
	END Pan;

	PROCEDURE Reset* (seed: INTEGER);
	(** Тишина и начальное состояние; seed определяет весь шум и все случайные события. *)
		VAR i: INTEGER;
	BEGIN
		rng := seed MOD M31;
		FOR i := 0 TO Voices - 1 DO
			vo[i].id := -1; vo[i].on := FALSE; vo[i].ph := 0; vo[i].f := 30; vo[i].ft := 30;
			vo[i].gl := 0; vo[i].gr := 0; vo[i].tl := 0; vo[i].tr := 0; vo[i].lp := 0; vo[i].ta := 0
		END;
		FOR i := 0 TO 1 DO
			ho[i].on := FALSE; bi[i].on := FALSE;
			hA[i] := 0; hB[i] := 0; wA[i] := 0; wB[i] := 0
		END;
		humG := 0; humT := 0; windG := 0; windT := 0; gustPh := 0; swellPh := 0;
		birdIn := 1.0; hornIn := 2.0; busy := 0; day := 0; nearest := 1000; engine := 0;
		voicesOn := 0; hornsOn := 0; birdsOn := 0; hornsStarted := 0; birdsStarted := 0
	END Reset;

	PROCEDURE Smooth01 (x: REAL): REAL;
	BEGIN
		IF x <= 0 THEN RETURN 0 ELSIF x >= 1 THEN RETURN 1 ELSE RETURN x * x * (3 - 2 * x) END
	END Smooth01;

	PROCEDURE EngineGain (d, v, dayK: REAL): REAL;
	(* громкость мотора: 1 / (1 + (d / 12)^2), на холостом вдвое тише, к 160 м — в ноль, ночью тише *)
	BEGIN
		RETURN 0.9 / (1 + (d / 12) * (d / 12)) * (1 - d / Reach) * (0.5 + 0.5 * dayK) * (0.45 + 0.55 * v / (v + 6))
	END EngineGain;

	PROCEDURE StartHorn (dx, dz, d, rx, rz: REAL; dayK: REAL);
		VAR h, p, hd, l, r: REAL; i, k: INTEGER;
	BEGIN
		k := -1;
		FOR i := 0 TO 1 DO IF (k < 0) & ~ho[i].on THEN k := i END END;
		IF k < 0 THEN RETURN END;
		hd := Math.Sqrt(dx * dx + dz * dz) + 0.001;
		p := (dx * rx + dz * rz) / hd * (hd / (hd + 4));
		Pan(p, l, r);
		h := 0.9 / (1 + (d / 12) * (d / 12)) * (1 - d / Reach) * (0.6 + 0.4 * dayK);
		ho[k].on := TRUE; ho[k].p1 := 0; ho[k].p2 := 0;
		ho[k].f1 := 400 + 40 * Rnd(); ho[k].f2 := ho[k].f1 * 1.25;
		ho[k].gl := h * l; ho[k].gr := h * r; ho[k].n := 0;
		IF Rnd() < 0.4 THEN ho[k].beeps := 2 ELSE ho[k].beeps := 1 END;
		INC(hornsStarted)
	END StartHorn;

	PROCEDURE StartBird (g: REAL);
		VAR i, k: INTEGER; l, r, a, b: REAL;
	BEGIN
		k := -1;
		FOR i := 0 TO 1 DO IF (k < 0) & ~bi[i].on THEN k := i END END;
		IF k < 0 THEN RETURN END;
		Pan(2 * Rnd() - 1, l, r);
		a := 2300 + 1500 * Rnd(); b := a + (900 + 900 * Rnd()) * (1 - 2 * ENTIER(Rnd() + 0.5));
		bi[k].on := TRUE; bi[k].ph := 0; bi[k].f0 := a; bi[k].f1 := b; bi[k].g := g;
		bi[k].gl := l; bi[k].gr := r; bi[k].n := 0;
		bi[k].len := (2 + SHORT(ENTIER(Rnd() * 2.999))) * BirdSlot;
		INC(birdsStarted)
	END StartBird;

	PROCEDURE Scene* (cx, cy, cz, fx, fz: REAL; IN cars: ARRAY OF Car; n: INTEGER; sunElev, dt: REAL);
	(** Цели на кадр. (cx, cy, cz) — камера (м; cy — высота над землёй, машины на земле), (fx, fz) — единичный взгляд по горизонту (вправо от него — (-fz, fx)),
		cars[0..n-1] — ближайшие машины (первые MaxCars), sunElev — высота солнца, градусы, dt — секунды с прошлого вызова. *)
		VAR i, j, k, near, stopped, pend, npend: INTEGER; dx, dy, dz, d, hd, a, p, l, r, rx, rz, alt, birdK: REAL;
			seen: ARRAY Voices OF BOOLEAN; pending: ARRAY MaxCars OF INTEGER; stoppedIdx: ARRAY MaxCars OF INTEGER;
	BEGIN
		IF n > MaxCars THEN n := MaxCars END;
		IF n > LEN(cars) THEN n := SHORT(LEN(cars)) END;
		IF dt > 0.25 THEN dt := 0.25 ELSIF dt < 0 THEN dt := 0 END;
		day := Smooth01((sunElev + 6) / 16);
		alt := 1 / (1 + cy / 120);
		rx := -fz; rz := fx;
		FOR j := 0 TO Voices - 1 DO seen[j] := FALSE END;
		near := 0; stopped := 0; npend := 0; nearest := 1000; engine := 0;
		FOR i := 0 TO n - 1 DO
			dx := cars[i].x - cx; dz := cars[i].z - cz; dy := cy - 0.7;
			hd := Math.Sqrt(dx * dx + dz * dz); d := Math.Sqrt(hd * hd + dy * dy);
			IF d < nearest THEN nearest := d END;
			IF d < Reach THEN
				INC(near);
				IF (cars[i].v < JamSpeed) & (d < HornDist) THEN stoppedIdx[stopped] := i; INC(stopped) END;
				k := -1;
				FOR j := 0 TO Voices - 1 DO IF (k < 0) & (vo[j].id = cars[i].id) THEN k := j END END;
				IF k >= 0 THEN
					seen[k] := TRUE;
					a := EngineGain(d, cars[i].v, day);
					p := (dx * rx + dz * rz) / (hd + 0.001) * (hd / (hd + 4));
					Pan(p, l, r);
					IF a > engine THEN engine := a END;
					vo[k].tl := a * l; vo[k].tr := a * r; vo[k].ft := 40 + 3.5 * cars[i].v;
					vo[k].ta := 0.5 * cars[i].v / (cars[i].v + 8)
				ELSE pending[npend] := i; INC(npend)
				END
			END
		END;
		(* новые машины — в свободные голоса; голос, ещё не затихший, не отбираем (иначе щелчок) *)
		FOR pend := 0 TO npend - 1 DO
			i := pending[pend]; k := -1;
			FOR j := 0 TO Voices - 1 DO
				IF (k < 0) & ~seen[j] & (~vo[j].on OR (vo[j].gl + vo[j].gr < 0.004)) THEN k := j END
			END;
			IF k >= 0 THEN
				seen[k] := TRUE; vo[k].id := cars[i].id; vo[k].on := TRUE; vo[k].ph := Rnd();
				vo[k].f := 40 + 3.5 * cars[i].v; vo[k].gl := 0; vo[k].gr := 0; vo[k].lp := 0;
				dx := cars[i].x - cx; dz := cars[i].z - cz; dy := cy - 0.7;
				hd := Math.Sqrt(dx * dx + dz * dz); d := Math.Sqrt(hd * hd + dy * dy);
				a := EngineGain(d, cars[i].v, day);
				p := (dx * rx + dz * rz) / (hd + 0.001) * (hd / (hd + 4));
				Pan(p, l, r);
				IF a > engine THEN engine := a END;
				vo[k].tl := a * l; vo[k].tr := a * r; vo[k].ft := vo[k].f; vo[k].ta := 0.5 * cars[i].v / (cars[i].v + 8)
			END
		END;
		voicesOn := 0;
		FOR j := 0 TO Voices - 1 DO
			IF ~seen[j] THEN
				vo[j].tl := 0; vo[j].tr := 0; vo[j].ta := 0;
				IF vo[j].on & (vo[j].gl + vo[j].gr < 0.0008) THEN vo[j].on := FALSE; vo[j].id := -1 END
			END;
			IF vo[j].on THEN INC(voicesOn) END
		END;
		(* гул: от числа машин рядом (12 и больше — полная), тише с высотой и ночью *)
		busy := near / 12.0; IF busy > 1 THEN busy := 1 END;
		humT := (0.05 + 0.13 * busy) * alt * (0.45 + 0.55 * day);
		(* ветер: сильнее с высотой, днём сильнее *)
		a := cy / 400.0; IF a > 1 THEN a := 1 END;
		windT := (0.02 + 0.12 * a) * (0.3 + 0.7 * day);
		(* гудки: пробка рядом, редкое событие *)
		hornIn := hornIn - dt;
		IF (stopped >= JamCars) & (hornIn <= 0) & (Rnd() < dt * 0.12) THEN
			k := stoppedIdx[SHORT(ENTIER(Rnd() * stopped * 0.9999))];
			dx := cars[k].x - cx; dz := cars[k].z - cz; dy := cy - 0.7;
			d := Math.Sqrt(dx * dx + dy * dy + dz * dz);
			StartHorn(dx, dz, d, rx, rz, day); hornIn := 1.5
		END;
		(* птицы: днём и пока камера низко *)
		birdK := (0.25 + 0.75 * day) * (1 - cy / 250);
		IF sunElev < -8 THEN birdK := 0 END;
		IF birdK > 0.1 THEN
			birdIn := birdIn - dt;
			IF birdIn <= 0 THEN StartBird(0.07 * birdK); birdIn := (0.8 + 3.0 * Rnd()) / birdK END
		END
	END Scene;

	PROCEDURE Limit (x: REAL): REAL;
	(* общий лимитер: до 0,5 без искажений, выше — плавно к 1 (производная непрерывна), клиппинга нет *)
		VAR a: REAL;
	BEGIN
		a := ABS(x);
		IF a > 0.5 THEN a := a - 0.5; a := 0.5 + a / (1 + 2 * a); IF x < 0 THEN RETURN -a ELSE RETURN a END
		ELSE RETURN x END
	END Limit;

	PROCEDURE Render* (VAR buf: ARRAY OF SHORTINT; frames: INTEGER);
	(** frames кадров стерео (L, R подряд) в buf[0 .. 2 * frames - 1]. *)
		VAR s, j, i, k, o: INTEGER; l, r, w, n0, n1, e, hn, wn, g, gust, swell, u, env, f, t: REAL;
	BEGIN
		ASSERT(2 * frames <= LEN(buf), 20);
		o := 0;
		FOR s := 0 TO frames - 1 DO
			humG := humG + (humT - humG) * SmoothS; windG := windG + (windT - windG) * SmoothS;
			gustPh := Wrap(gustPh + 0.11 / Rate); swellPh := Wrap(swellPh + 0.05 / Rate);
			gust := 0.55 + 0.45 * SinP(gustPh); swell := 0.85 + 0.15 * SinP(swellPh);
			(* гул и ветер по каналам *)
			FOR i := 0 TO 1 DO
				n0 := Noise(); n1 := Noise();
				hA[i] := hA[i] + (n0 - hA[i]) * 0.02; hB[i] := hB[i] + (n0 - hB[i]) * 0.06;
				wA[i] := wA[i] + (n1 - wA[i]) * 0.04; wB[i] := wB[i] + (n1 - wB[i]) * 0.008;
				hn := (hA[i] * 4.0 + (hB[i] - hA[i]) * 0.5) * humG * swell;
				wn := (wA[i] - wB[i]) * 3.0 * windG * gust;
				IF i = 0 THEN l := hn + wn ELSE r := hn + wn END
			END;
			(* моторы *)
			FOR j := 0 TO Voices - 1 DO
				IF vo[j].on THEN
					vo[j].gl := vo[j].gl + (vo[j].tl - vo[j].gl) * SmoothG;
					vo[j].gr := vo[j].gr + (vo[j].tr - vo[j].gr) * SmoothG;
					vo[j].f := vo[j].f + (vo[j].ft - vo[j].f) * SmoothF;
					vo[j].ph := Wrap(vo[j].ph + vo[j].f / Rate);
					u := vo[j].ph;
					e := 0.5 * SinP(u) + 0.7 * SinP(Wrap(2 * u)) + 0.4 * SinP(Wrap(Wrap(2 * u) + u)) + 0.2 * SinP(Frac(4 * u));
					vo[j].lp := vo[j].lp + (Noise() - vo[j].lp) * 0.04;
					w := e * 0.35 + vo[j].lp * 1.2 * vo[j].ta;
					l := l + w * vo[j].gl; r := r + w * vo[j].gr
				END
			END;
			(* гудки *)
			FOR j := 0 TO 1 DO
				IF ho[j].on THEN
					i := BeepOn + BeepGap; k := ho[j].n DIV i; t := ho[j].n MOD i;
					IF k >= ho[j].beeps THEN ho[j].on := FALSE
					ELSIF t < BeepOn THEN
						ho[j].p1 := Wrap(ho[j].p1 + ho[j].f1 / Rate); ho[j].p2 := Wrap(ho[j].p2 + ho[j].f2 / Rate);
						env := 1;
						IF t < 220 THEN env := t / 220 ELSIF t > BeepOn - 600 THEN env := (BeepOn - t) / 600 END;
						w := 1.4 * (SinP(ho[j].p1) + SinP(ho[j].p2)) * 0.5;
						IF w > 0.8 THEN w := 0.8 ELSIF w < -0.8 THEN w := -0.8 END;
						l := l + w * env * ho[j].gl; r := r + w * env * ho[j].gr
					END;
					INC(ho[j].n)
				END
			END;
			(* птицы *)
			FOR j := 0 TO 1 DO
				IF bi[j].on THEN
					IF bi[j].n >= bi[j].len THEN bi[j].on := FALSE
					ELSE
						k := bi[j].n MOD BirdSlot;
						IF k < BirdOn THEN
							u := k / BirdOn;
							f := bi[j].f0 + (bi[j].f1 - bi[j].f0) * u;
							bi[j].ph := Wrap(bi[j].ph + f / Rate);
							env := 4 * u * (1 - u);
							w := SinP(bi[j].ph) * env * bi[j].g;
							l := l + w * bi[j].gl; r := r + w * bi[j].gr
						END;
						INC(bi[j].n)
					END
				END
			END;
			(* лимитер и 16 бит *)
			l := Limit(l); r := Limit(r);
			buf[o] := SHORT(SHORT(ENTIER(l * 30000 + 0.5))); buf[o + 1] := SHORT(SHORT(ENTIER(r * 30000 + 0.5)));
			INC(o, 2)
		END;
		hornsOn := 0; birdsOn := 0;
		FOR j := 0 TO 1 DO IF ho[j].on THEN INC(hornsOn) END; IF bi[j].on THEN INC(birdsOn) END END
	END Render;

	PROCEDURE VoiceTone* (id: INTEGER): REAL;
	(** Целевой тон мотора машины id, Гц; -1 — голоса у машины нет (для проверок). *)
		VAR j: INTEGER;
	BEGIN
		FOR j := 0 TO Voices - 1 DO IF vo[j].on & (vo[j].id = id) THEN RETURN vo[j].ft END END;
		RETURN -1
	END VoiceTone;

	PROCEDURE Hash* (IN buf: ARRAY OF SHORTINT; count: INTEGER; h: LONGINT): LONGINT;
	(** Хеш первых count отсчётов с продолжением от h (начало — HashInit): многочлен по модулю 2^32, по два байта на
		отсчёт; для юнит-теста. *)
		VAR i, v: INTEGER;
	BEGIN
		FOR i := 0 TO count - 1 DO
			v := buf[i];
			h := (h * 16777619 + v MOD 256) MOD M32;
			h := (h * 16777619 + (v DIV 256) MOD 256) MOD M32
		END;
		RETURN h
	END Hash;

BEGIN
	Reset(1)
END Gl3dAudioSynth.
