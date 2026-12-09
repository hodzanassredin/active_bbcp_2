MODULE Gl3dWin;
(**
	Окно SDL2 с контекстом OpenGL, ввод и время — всё на ОДНОЙ (главной) нити процесса: SDL требует создавать окно и
	качать события на одной нити. Состояние модуля — одно окно. Выделений памяти на кадре нет (Poll, Key, Mouse, Swap, Now).
	Open — контекст core 3.3 (core = TRUE) или совместимости (FALSE: матрицы, свет, immediate-режим GL 1.1).
**)

	IMPORT Console, SYSTEM, Kernel, Sdl := Gl3dSdl, Log, Dl := LinDl, Libc := LinLibc;

	CONST
		EglOpenGlApi = 30A2H; EglWindowBit = 4; EglOpenGlBit = 8; EglNone = 3038H;
		EglSurfaceType = 3033H; EglRenderableType = 3040H; EglRed = 3024H; EglGreen = 3023H; EglBlue = 3022H; EglDepth = 3025H;
		EglNativeVisualId = 302EH; EglDraw = 3059H; EglRead = 305AH;
		pathSdlEgl* = 1; pathEgl* = 2; pathGlx* = 3;	(** пути открытия (Open, PathOf, path) *)
		maxScale = 4;
		EglCtxMajor = 3098H; EglCtxMinor = 30FBH; EglCtxProfile = 30FDH; EglCoreBit = 1;
		SdlSysWmX11 = 2;

	TYPE
		PGetDisplay = PROCEDURE [ccall] (native: SYSTEM.ADDRESS): SYSTEM.ADDRESS;
		PInit = PROCEDURE [ccall] (dpy: SYSTEM.ADDRESS; VAR major, minor: INTEGER): INTEGER;
		PBindApi = PROCEDURE [ccall] (api: INTEGER): INTEGER;
		PChoose = PROCEDURE [ccall] (dpy, attribs, configs: SYSTEM.ADDRESS; size: INTEGER; VAR n: INTEGER): INTEGER;
		PCfgAttrib = PROCEDURE [ccall] (dpy, cfg: SYSTEM.ADDRESS; attr: INTEGER; VAR v: INTEGER): INTEGER;
		PCreateSurface = PROCEDURE [ccall] (dpy, cfg: SYSTEM.ADDRESS; win: LONGINT; attribs: SYSTEM.ADDRESS): SYSTEM.ADDRESS;
		PCreateContext = PROCEDURE [ccall] (dpy, cfg, share, attribs: SYSTEM.ADDRESS): SYSTEM.ADDRESS;
		PMakeCurrent = PROCEDURE [ccall] (dpy, draw, read, ctx: SYSTEM.ADDRESS): INTEGER;
		PSwapBuffers = PROCEDURE [ccall] (dpy, surf: SYSTEM.ADDRESS): INTEGER;
		PSwapInterval = PROCEDURE [ccall] (dpy: SYSTEM.ADDRESS; interval: INTEGER): INTEGER;
		PDestroy = PROCEDURE [ccall] (dpy, obj: SYSTEM.ADDRESS): INTEGER;
		PGetError = PROCEDURE [ccall] (): INTEGER;
		PGetCurrent = PROCEDURE [ccall] (): SYSTEM.ADDRESS;
		PGetCurrentSurface = PROCEDURE [ccall] (which: INTEGER): SYSTEM.ADDRESS;
		PDefaultScreen = PROCEDURE [ccall] (dpy: SYSTEM.ADDRESS): INTEGER;
		PDefaultVisual = PROCEDURE [ccall] (dpy: SYSTEM.ADDRESS; screen: INTEGER): SYSTEM.ADDRESS;
		PVisualId = PROCEDURE [ccall] (visual: SYSTEM.ADDRESS): LONGINT;
		POpenDisplay = PROCEDURE [ccall] (name: SYSTEM.ADDRESS): SYSTEM.ADDRESS;
		PResString = PROCEDURE [ccall] (dpy: SYSTEM.ADDRESS): Libc.PtrSTR;
		PCloseDisplay = PROCEDURE [ccall] (dpy: SYSTEM.ADDRESS): INTEGER;

	VAR
		win: Sdl.Handle; ctx: Sdl.Handle;
		width-, height-: INTEGER;	(* размер поверхности GL в пикселях (SDL_GL_GetDrawableSize) *)
		winWidth-, winHeight-: INTEGER;	(* размер окна в логических пикселях (SDL_GetWindowSize) *)
		scale-: INTEGER;	(* пикселей поверхности на логический пиксель окна: 1, на HiDPI с включённым HiDpi — 2 и больше *)
		highDpi: BOOLEAN;
		eScale: INTEGER;	(* свой EGL с HiDpi: пикселей на логический пиксель (GDK_SCALE, иначе Xft.dpi / 96); иначе 1 *)
		path-: INTEGER;	(** каким путём открыто окно: pathSdlEgl, pathEgl, pathGlx; 0 — не открыто *)
		events-: INTEGER;	(* событий SDL, выбранных Poll (счётчик для журнала) *)
		fullscreen-: BOOLEAN;	(* окно на весь экран (Fullscreen) *)
		quit-: BOOLEAN;	(* закрыто окно, F10 или (escExit) Esc *)
		down: ARRAY 512 OF BOOLEAN;	(* свои нажатия по KEYDOWN/KEYUP: массив SDL_GetKeyboardState не нужен *)
		rightHeld-: BOOLEAN;	(* правая кнопка мыши зажата: на это время мышь захвачена (Poll) *)
		escExit*: BOOLEAN;	(** Esc выходит (по умолчанию TRUE); иначе Esc только отпускает захват мыши *)
		freq: LONGINT;
		ev: Sdl.Event;
		wheel-: INTEGER;	(* прокрутка колеса за этот Poll (SDL_MouseWheelEvent.y: вверх > 0) *)
		error-: ARRAY 400 OF CHAR;	(** причина последнего отказа Open; пусто, если отказа не было *)
		pressed-: INTEGER;
		(* свой EGL (OpenEgl): окно SDL без флага OPENGL, поверхность и контекст EGL — наши *)
		ownEgl: BOOLEAN; eDpy, eSurf, eCtx: SYSTEM.ADDRESS;
		eSwap: PSwapBuffers; eSwapInterval: PSwapInterval; eDestroySurface, eDestroyContext: PDestroy;
		eMakeCurrent: PMakeCurrent; eGetError: PGetError;
		(* контекст EGL окна (свой EGL или SDL+EGL) и чужой контекст нити (GTK4 рисует окно BlackBox своим контекстом EGL на той же
			главной нити): Bind делает текущим наш, Release (в конце Swap) возвращает чужой — иначе рисунок одного уходит в поверхность
			другого, а кэш текущего контекста в GDK и SDL не замечает подмены (ADR 0156) *)
		gDpy, gSurf, gCtx: SYSTEM.ADDRESS; oDpy, oDraw, oRead, oCtx: SYSTEM.ADDRESS; bound: BOOLEAN;
		eCurCtx, eCurDpy: PGetCurrent; eCurSurf: PGetCurrentSurface;
		binds-: INTEGER;	(* сколько раз Bind застал чужой контекст текущим (журнал, тест) *)

	PROCEDURE SdlText (OUT s: ARRAY OF CHAR);
		VAR t: Sdl.Text; i: INTEGER;
	BEGIN
		t := Sdl.GetError(); i := 0;
		IF t # NIL THEN WHILE (i < LEN(s) - 1) & (t[i] # 0X) DO s[i] := t[i]; INC(i) END END;
		s[i] := 0X
	END SdlText;

	PROCEDURE Fail (IN what: ARRAY OF CHAR);
	(* Причина отказа Open — в error, в журнале и в консоли. *)
	BEGIN
		error := "Gl3dWin: "; error := error + what;
		Log.String(error$); Log.Ln; Console.WriteStr(error$); Console.WriteLn
	END Fail;

	PROCEDURE HiDpi* (on: BOOLEAN);
	(** До Open: поверхность GL в физических пикселях (SDL_WINDOW_ALLOW_HIGHDPI). По умолчанию выключено: окно рисуется в логическом
		размере и растягивается композитором. Вьюпорт и проекция идут от width и height, надписи HUD — от scale.
		Свой EGL (X11, где SDL2 HiDPI не знает): масштаб s — ScaleOf(GDK_SCALE, Xft.dpi); окно w*s x h*s пикселей экрана, width и height —
		они же, winWidth и winHeight — логические (DIV s). Смещения мыши (Mouse) — в пикселях экрана. **)
	BEGIN highDpi := on
	END HiDpi;

	PROCEDURE Logical* (pw, ph, s: INTEGER; OUT lw, lh, ls: INTEGER);
	(** Окно своего EGL на X11 (SDL2 там не знает HiDPI): SDL даёт размер окна в пикселях экрана, он же — размер поверхности; логический
		размер — пиксели DIV s, не меньше 1; масштаб ls = s, если окно в логических пикселях не пустое. **)
	BEGIN
		IF s < 1 THEN s := 1 END;
		lw := pw DIV s; lh := ph DIV s;
		IF (lw < 1) OR (lh < 1) THEN s := 1; lw := pw; lh := ph END;
		IF lw < 1 THEN lw := 1 END; IF lh < 1 THEN lh := 1 END;
		ls := s
	END Logical;

	PROCEDURE ScaleOf* (IN gdkScale: ARRAY OF CHAR; xftDpi: INTEGER): INTEGER;
	(** Целый масштаб HiDPI, как у GTK на X11: GDK_SCALE (целое 1..), если задан и годен; иначе Xft.dpi DIV 96; от 1 до 4. **)
		VAR i, v, s: INTEGER;
	BEGIN
		v := 0; i := 0;
		WHILE (i < LEN(gdkScale)) & (gdkScale[i] >= "0") & (gdkScale[i] <= "9") & (v < 1000) DO
			v := v * 10 + ORD(gdkScale[i]) - ORD("0"); INC(i)
		END;
		IF (i = 0) OR (i < LEN(gdkScale)) & (gdkScale[i] # 0X) THEN v := 0 END;
		IF v > 0 THEN s := v ELSE s := xftDpi DIV 96 END;
		IF s < 1 THEN s := 1 ELSIF s > maxScale THEN s := maxScale END;
		RETURN s
	END ScaleOf;

	PROCEDURE XftDpi* (IN res: ARRAY OF SHORTCHAR): INTEGER;
	(** Значение Xft.dpi из строки ресурсов X (XResourceManagerString: строки «имя:\tзначение»), целая часть; нет — 0. **)
		VAR i, j, v: INTEGER; key: ARRAY 9 OF SHORTCHAR; bol: BOOLEAN;
	BEGIN
		key := "Xft.dpi:"; i := 0; bol := TRUE;
		WHILE (i < LEN(res)) & (res[i] # 0X) DO
			IF bol THEN
				j := 0;
				WHILE (j < 8) & (i + j < LEN(res)) & (res[i + j] = key[j]) DO INC(j) END;
				IF j = 8 THEN
					i := i + 8; WHILE (i < LEN(res)) & ((res[i] = " ") OR (res[i] = 9X)) DO INC(i) END;
					v := 0;
					WHILE (i < LEN(res)) & (res[i] >= "0") & (res[i] <= "9") & (v < 100000) DO v := v * 10 + ORD(res[i]) - ORD("0"); INC(i) END;
					RETURN v
				END
			END;
			bol := res[i] = 0AX; INC(i)
		END;
		RETURN 0
	END XftDpi;

	PROCEDURE PathOf* (IN v: ARRAY OF CHAR): SET;
	(** Пути открытия по значению GL3D_PATH: пусто — все три по порядку; sdl-egl, egl (свой EGL), glx — только он; иное — ни одного. **)
	BEGIN
		IF v = "" THEN RETURN {pathSdlEgl, pathEgl, pathGlx}
		ELSIF v = "sdl-egl" THEN RETURN {pathSdlEgl}
		ELSIF v = "egl" THEN RETURN {pathEgl}
		ELSIF v = "glx" THEN RETURN {pathGlx}
		ELSE RETURN {}
		END
	END PathOf;

	PROCEDURE Env (IN name: ARRAY OF SHORTCHAR; OUT v: ARRAY OF CHAR);
		VAR n: ARRAY 32 OF SHORTCHAR; p: Libc.PtrSTR; i: INTEGER;
	BEGIN
		n := name$; p := Libc.getenv(SYSTEM.VAL(Libc.PtrSTR, SYSTEM.ADR(n))); i := 0;
		IF p # NIL THEN WHILE (i < LEN(v) - 1) & (p[i] # 0X) DO v[i] := p[i]; INC(i) END END;
		v[i] := 0X
	END Env;

	PROCEDURE Measure;
		VAR pw, ph: INTEGER;
	BEGIN
		IF ownEgl THEN
			Sdl.GetWindowSize(win, pw, ph); width := pw; height := ph; Logical(pw, ph, eScale, winWidth, winHeight, scale)
		ELSE
			Sdl.GetWindowSize(win, winWidth, winHeight); Sdl.GL_GetDrawableSize(win, width, height);
			IF (winWidth > 0) & (width > winWidth) THEN scale := width DIV winWidth ELSE scale := 1 END
		END
	END Measure;

	PROCEDURE Sym (lib: Dl.HANDLE; IN name: ARRAY OF SHORTCHAR): SYSTEM.ADDRESS;
		VAR n: ARRAY 48 OF SHORTCHAR;
	BEGIN
		n := name$; RETURN Dl.dlsym(lib, SYSTEM.VAL(Dl.PtrSTR, SYSTEM.ADR(n)))
	END Sym;

	PROCEDURE Hex (x: INTEGER; OUT s: ARRAY OF CHAR);
		VAR i, d, v: INTEGER; started: BOOLEAN;
	BEGIN
		s := "0x"; i := 2; started := FALSE;
		FOR d := 7 TO 0 BY -1 DO
			v := ASH(x, -4 * d) MOD 16;
			IF started OR (v # 0) OR (d = 0) THEN
				started := TRUE;
				IF v < 10 THEN s[i] := CHR(ORD("0") + v) ELSE s[i] := CHR(ORD("A") + v - 10) END;
				INC(i)
			END
		END;
		s[i] := 0X
	END Hex;

	PROCEDURE EglFail (IN what: ARRAY OF CHAR; OUT why: ARRAY OF CHAR);
		VAR c: ARRAY 16 OF CHAR;
	BEGIN
		why := what$;
		IF eGetError # NIL THEN Hex(eGetError(), c); why := why + " (EGL " + c + ")" END
	END EglFail;

	PROCEDURE LoadCurrent;
	(* Функции текущего контекста EGL (eglGetCurrent*, eglMakeCurrent); нет libEGL — Bind и Release ничего не делают. *)
		VAR egl: Dl.HANDLE; l1: ARRAY 24 OF SHORTCHAR;
	BEGIN
		IF eCurCtx # NIL THEN RETURN END;
		l1 := "libEGL.so.1"; egl := Dl.dlopen(SYSTEM.VAL(Dl.PtrSTR, SYSTEM.ADR(l1)), Dl.RTLD_LAZY);
		IF egl = 0 THEN RETURN END;
		eCurDpy := SYSTEM.VAL(PGetCurrent, Sym(egl, "eglGetCurrentDisplay"));
		eCurSurf := SYSTEM.VAL(PGetCurrentSurface, Sym(egl, "eglGetCurrentSurface"));
		IF eMakeCurrent = NIL THEN eMakeCurrent := SYSTEM.VAL(PMakeCurrent, Sym(egl, "eglMakeCurrent")) END;
		IF (eCurDpy # NIL) & (eCurSurf # NIL) & (eMakeCurrent # NIL) THEN
			eCurCtx := SYSTEM.VAL(PGetCurrent, Sym(egl, "eglGetCurrentContext"))
		END
	END LoadCurrent;

	PROCEDURE SaveOther;
	(* Запомнить текущий контекст EGL нити, если он не наш (контекст GTK4). *)
		VAR c: SYSTEM.ADDRESS;
	BEGIN
		IF eCurCtx = NIL THEN RETURN END;
		c := eCurCtx();
		IF (c # 0) & (c # gCtx) THEN oCtx := c; oDpy := eCurDpy(); oDraw := eCurSurf(EglDraw); oRead := eCurSurf(EglRead) END
	END SaveOther;

	PROCEDURE Bind*;
	(** До рисования кадра: контекст окна — текущий на нити. Если текущим был чужой (GTK4 в GUI-процессе), он запоминается и вернётся
		в Release. Контекст через GLX (без EGL) не трогается. Выделений нет. **)
		VAR r: INTEGER;
	BEGIN
		IF (gCtx = 0) OR (eCurCtx = NIL) THEN RETURN END;
		IF eCurCtx() # gCtx THEN
			SaveOther; r := eMakeCurrent(gDpy, gSurf, gSurf, gCtx); INC(binds)
		END;
		bound := TRUE
	END Bind;

	PROCEDURE Release*;
	(** После кадра: вернуть чужой контекст, запомненный Bind или Open (GTK4 ждёт свой текущим: GDK помнит его сам и не перепроверяет). **)
		VAR r: INTEGER;
	BEGIN
		IF (oCtx # 0) & (eCurCtx # NIL) THEN r := eMakeCurrent(oDpy, oDraw, oRead, oCtx); oCtx := 0 END;
		bound := FALSE
	END Release;

	PROCEDURE CloseEgl;
		VAR r: INTEGER;
	BEGIN
		IF ownEgl THEN
			IF eDpy # 0 THEN
				IF eCtx # 0 THEN r := eMakeCurrent(eDpy, 0, 0, 0); r := eDestroyContext(eDpy, eCtx) END;
				IF eSurf # 0 THEN r := eDestroySurface(eDpy, eSurf) END
			END;
			eCtx := 0; eSurf := 0; eDpy := 0; ownEgl := FALSE
		END
	END CloseEgl;

	PROCEDURE OpenEgl (IN title: ARRAY OF CHAR; w, h: INTEGER; core, vsync: BOOLEAN; OUT why: ARRAY OF CHAR): BOOLEAN;
	(* Окно SDL без OPENGL (SDL не просит у EGL атрибут EGL_PRESENT_OPAQUE_EXT, который NVIDIA отвергает) и своя поверхность EGL
		на его окне X11: GL-контекст живёт рядом с GTK4 и не использует GLX. Адреса функций GL берёт SDL_GL_GetProcAddress
		(SDL загружает EGL: подсказка FORCE_EGL) — Gl3dGlx не меняется. *)
		VAR r, maj, min, n, i, vid, scr: INTEGER; t, hn, hv: ARRAY 128 OF SHORTCHAR;
			egl, x11: Dl.HANDLE; info: ARRAY 128 OF BYTE; xwin: LONGINT; xdpy, cfg, vis: SYSTEM.ADDRESS;
			cfgs: ARRAY 64 OF SYSTEM.ADDRESS; ca: ARRAY 16 OF INTEGER; xa: ARRAY 8 OF INTEGER; ok: BOOLEAN;
			getDisplay: PGetDisplay; init: PInit; bind: PBindApi; choose: PChoose; attrib: PCfgAttrib;
			createSurface: PCreateSurface; createContext: PCreateContext; defScreen: PDefaultScreen;
			defVisual: PDefaultVisual; visId: PVisualId; l1, l2: ARRAY 24 OF SHORTCHAR;
			openDpy: POpenDisplay; resString: PResString; closeDpy: PCloseDisplay; d: SYSTEM.ADDRESS; rs: Libc.PtrSTR;
			gs: ARRAY 16 OF CHAR; dpi: INTEGER; rb: ARRAY 16384 OF SHORTCHAR;
	BEGIN
		why := ""; ownEgl := FALSE; eDpy := 0; eSurf := 0; eCtx := 0; eGetError := NIL;
		l1 := "libEGL.so.1"; l2 := "libX11.so.6";
		egl := Dl.dlopen(SYSTEM.VAL(Dl.PtrSTR, SYSTEM.ADR(l1)), Dl.RTLD_LAZY);
		x11 := Dl.dlopen(SYSTEM.VAL(Dl.PtrSTR, SYSTEM.ADR(l2)), Dl.RTLD_LAZY);
		IF (egl = 0) OR (x11 = 0) THEN why := "нет libEGL.so.1 или libX11.so.6"; RETURN FALSE END;
		getDisplay := SYSTEM.VAL(PGetDisplay, Sym(egl, "eglGetDisplay")); init := SYSTEM.VAL(PInit, Sym(egl, "eglInitialize"));
		bind := SYSTEM.VAL(PBindApi, Sym(egl, "eglBindAPI")); choose := SYSTEM.VAL(PChoose, Sym(egl, "eglChooseConfig"));
		attrib := SYSTEM.VAL(PCfgAttrib, Sym(egl, "eglGetConfigAttrib"));
		createSurface := SYSTEM.VAL(PCreateSurface, Sym(egl, "eglCreateWindowSurface"));
		createContext := SYSTEM.VAL(PCreateContext, Sym(egl, "eglCreateContext"));
		eMakeCurrent := SYSTEM.VAL(PMakeCurrent, Sym(egl, "eglMakeCurrent")); eSwap := SYSTEM.VAL(PSwapBuffers, Sym(egl, "eglSwapBuffers"));
		eSwapInterval := SYSTEM.VAL(PSwapInterval, Sym(egl, "eglSwapInterval"));
		eDestroySurface := SYSTEM.VAL(PDestroy, Sym(egl, "eglDestroySurface"));
		eDestroyContext := SYSTEM.VAL(PDestroy, Sym(egl, "eglDestroyContext")); eGetError := SYSTEM.VAL(PGetError, Sym(egl, "eglGetError"));
		defScreen := SYSTEM.VAL(PDefaultScreen, Sym(x11, "XDefaultScreen"));
		defVisual := SYSTEM.VAL(PDefaultVisual, Sym(x11, "XDefaultVisual")); visId := SYSTEM.VAL(PVisualId, Sym(x11, "XVisualIDFromVisual"));
		IF (getDisplay = NIL) OR (init = NIL) OR (bind = NIL) OR (choose = NIL) OR (attrib = NIL) OR (createSurface = NIL)
				OR (createContext = NIL) OR (eMakeCurrent = NIL) OR (eSwap = NIL) OR (eSwapInterval = NIL) OR (eDestroySurface = NIL)
				OR (eDestroyContext = NIL) OR (eGetError = NIL) OR (defScreen = NIL) OR (defVisual = NIL) OR (visId = NIL) THEN
			why := "в libEGL/libX11 нет нужных функций"; eGetError := NIL; RETURN FALSE
		END;
		eScale := 1;
		IF highDpi THEN	(* масштаб — до окна: окно сразу в пикселях экрана *)
			openDpy := SYSTEM.VAL(POpenDisplay, Sym(x11, "XOpenDisplay")); resString := SYSTEM.VAL(PResString, Sym(x11, "XResourceManagerString"));
			closeDpy := SYSTEM.VAL(PCloseDisplay, Sym(x11, "XCloseDisplay"));
			dpi := 0;
			IF (openDpy # NIL) & (resString # NIL) & (closeDpy # NIL) THEN
				d := openDpy(0);
				IF d # 0 THEN rs := resString(d); IF rs # NIL THEN
					i := 0; WHILE (i < LEN(rb) - 1) & (rs[i] # 0X) DO rb[i] := rs[i]; INC(i) END; rb[i] := 0X; dpi := XftDpi(rb)
				END; r := closeDpy(d) END
			END;
			Env("GDK_SCALE", gs); eScale := ScaleOf(gs, dpi);
			Log.String("Gl3dWin: свой EGL, HiDPI: GDK_SCALE=" + gs + ", Xft.dpi="); Log.Int(dpi); Log.String(", масштаб "); Log.Int(eScale); Log.Ln
		END;
		t := SHORT(title$);
		hn := "SDL_VIDEO_X11_FORCE_EGL"; hv := "1"; r := Sdl.SetHint(hn, hv);
		IF Sdl.Init(Sdl.INIT_VIDEO + Sdl.INIT_EVENTS) # 0 THEN SdlText(why); RETURN FALSE END;
		win := Sdl.CreateWindow(t, Sdl.WINDOWPOS_UNDEFINED, Sdl.WINDOWPOS_UNDEFINED, w * eScale, h * eScale, Sdl.WINDOW_SHOWN);
		IF win = 0 THEN SdlText(why); Sdl.Quit; RETURN FALSE END;
		FOR i := 0 TO 127 DO info[i] := 0 END;
		info[0] := 2;	(* SDL_SysWMinfo.version: major 2 *)
		IF (Sdl.GetWindowWMInfo(win, SYSTEM.ADR(info)) # 1) THEN SdlText(why); Sdl.DestroyWindow(win); win := 0; Sdl.Quit; RETURN FALSE END;
		SYSTEM.GET(SYSTEM.ADR(info) + 4, r);	(* subsystem *)
		SYSTEM.GET(SYSTEM.ADR(info) + 8, xdpy); SYSTEM.GET(SYSTEM.ADR(info) + 16, xwin);	(* info.x11.display, info.x11.window *)
		IF (r # SdlSysWmX11) OR (xdpy = 0) THEN
			why := "окно SDL не X11"; Sdl.DestroyWindow(win); win := 0; Sdl.Quit; RETURN FALSE
		END;
		ok := FALSE;
		eDpy := getDisplay(xdpy);
		IF (eDpy # 0) & (init(eDpy, maj, min) # 0) & (bind(EglOpenGlApi) # 0) THEN
			ca[0] := EglSurfaceType; ca[1] := EglWindowBit; ca[2] := EglRenderableType; ca[3] := EglOpenGlBit;
			ca[4] := EglRed; ca[5] := 8; ca[6] := EglGreen; ca[7] := 8; ca[8] := EglBlue; ca[9] := 8; ca[10] := EglDepth; ca[11] := 24;
			ca[12] := EglNone;
			n := 0;
			IF (choose(eDpy, SYSTEM.ADR(ca), SYSTEM.ADR(cfgs), 64, n) # 0) & (n > 0) THEN
				scr := defScreen(xdpy); vis := defVisual(xdpy, scr); vid := SHORT(visId(vis));
				cfg := 0; i := 0;
				WHILE (i < n) & (cfg = 0) DO
					r := 0;
					IF (attrib(eDpy, cfgs[i], EglNativeVisualId, r) # 0) & (r = vid) THEN cfg := cfgs[i] END;
					INC(i)
				END;
				IF cfg # 0 THEN
					eSurf := createSurface(eDpy, cfg, xwin, 0);
					IF eSurf = 0 THEN EglFail("eglCreateWindowSurface отказал", why)
					ELSE
						IF core THEN
							xa[0] := EglCtxMajor; xa[1] := 3; xa[2] := EglCtxMinor; xa[3] := 3; xa[4] := EglCtxProfile; xa[5] := EglCoreBit;
							xa[6] := EglNone
						ELSE xa[0] := EglNone
						END;
						eCtx := createContext(eDpy, cfg, 0, SYSTEM.ADR(xa));
						IF eCtx = 0 THEN EglFail("eglCreateContext отказал", why)
						ELSIF eMakeCurrent(eDpy, eSurf, eSurf, eCtx) = 0 THEN EglFail("eglMakeCurrent отказал", why)
						ELSE ok := TRUE
						END
					END
				ELSE why := "нет конфигурации EGL под визуал окна"
				END
			ELSE EglFail("eglChooseConfig: подходящих конфигураций нет", why)
			END
		ELSE EglFail("eglInitialize отказал", why)
		END;
		IF ok THEN
			ownEgl := TRUE;
			IF vsync THEN r := eSwapInterval(eDpy, 1) ELSE r := eSwapInterval(eDpy, 0) END;
			IF Sdl.GL_LoadLibrary(0) # 0 THEN SdlText(why); ok := FALSE END
		END;
		IF ~ok THEN
			ownEgl := TRUE; CloseEgl; Sdl.DestroyWindow(win); win := 0; Sdl.Quit; RETURN FALSE
		END;
		RETURN TRUE
	END OpenEgl;

	PROCEDURE TryOpen (IN title: ARRAY OF CHAR; w, h: INTEGER; core, vsync, egl: BOOLEAN; OUT why: ARRAY OF CHAR): BOOLEAN;
	(* Одна попытка средствами SDL: контекст через EGL (egl) или через GLX. Причина отказа — в why; состояние после отказа чистое. *)
		VAR r, flags: INTEGER; t, hn, hv: ARRAY 128 OF SHORTCHAR;
	BEGIN
		why := ""; t := SHORT(title$);
		hn := "SDL_VIDEO_X11_FORCE_EGL";
		IF egl THEN hv := "1" ELSE hv := "0" END;
		r := Sdl.SetHint(hn, hv);
		IF Sdl.Init(Sdl.INIT_VIDEO + Sdl.INIT_EVENTS) # 0 THEN SdlText(why); RETURN FALSE END;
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
		IF win = 0 THEN SdlText(why); Sdl.Quit; RETURN FALSE END;
		ctx := Sdl.GL_CreateContext(win);
		IF ctx = 0 THEN SdlText(why); Sdl.DestroyWindow(win); win := 0; Sdl.Quit; RETURN FALSE END;
		r := Sdl.GL_MakeCurrent(win, ctx);
		IF vsync THEN r := Sdl.GL_SetSwapInterval(1) ELSE r := Sdl.GL_SetSwapInterval(0) END;
		RETURN TRUE
	END TryOpen;

	PROCEDURE Open* (IN title: ARRAY OF CHAR; w, h: INTEGER; core, vsync: BOOLEAN): BOOLEAN;
	(** Окно и контекст OpenGL, три попытки по порядку; причина каждого отказа — в error и в журнале (FALSE — отказали все).
		1. SDL с контекстом через EGL: GTK4 в том же процессе (окно BlackBox) держит свой GLX-контекст, и GLX-контекст SDL там не
		становился текущим (BadAccess). SDL 2.30 просит у поверхности EGL атрибут EGL_PRESENT_OPAQUE_EXT; драйвер NVIDIA 580 на X11
		заявляет расширение, но отвечает EGL_BAD_ATTRIBUTE («Could not create GLES window surface»; проверено 07.12.2026 на
		RTX 5070 Ti + 5060 Ti: выбор устройства ни при чём, EGL с X11 даёт 5070 Ti).
		2. Своя поверхность EGL на окне SDL без OPENGL (OpenEgl): без этого атрибута, тоже рядом с GTK4.
		3. SDL с GLX (подходит вне GUI). Переменная SDL_VIDEO_X11_FORCE_EGL в окружении главнее подсказки. **)
		VAR r: INTEGER; e1, e2, e3: ARRAY 120 OF CHAR; pv: ARRAY 16 OF CHAR; ps: SET;
	BEGIN
		error := ""; ownEgl := FALSE; gCtx := 0; oCtx := 0; bound := FALSE; path := 0; eScale := 1;
		Env("GL3D_PATH", pv); ps := PathOf(pv);	(* GL3D_PATH=sdl-egl|egl|glx — только этот путь (проверка на других картах) *)
		e1 := "не пробовали"; e2 := e1; e3 := e1;
		LoadCurrent; SaveOther;	(* контекст GTK4, если он текущий: вернётся в Release после загрузки сцены *)
		IF (pathSdlEgl IN ps) & TryOpen(title, w, h, core, vsync, TRUE, e1) THEN path := pathSdlEgl
		ELSE
			IF pathSdlEgl IN ps THEN Log.String("Gl3dWin: SDL+EGL отказал: " + e1$); Log.Ln END;
			IF (pathEgl IN ps) & OpenEgl(title, w, h, core, vsync, e2) THEN path := pathEgl
			ELSE
				IF pathEgl IN ps THEN Log.String("Gl3dWin: свой EGL отказал: " + e2$); Log.Ln END;
				IF (pathGlx IN ps) & TryOpen(title, w, h, core, vsync, FALSE, e3) THEN path := pathGlx
				ELSE
					Fail("GL3D_PATH=" + pv + "; SDL+EGL: " + e1 + "; свой EGL: " + e2 + "; GLX: " + e3); RETURN FALSE
				END
			END
		END;
		IF ownEgl THEN gDpy := eDpy; gSurf := eSurf; gCtx := eCtx
		ELSIF eCurCtx # NIL THEN	(* SDL+EGL: контекст и поверхность — те, что SDL сделал текущими; GLX — 0 *)
			gCtx := eCurCtx(); gDpy := eCurDpy(); gSurf := eCurSurf(EglDraw);
			IF (gCtx = oCtx) OR (gDpy = 0) THEN gCtx := 0 END
		END;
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
		Bind; CloseEgl;
		IF ctx # 0 THEN Sdl.GL_DeleteContext(ctx); ctx := 0 END;
		Release; gCtx := 0;
		IF win # 0 THEN Sdl.DestroyWindow(win); win := 0; Sdl.Quit END;
		path := 0
	END Close;

	PROCEDURE IsOpen* (): BOOLEAN;
	BEGIN
		RETURN win # 0
	END IsOpen;

	PROCEDURE Swap*;
	BEGIN
		IF ~bound THEN Bind END;
		IF ownEgl THEN IF eSwap(eDpy, eSurf) = 0 THEN END ELSE Sdl.GL_SwapWindow(win) END;
		Release
	END Swap;

	PROCEDURE Poll*;
	(** Выбрать события; quit — окно закрыто, F10 или (при escExit) Esc; pressed — scancode клавиши, нажатой за этот вызов.
		Состояние клавиш (Key) ведётся по KEYDOWN и KEYUP, при потере фокуса сбрасывается. Правая кнопка мыши: пока зажата,
		мышь захвачена (относительный режим, Mouse даёт смещения); отпустили — мышь свободна. Esc отпускает захват. *)
		VAR type, sc, i, dummy, dummy2: INTEGER; b: BYTE;
	BEGIN
		pressed := 0; wheel := 0;
		IF Kernel.termSignal THEN quit := TRUE END;	(* SIGTERM (ADR 0190): окно закрывается, как по F10 *)
		WHILE Sdl.PollEvent(ev) = 1 DO
			SYSTEM.GET(SYSTEM.ADR(ev), type); INC(events);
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
	scale := 1; eScale := 1
END Gl3dWin.
