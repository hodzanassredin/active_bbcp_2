MODULE Gl3dAudio;
(**
	Звук 3D-окна города, Windows x64, вариант ModWin (ADR 0127) модуля Gl3d/Mod/Audio.cp (Linux, SDL2): тот же интерфейс и тот же
	расчёт (Gl3dAudioSynth — всё синтезом, без файлов), устройство — waveOut (winmm.dll, MME). Обратного вызова нет: нить
	winmm не входит в код Component Pascal; кадр окна сам доливает очередь до 150 мс вперёд — по буферам: восемь заголовков
	WAVEHDR по 1024 кадра (22050 Гц, стерео, 16 бит, 46 мс), свободным считается заголовок, у которого устройство выставило
	WHDR_DONE (или который ещё не отправляли). Без устройства (нет звуковой карты, wine без звука) Init возвращает FALSE, причина
	в error и в журнале; остальные процедуры ничего не делают.

	  Init     — открыть устройство; FALSE — звука не будет, причина в error.
	  Update   — на каждом кадре: камера (x, y, z и единичный взгляд (fx, fz) по горизонту), ближайшие машины IN-массивом
	             (от ближней; id постоянный, скорость м/с), высота солнца (градусы, ObxSun) и dt кадра.
	  Toggle   — выключить или включить звук (в окне — клавиша N); выключенный звук очередь не пополняет.
	  Close    — закрыть устройство.
	Выделений из кучи нет: буферы и заголовки — глобалы модуля.
**)

	IMPORT SYSTEM, WinApi, MM := WinMM, Log, Syn := Gl3dAudioSynth;

	CONST
		Frame = 4;	(* байт на кадр: два канала по 16 бит *)
		AheadFrames = 3308;	(* 150 мс: запас на долгий кадр окна, чтобы очередь не пустела (треск от недогрузки) *)
		MaxChunk = 1024;
		NBuf = 8;

	TYPE
		Car* = Syn.Car;

	VAR
		dev: WinApi.HANDLE;	(* HWAVEOUT; 0 — устройства нет *)
		muted-: BOOLEAN;
		error-: ARRAY 160 OF CHAR;	(** причина последнего отказа Init; пусто, если отказа не было *)
		hdr: ARRAY NBuf OF MM.WAVEHDR;
		bufs: ARRAY NBuf OF ARRAY 2 * MaxChunk OF SHORTINT;
		used: ARRAY NBuf OF BOOLEAN;	(* заголовок подготовлен (waveOutPrepareHeader) *)
		next: INTEGER;	(* с какого заголовка искать свободный *)

	PROCEDURE Active* (): BOOLEAN;
	(** Устройство открыто. *)
	BEGIN
		RETURN dev # 0
	END Active;

	PROCEDURE Nearest* (): REAL;
	(** Расстояние до ближайшей машины последнего Update, м (для строки HUD). *)
	BEGIN
		RETURN Syn.nearest
	END Nearest;

	PROCEDURE Engine* (): REAL;
	(** Наибольшая цель громкости мотора последнего Update, 0..1 (для строки HUD). *)
	BEGIN
		RETURN Syn.engine
	END Engine;

	PROCEDURE Pending (i: INTEGER): BOOLEAN;
	(* заголовок i стоит в очереди устройства (отправлен и не доигран) *)
	BEGIN
		RETURN used[i] & ~(0 IN hdr[i].dwFlags) & (hdr[i].dwBufferLength > 0)	(* бит 0 — WHDR_DONE *)
	END Pending;

	PROCEDURE QueuedFrames (): INTEGER;
		VAR i, n: INTEGER;
	BEGIN
		n := 0;
		FOR i := 0 TO NBuf - 1 DO
			IF Pending(i) THEN INC(n, hdr[i].dwBufferLength DIV Frame) END
		END;
		RETURN n
	END QueuedFrames;

	PROCEDURE Fail (IN what: ARRAY OF CHAR; code: INTEGER);
		VAR n: ARRAY 16 OF CHAR; i, j: INTEGER; t: ARRAY 16 OF CHAR;
	BEGIN
		error := "Gl3dAudio: "; error := error + what;
		IF code # 0 THEN
			j := 0; WHILE code > 0 DO t[j] := CHR(ORD("0") + code MOD 10); code := code DIV 10; INC(j) END;
			i := 0; WHILE j > 0 DO DEC(j); n[i] := t[j]; INC(i) END; n[i] := 0X;
			error := error + " (код MMRESULT " + n + ")"
		END;
		Log.String(error$); Log.Ln
	END Fail;

	PROCEDURE Init* (): BOOLEAN;
		VAR fmt: MM.WAVEFORMATEX; r, i: INTEGER;
	BEGIN
		IF dev # 0 THEN RETURN TRUE END;
		error := "";
		IF MM.waveOutGetNumDevs() = 0 THEN Fail("нет устройства вывода звука (waveOutGetNumDevs = 0)", 0); RETURN FALSE END;
		fmt.wFormatTag := MM.WAVE_FORMAT_PCM; fmt.nChannels := 2; fmt.nSamplesPerSec := Syn.Rate;
		fmt.wBitsPerSample := 16; fmt.nBlockAlign := 4; fmt.nAvgBytesPerSec := Syn.Rate * Frame; fmt.cbSize := 0;
		r := MM.waveOutOpen(dev, MM.WAVE_MAPPER, fmt, 0, 0, MM.CALLBACK_NULL);
		IF r # MM.MMSYSERR_NOERROR THEN dev := 0; Fail("waveOutOpen: устройство не открылось", r); RETURN FALSE END;
		FOR i := 0 TO NBuf - 1 DO used[i] := FALSE; hdr[i].dwBufferLength := 0; hdr[i].dwFlags := {} END;
		next := 0;
		Syn.Reset(20261202); muted := FALSE;
		RETURN TRUE
	END Init;

	PROCEDURE Close*;
		VAR i, r: INTEGER;
	BEGIN
		IF dev # 0 THEN
			r := MM.waveOutReset(dev);	(* возвращает все буферы устройства с DONE *)
			FOR i := 0 TO NBuf - 1 DO
				IF used[i] THEN r := MM.waveOutUnprepareHeader(dev, hdr[i], SIZE(MM.WAVEHDR)); used[i] := FALSE END
			END;
			r := MM.waveOutClose(dev); dev := 0
		END
	END Close;

	PROCEDURE Toggle*;
		VAR r: INTEGER;
	BEGIN
		muted := ~muted;
		IF muted & (dev # 0) THEN r := MM.waveOutReset(dev) END	(* очередь сброшена: выключенный звук умолкает сразу *)
	END Toggle;

	PROCEDURE Free (): INTEGER;
	(* свободный заголовок или -1 *)
		VAR k, i: INTEGER;
	BEGIN
		FOR k := 0 TO NBuf - 1 DO
			i := (next + k) MOD NBuf;
			IF ~Pending(i) THEN RETURN i END
		END;
		RETURN -1
	END Free;

	PROCEDURE Send (i, frames: INTEGER): BOOLEAN;
		VAR r: INTEGER;
	BEGIN
		IF used[i] THEN r := MM.waveOutUnprepareHeader(dev, hdr[i], SIZE(MM.WAVEHDR)); used[i] := FALSE END;
		hdr[i].lpData := SYSTEM.VAL(WinApi.PtrSTR, SYSTEM.ADR(bufs[i, 0]));
		hdr[i].dwBufferLength := frames * Frame; hdr[i].dwBytesRecorded := 0; hdr[i].dwUser := 0;
		hdr[i].dwFlags := {}; hdr[i].dwLoops := 0; hdr[i].lpNext := NIL; hdr[i].reserved := 0;
		r := MM.waveOutPrepareHeader(dev, hdr[i], SIZE(MM.WAVEHDR));
		IF r # MM.MMSYSERR_NOERROR THEN RETURN FALSE END;
		used[i] := TRUE;
		r := MM.waveOutWrite(dev, hdr[i], SIZE(MM.WAVEHDR));
		IF r # MM.MMSYSERR_NOERROR THEN hdr[i].dwBufferLength := 0; RETURN FALSE END;
		RETURN TRUE
	END Send;

	PROCEDURE Update* (cx, cy, cz, fx, fz: REAL; IN cars: ARRAY OF Car; n: INTEGER; sunElev, dt: REAL);
		VAR need, f, i: INTEGER;
	BEGIN
		IF (dev = 0) OR muted THEN RETURN END;
		Syn.Scene(cx, cy, cz, fx, fz, cars, n, sunElev, dt);
		need := AheadFrames - QueuedFrames();
		WHILE need > 0 DO
			i := Free();
			IF i < 0 THEN RETURN END;
			f := need; IF f > MaxChunk THEN f := MaxChunk END;
			Syn.Render(bufs[i], f);
			IF ~Send(i, f) THEN RETURN END;
			next := (i + 1) MOD NBuf;
			DEC(need, f)
		END
	END Update;

	PROCEDURE Queued* (): INTEGER;
	(** Кадров в очереди устройства (для проверки и HUD); 0 — устройства нет. *)
	BEGIN
		IF dev = 0 THEN RETURN 0 END;
		RETURN QueuedFrames()
	END Queued;

	PROCEDURE Demo*;
	(** Звук без окна (Gl3dAudio.Demo, 20 с, реальное время): 0–5 с утро, тихая улица и птицы; 5–10 с машина проезжает слева
		направо; 10–15 с пробка и гудки; 15–20 с та же улица ночью. Для проверки на слух. *)
		VAR cars: ARRAY 6 OF Car; t0, t1: INTEGER; t, dt, last, u: REAL; i: INTEGER;
	BEGIN
		IF ~Init() THEN RETURN END;
		t0 := WinApi.GetTickCount(); last := 0;
		LOOP
			t := (WinApi.GetTickCount() - t0) / 1000.0;
			IF t >= 20 THEN EXIT END;
			dt := t - last; last := t;
			FOR i := 0 TO 5 DO cars[i].id := 0; cars[i].x := 0; cars[i].z := 0; cars[i].v := 0 END;
			IF t < 5 THEN
				cars[0].id := 1; cars[0].x := 60; cars[0].z := -80; cars[0].v := 6;
				Update(0, 3, 0, 0, -1, cars, 1, 25, dt)
			ELSIF t < 10 THEN
				u := t - 5;
				cars[0].id := 2; cars[0].x := -80 + 32 * u; cars[0].z := -15; cars[0].v := 16;
				cars[1].id := 3; cars[1].x := 70 - 20 * u; cars[1].z := -40; cars[1].v := 10;
				Update(0, 2, 0, 0, -1, cars, 2, 25, dt)
			ELSIF t < 15 THEN
				FOR i := 0 TO 5 DO
					cars[i].id := 10 + i; cars[i].x := -14 + 5 * i; cars[i].z := -12 - 4 * (i MOD 2); cars[i].v := 0
				END;
				Update(0, 2, 0, 0, -1, cars, 6, 25, dt)
			ELSE
				FOR i := 0 TO 5 DO
					cars[i].id := 10 + i; cars[i].x := -14 + 5 * i; cars[i].z := -12 - 4 * (i MOD 2); cars[i].v := 0
				END;
				Update(0, 2, 0, 0, -1, cars, 6, -20, dt)
			END;
			WinApi.Sleep(16)
		END;
		WinApi.Sleep(200);
		Close
	END Demo;

BEGIN
	dev := 0; muted := FALSE; error := ""
END Gl3dAudio.
