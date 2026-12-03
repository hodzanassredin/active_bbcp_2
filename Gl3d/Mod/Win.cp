MODULE Gl3dWin;
(**
	Окно SDL2 с контекстом OpenGL, ввод и время — всё на ОДНОЙ (главной) нити процесса: SDL требует создавать окно и
	качать события на одной нити. Состояние модуля — одно окно. Выделений памяти на кадре нет (Poll, Key, Mouse, Swap, Now).
	Open — контекст core 3.3 (core = TRUE) или совместимости (FALSE: матрицы, свет, immediate-режим GL 1.1).
**)

	IMPORT Console, SYSTEM, Sdl := Gl3dSdl, Log;

	VAR
		win: Sdl.Handle; ctx: Sdl.Handle;
		width-, height-: INTEGER;	(* размер поверхности GL в пикселях (SDL_GL_GetDrawableSize) *)
		winWidth-, winHeight-: INTEGER;	(* размер окна в логических пикселях (SDL_GetWindowSize) *)
		scale-: INTEGER;	(* пикселей поверхности на логический пиксель окна: 1, на HiDPI с включённым HiDpi — 2 и больше *)
		highDpi: BOOLEAN;
		fullscreen-: BOOLEAN;	(* окно на весь экран (Fullscreen) *)
		quit-: BOOLEAN;	(* закрыто окно, F10 или (escExit) Esc *)
		down: ARRAY 512 OF BOOLEAN;	(* свои нажатия по KEYDOWN/KEYUP: массив SDL_GetKeyboardState не нужен *)
		rightHeld-: BOOLEAN;	(* правая кнопка мыши зажата: на это время мышь захвачена (Poll) *)
		escExit*: BOOLEAN;	(** Esc выходит (по умолчанию TRUE); иначе Esc только отпускает захват мыши *)
		freq: LONGINT;
		ev: Sdl.Event;
		wheel-: INTEGER;	(* прокрутка колеса за этот Poll (SDL_MouseWheelEvent.y: вверх > 0) *)
		pressed-: INTEGER;	(* scancode последней клавиши, нажатой на этом Poll (0 — нет) *)

	PROCEDURE SdlError;
		VAR t: Sdl.Text; s: ARRAY 256 OF CHAR; i: INTEGER;
	BEGIN
		t := Sdl.GetError(); i := 0;
		IF t # NIL THEN WHILE (i < 255) & (t[i] # 0X) DO s[i] := t[i]; INC(i) END END;
		s[i] := 0X; Log.String("SDL: " + s); Log.Ln; Console.WriteStr("SDL: " + s); Console.WriteLn
	END SdlError;

	PROCEDURE HiDpi* (on: BOOLEAN);
	(** До Open: поверхность GL в физических пикселях (SDL_WINDOW_ALLOW_HIGHDPI). По умолчанию выключено: окно рисуется в логическом
		размере и растягивается композитором. Вьюпорт и проекция идут от width и height, надписи HUD — от scale. **)
	BEGIN highDpi := on
	END HiDpi;

	PROCEDURE Measure;
	BEGIN
		Sdl.GL_GetDrawableSize(win, width, height); Sdl.GetWindowSize(win, winWidth, winHeight);
		IF (winWidth > 0) & (width > winWidth) THEN scale := width DIV winWidth ELSE scale := 1 END
	END Measure;

	PROCEDURE Open* (IN title: ARRAY OF CHAR; w, h: INTEGER; core, vsync: BOOLEAN): BOOLEAN;
		VAR r, flags: INTEGER; t, hn, hv: ARRAY 128 OF SHORTCHAR;
	BEGIN
		t := SHORT(title$);
		(* GL-контекст SDL через EGL: GTK4 в том же процессе (окно BlackBox) держит свой GL-контекст, и GLX-контекст SDL не становился текущим
			(BadAccess, «нет окна SDL/OpenGL»). Переменная SDL_VIDEO_X11_FORCE_EGL=0 в окружении отключает (подсказка её не перебивает). *)
		hn := "SDL_VIDEO_X11_FORCE_EGL"; hv := "1"; r := Sdl.SetHint(hn, hv);
		IF Sdl.Init(Sdl.INIT_VIDEO + Sdl.INIT_EVENTS) # 0 THEN SdlError; RETURN FALSE END;
		r := Sdl.GL_SetAttribute(Sdl.GL_DOUBLEBUFFER, 1);
		r := Sdl.GL_SetAttribute(Sdl.GL_DEPTH_SIZE, 24);
		IF core THEN
			r := Sdl.GL_SetAttribute(Sdl.GL_CONTEXT_MAJOR_VERSION, 3);
			r := Sdl.GL_SetAttribute(Sdl.GL_CONTEXT_MINOR_VERSION, 3);
			r := Sdl.GL_SetAttribute(Sdl.GL_CONTEXT_PROFILE_MASK, Sdl.GL_CONTEXT_PROFILE_CORE)
		END;
		flags := Sdl.WINDOW_OPENGL + Sdl.WINDOW_SHOWN;
		IF highDpi THEN flags := flags + Sdl.WINDOW_ALLOW_HIGHDPI END;
		win := Sdl.CreateWindow(t, Sdl.WINDOWPOS_UNDEFINED, Sdl.WINDOWPOS_UNDEFINED, w, h,
			flags);
		IF win = 0 THEN SdlError; Sdl.Quit; RETURN FALSE END;
		ctx := Sdl.GL_CreateContext(win);
		IF ctx = 0 THEN SdlError; Sdl.DestroyWindow(win); win := 0; Sdl.Quit; RETURN FALSE END;
		r := Sdl.GL_MakeCurrent(win, ctx);
		IF vsync THEN r := Sdl.GL_SetSwapInterval(1) ELSE r := Sdl.GL_SetSwapInterval(0) END;
		Measure;
		freq := Sdl.GetPerformanceFrequency();
		Sdl.RaiseWindow(win);
		FOR r := 0 TO 511 DO down[r] := FALSE END; rightHeld := FALSE; r := Sdl.SetRelativeMouseMode(0);
		quit := FALSE; escExit := TRUE; fullscreen := FALSE;
		RETURN TRUE
	END Open;

	PROCEDURE Fullscreen* (on: BOOLEAN);
	(** Окно на весь экран (SDL_WINDOW_FULLSCREEN_DESKTOP: размер рабочего стола, режим не меняется) или обратно в окно; width и height
		обновляются сразу и ещё раз по событию смены размера в Poll — вызывающий строит вьюпорт и проекцию по ним на каждом кадре. **)
		VAR r: INTEGER;
	BEGIN
		IF win = 0 THEN RETURN END;
		IF on THEN r := Sdl.SetWindowFullscreen(win, Sdl.WINDOW_FULLSCREEN_DESKTOP) ELSE r := Sdl.SetWindowFullscreen(win, 0) END;
		IF r = 0 THEN fullscreen := on END;
		Measure
	END Fullscreen;

	PROCEDURE Close*;
	BEGIN
		IF ctx # 0 THEN Sdl.GL_DeleteContext(ctx); ctx := 0 END;
		IF win # 0 THEN Sdl.DestroyWindow(win); win := 0; Sdl.Quit END
	END Close;

	PROCEDURE IsOpen* (): BOOLEAN;
	BEGIN
		RETURN win # 0
	END IsOpen;

	PROCEDURE Swap*;
	BEGIN
		Sdl.GL_SwapWindow(win)
	END Swap;

	PROCEDURE Poll*;
	(** Выбрать события; quit — окно закрыто, F10 или (при escExit) Esc; pressed — scancode клавиши, нажатой за этот вызов.
		Состояние клавиш (Key) ведётся по KEYDOWN и KEYUP, при потере фокуса сбрасывается. Правая кнопка мыши: пока зажата,
		мышь захвачена (относительный режим, Mouse даёт смещения); отпустили — мышь свободна. Esc отпускает захват. *)
		VAR type, sc, i, dummy, dummy2: INTEGER; b: BYTE;
	BEGIN
		pressed := 0; wheel := 0;
		WHILE Sdl.PollEvent(ev) = 1 DO
			SYSTEM.GET(SYSTEM.ADR(ev), type);
			IF type = Sdl.EV_QUIT THEN quit := TRUE
			ELSIF type = Sdl.EV_WHEEL THEN
				SYSTEM.GET(SYSTEM.ADR(ev) + 20, sc); INC(wheel, sc)	(* SDL_MouseWheelEvent.y *)
			ELSIF type = Sdl.EV_KEYDOWN THEN
				SYSTEM.GET(SYSTEM.ADR(ev) + 16, sc);	(* SDL_KeyboardEvent.keysym.scancode *)
				IF (sc >= 0) & (sc < 512) THEN down[sc] := TRUE END;
				IF sc = Sdl.SC_F10 THEN quit := TRUE
				ELSIF sc = Sdl.SC_ESCAPE THEN
					IF escExit THEN quit := TRUE ELSE rightHeld := FALSE; i := Sdl.SetRelativeMouseMode(0) END
				ELSE pressed := sc
				END
			ELSIF type = Sdl.EV_KEYUP THEN
				SYSTEM.GET(SYSTEM.ADR(ev) + 16, sc);
				IF (sc >= 0) & (sc < 512) THEN down[sc] := FALSE END
			ELSIF type = Sdl.EV_MOUSEDOWN THEN
				SYSTEM.GET(SYSTEM.ADR(ev) + 16, b);	(* SDL_MouseButtonEvent.button: 3 — правая *)
				IF b = 3 THEN rightHeld := TRUE; i := Sdl.SetRelativeMouseMode(1); i := Sdl.GetRelativeMouseState(dummy, dummy2) END
			ELSIF type = Sdl.EV_MOUSEUP THEN
				SYSTEM.GET(SYSTEM.ADR(ev) + 16, b);
				IF b = 3 THEN rightHeld := FALSE; i := Sdl.SetRelativeMouseMode(0) END
			ELSIF type = Sdl.EV_WINDOW THEN
				SYSTEM.GET(SYSTEM.ADR(ev) + 12, b);	(* SDL_WindowEvent.event *)
				IF b = Sdl.WIN_SIZE_CHANGED THEN Measure
				ELSIF b = Sdl.WIN_FOCUS_LOST THEN
					FOR i := 0 TO 511 DO down[i] := FALSE END; rightHeld := FALSE; i := Sdl.SetRelativeMouseMode(0)
				END
			END
		END
	END Poll;

	PROCEDURE Key* (scancode: INTEGER): BOOLEAN;
	BEGIN
		RETURN (scancode >= 0) & (scancode < 512) & down[scancode]
	END Key;

	PROCEDURE Mouse* (OUT dx, dy: INTEGER; OUT buttons: INTEGER);
	(** Смещение мыши с прошлого вызова (в режиме Relative) и маска кнопок. *)
	BEGIN
		buttons := Sdl.GetRelativeMouseState(dx, dy)
	END Mouse;

	PROCEDURE Relative* (on: BOOLEAN);
		VAR r: INTEGER;
	BEGIN
		IF on THEN r := Sdl.SetRelativeMouseMode(1) ELSE r := Sdl.SetRelativeMouseMode(0) END
	END Relative;

	PROCEDURE Ticks* (): LONGINT;
	(** Счётчик высокого разрешения. *)
	BEGIN
		RETURN Sdl.GetPerformanceCounter()
	END Ticks;

	PROCEDURE Ms* (ticks: LONGINT): REAL;
	(** Длительность ticks в миллисекундах. *)
	BEGIN
		RETURN 1000.0 * ticks / freq
	END Ms;

	PROCEDURE Delay* (ms: INTEGER);
	BEGIN
		Sdl.Delay(ms)
	END Delay;

BEGIN
	scale := 1
END Gl3dWin.
