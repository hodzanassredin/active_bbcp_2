MODULE Gl3dWin;
(**
	Окно Windows с контекстом OpenGL (WGL), ввод и время — всё на ОДНОЙ нити процесса: очередь сообщений окна принадлежит нити,
	создавшей его. Вариант ModWin (ADR 0127) модуля Gl3d/Mod/Win.cp (Linux, SDL2): тот же интерфейс, вместо SDL2.dll — Win32
	(user32, gdi32, Opengl32). Состояние модуля — одно окно. Выделений памяти на кадре нет (Poll, Key, Mouse, Swap, Now).
	Open — контекст core 3.3 (core = TRUE, wglCreateContextAttribsARB) или совместимости (FALSE: матрицы, свет, GL 1.1).
	Отказ Open (нет окна, формата пикселей, драйвера OpenGL) — FALSE и причина в error и в журнале; под wine без экрана и
	видеокарты окно не создаётся именно так.
	Коды клавиш — SDL_Scancode (константы SC_ в Gl3dSdl), как на Linux: из виртуальных кодов Windows переводятся буквы, цифры, F1-F12,
	Esc, пробел, Enter, Tab, стрелки и Shift. HiDpi на Windows не включает ничего: процесс не объявляет поддержку DPI, окно
	рисуется в логическом размере (scale = 1).
**)

	IMPORT Console, SYSTEM, WinApi, Log;

	CONST
		WGL_CONTEXT_MAJOR_VERSION_ARB = 2091H; WGL_CONTEXT_MINOR_VERSION_ARB = 2092H;
		WGL_CONTEXT_PROFILE_MASK_ARB = 9126H; WGL_CONTEXT_CORE_PROFILE_BIT_ARB = 1;

	TYPE
		PCreateContextAttribs = PROCEDURE [ms64] (dc, share: WinApi.HANDLE; attribs: SYSTEM.ADDRESS): WinApi.HANDLE;
		PSwapInterval = PROCEDURE [ms64] (interval: INTEGER): INTEGER;

	VAR
		hwnd: WinApi.HWND; dc: WinApi.HDC; rc: WinApi.HGLRC;
		classOk: BOOLEAN;
		cls, titleBuf: ARRAY 64 OF CHAR;
		width-, height-: INTEGER;	(* размер поверхности GL в пикселях (клиентская область) *)
		winWidth-, winHeight-: INTEGER;	(* размер окна в логических пикселях: на Windows равен width, height *)
		scale-: INTEGER;	(* на Windows всегда 1 *)
		highDpi: BOOLEAN;
		fullscreen-: BOOLEAN;	(* окно на весь экран (Fullscreen) *)
		quit-: BOOLEAN;	(* закрыто окно, F10 или (escExit) Esc *)
		down: ARRAY 512 OF BOOLEAN;	(* нажатия по WM_KEYDOWN и WM_KEYUP *)
		rightHeld-: BOOLEAN;	(* правая кнопка мыши зажата: на это время мышь захвачена (Poll) *)
		escExit*: BOOLEAN;	(** Esc выходит (по умолчанию TRUE); иначе Esc только отпускает захват мыши *)
		relOn: BOOLEAN; cursorHidden: BOOLEAN;
		freq: LONGINT;
		wheel-: INTEGER;	(* прокрутка колеса за этот Poll (вверх > 0, в щелчках) *)
		pressed-: INTEGER;	(* scancode последней клавиши, нажатой на этом Poll (0 — нет) *)
		error-: ARRAY 200 OF CHAR;	(** причина последнего отказа Open; пусто, если отказа не было *)
		savedRect: WinApi.RECT;
		createAttribs: PCreateContextAttribs; swapInterval: PSwapInterval;

	PROCEDURE IntStr (x: INTEGER; VAR s: ARRAY OF CHAR);
		VAR i, j, y: INTEGER; t: ARRAY 16 OF CHAR;
	BEGIN
		IF x = 0 THEN s := "0"; RETURN END;
		i := 0; j := 0;
		IF x < 0 THEN	(* without -x: MIN(INTEGER) has no positive pair; the lowest digit goes first *)
			s[0] := "-"; i := 1; y := x MOD 10; x := x DIV 10;
			IF y # 0 THEN y := 10 - y; INC(x) END;
			t[0] := CHR(ORD("0") + y); j := 1; x := -x
		END;
		WHILE x > 0 DO t[j] := CHR(ORD("0") + x MOD 10); x := x DIV 10; INC(j) END;
		WHILE j > 0 DO DEC(j); s[i] := t[j]; INC(i) END;
		s[i] := 0X
	END IntStr;

	PROCEDURE Fail (IN what: ARRAY OF CHAR; code: INTEGER);
		VAR n: ARRAY 16 OF CHAR;
	BEGIN
		error := "Gl3dWin: "; error := error + what;
		IF code # 0 THEN
			IntStr(code, n); error := error + " (код " + n + ")"
		END;
		Log.String(error$); Log.Ln; Console.WriteStr(error$); Console.WriteLn
	END Fail;

	PROCEDURE HiDpi* (on: BOOLEAN);
	(** До Open: на Windows ничего не меняет (окно в логическом размере, scale = 1); принято ради общего интерфейса. **)
	BEGIN highDpi := on
	END HiDpi;

	PROCEDURE Measure;
		VAR r: WinApi.RECT; res: INTEGER;
	BEGIN
		IF hwnd # 0 THEN
			res := WinApi.GetClientRect(hwnd, r);
			width := r.right - r.left; height := r.bottom - r.top
		END;
		winWidth := width; winHeight := height; scale := 1
	END Measure;

	PROCEDURE ClearKeys;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 511 DO down[i] := FALSE END
	END ClearKeys;

	PROCEDURE ReleaseMouse;
		VAR r: INTEGER;
	BEGIN
		relOn := FALSE; rightHeld := FALSE;
		IF cursorHidden THEN r := WinApi.ShowCursor(1); cursorHidden := FALSE END
	END ReleaseMouse;

	PROCEDURE Center (OUT x, y: INTEGER);
		VAR r: WinApi.RECT; res: INTEGER;
	BEGIN
		res := WinApi.GetWindowRect(hwnd, r);
		x := (r.left + r.right) DIV 2; y := (r.top + r.bottom) DIV 2
	END Center;

	PROCEDURE Relative* (on: BOOLEAN);
		VAR r, x, y: INTEGER;
	BEGIN
		IF hwnd = 0 THEN RETURN END;
		IF on & ~relOn THEN
			relOn := TRUE;
			IF ~cursorHidden THEN r := WinApi.ShowCursor(0); cursorHidden := TRUE END;
			Center(x, y); r := WinApi.SetCursorPos(x, y)
		ELSIF ~on & relOn THEN ReleaseMouse
		END
	END Relative;

	PROCEDURE [ms64] WndProc (w: WinApi.HWND; msg: INTEGER; wp: WinApi.WPARAM; lp: WinApi.LPARAM): WinApi.LRESULT;
	BEGIN
		IF msg = WinApi.WM_CLOSE THEN quit := TRUE; RETURN 0
		ELSIF msg = WinApi.WM_KILLFOCUS THEN ClearKeys; ReleaseMouse
		END;
		RETURN WinApi.DefWindowProcW(w, msg, wp, lp)
	END WndProc;

	PROCEDURE Scancode* (vk, lp: INTEGER): INTEGER;
	(** Виртуальный код Windows (vk; lp — lParam сообщения, для левого и правого Shift) -> SDL_Scancode; 0 — не переводится. *)
	BEGIN
		IF (vk >= 65) & (vk <= 90) THEN RETURN vk - 65 + 4
		ELSIF (vk >= 49) & (vk <= 57) THEN RETURN vk - 49 + 30
		ELSIF vk = 48 THEN RETURN 39
		ELSIF (vk >= 112) & (vk <= 123) THEN RETURN vk - 112 + 58
		ELSIF vk = 27 THEN RETURN 41
		ELSIF vk = 32 THEN RETURN 44
		ELSIF vk = 13 THEN RETURN 40
		ELSIF vk = 9 THEN RETURN 43
		ELSIF vk = 8 THEN RETURN 42
		ELSIF vk = 37 THEN RETURN 80
		ELSIF vk = 38 THEN RETURN 82
		ELSIF vk = 39 THEN RETURN 79
		ELSIF vk = 40 THEN RETURN 81
		ELSIF vk = 160 THEN RETURN 225
		ELSIF vk = 161 THEN RETURN 229
		ELSIF vk = 16 THEN
			IF (lp DIV 10000H) MOD 100H = 36H THEN RETURN 229 ELSE RETURN 225 END
		END;
		RETURN 0
	END Scancode;

	PROCEDURE Proc (IN name: ARRAY OF SHORTCHAR): SYSTEM.ADDRESS;
		VAR r: WinApi.ROC;
	BEGIN
		r := WinApi.wglGetProcAddress(SYSTEM.VAL(WinApi.PtrSTR, SYSTEM.ADR(name)));
		RETURN SYSTEM.VAL(SYSTEM.ADDRESS, r)
	END Proc;

	PROCEDURE Destroy;
		VAR r: INTEGER;
	BEGIN
		r := WinApi.wglMakeCurrent(0, 0);
		IF rc # 0 THEN r := WinApi.wglDeleteContext(rc); rc := 0 END;
		IF dc # 0 THEN r := WinApi.ReleaseDC(hwnd, dc); dc := 0 END;
		IF hwnd # 0 THEN r := WinApi.DestroyWindow(hwnd); hwnd := 0 END
	END Destroy;

	PROCEDURE Open* (IN title: ARRAY OF CHAR; w, h: INTEGER; core, vsync: BOOLEAN): BOOLEAN;
		VAR wc: WinApi.WNDCLASSEXW; pfd: WinApi.PIXELFORMATDESCRIPTOR; rect: WinApi.RECT;
			r, pf, code: INTEGER; cur: WinApi.HGLRC; a: SYSTEM.ADDRESS; at: ARRAY 8 OF INTEGER;
	BEGIN
		error := "";
		IF hwnd # 0 THEN Fail("окно уже открыто", 0); RETURN FALSE END;
		titleBuf := title$;
		IF ~classOk THEN
			cls := "Gl3dWin";
			wc.cbSize := SIZE(WinApi.WNDCLASSEXW); wc.style := WinApi.CS_OWNDC; wc.lpfnWndProc := WndProc;
			wc.cbClsExtra := 0; wc.cbWndExtra := 0; wc.hInstance := WinApi.GetModuleHandleW(0);
			wc.hIcon := 0; wc.hCursor := WinApi.LoadCursorW(0, SYSTEM.VAL(WinApi.PtrWSTR, WinApi.IDC_ARROW));
			wc.hbrBackground := 0; wc.lpszMenuName := NIL; wc.lpszClassName := SYSTEM.VAL(WinApi.PtrWSTR, SYSTEM.ADR(cls));
			wc.hIconSm := 0;
			IF WinApi.RegisterClassExW(wc) = 0 THEN Fail("RegisterClassExW", WinApi.GetLastError()); RETURN FALSE END;
			classOk := TRUE
		END;
		rect.left := 0; rect.top := 0; rect.right := w; rect.bottom := h;
		r := WinApi.AdjustWindowRect(rect, WinApi.WS_OVERLAPPEDWINDOW, 0);
		hwnd := WinApi.CreateWindowExW({}, SYSTEM.VAL(WinApi.PtrWSTR, SYSTEM.ADR(cls)), SYSTEM.VAL(WinApi.PtrWSTR, SYSTEM.ADR(titleBuf)),
			WinApi.WS_OVERLAPPEDWINDOW + WinApi.WS_CLIPSIBLINGS + WinApi.WS_CLIPCHILDREN, WinApi.CW_USEDEFAULT, WinApi.CW_USEDEFAULT,
			rect.right - rect.left, rect.bottom - rect.top, 0, 0, WinApi.GetModuleHandleW(0), 0);
		IF hwnd = 0 THEN Fail("CreateWindowExW: окна нет (нет экрана?)", WinApi.GetLastError()); RETURN FALSE END;
		dc := WinApi.GetDC(hwnd);
		IF dc = 0 THEN code := WinApi.GetLastError(); Destroy; Fail("GetDC", code); RETURN FALSE END;
		pfd.nSize := SHORT(SIZE(WinApi.PIXELFORMATDESCRIPTOR)); pfd.nVersion := 1;
		pfd.dwFlags := WinApi.PFD_DRAW_TO_WINDOW + WinApi.PFD_SUPPORT_OPENGL + WinApi.PFD_DOUBLEBUFFER;
		pfd.iPixelType := 0X; pfd.cColorBits := 20X; pfd.cAlphaBits := 8X; pfd.cDepthBits := 18X; pfd.cStencilBits := 0X;
		pfd.iLayerType := 0X;
		pf := WinApi.ChoosePixelFormat(dc, pfd);
		IF pf = 0 THEN code := WinApi.GetLastError(); Destroy; Fail("ChoosePixelFormat: нет формата пикселей RGBA, 24 бита глубины", code); RETURN FALSE END;
		IF WinApi.SetPixelFormat(dc, pf, pfd) = 0 THEN code := WinApi.GetLastError(); Destroy; Fail("SetPixelFormat", code); RETURN FALSE END;
		rc := WinApi.wglCreateContext(dc);
		IF rc = 0 THEN code := WinApi.GetLastError(); Destroy; Fail("wglCreateContext: нет драйвера OpenGL или видеокарты", code); RETURN FALSE END;
		IF WinApi.wglMakeCurrent(dc, rc) = 0 THEN code := WinApi.GetLastError(); Destroy; Fail("wglMakeCurrent", code); RETURN FALSE END;
		IF core THEN
			a := Proc("wglCreateContextAttribsARB");
			IF a = 0 THEN Destroy; Fail("нет wglCreateContextAttribsARB: контекст core 3.3 не создать", 0); RETURN FALSE END;
			createAttribs := SYSTEM.VAL(PCreateContextAttribs, a);
			at[0] := WGL_CONTEXT_MAJOR_VERSION_ARB; at[1] := 3; at[2] := WGL_CONTEXT_MINOR_VERSION_ARB; at[3] := 3;
			at[4] := WGL_CONTEXT_PROFILE_MASK_ARB; at[5] := WGL_CONTEXT_CORE_PROFILE_BIT_ARB; at[6] := 0;
			cur := createAttribs(dc, 0, SYSTEM.ADR(at));
			IF cur = 0 THEN code := WinApi.GetLastError(); Destroy; Fail("wglCreateContextAttribsARB: core 3.3 не создан", code); RETURN FALSE END;
			r := WinApi.wglMakeCurrent(0, 0); r := WinApi.wglDeleteContext(rc); rc := cur;
			IF WinApi.wglMakeCurrent(dc, rc) = 0 THEN code := WinApi.GetLastError(); Destroy; Fail("wglMakeCurrent (core)", code); RETURN FALSE END
		END;
		a := Proc("wglSwapIntervalEXT");
		IF a # 0 THEN
			swapInterval := SYSTEM.VAL(PSwapInterval, a);
			IF vsync THEN r := swapInterval(1) ELSE r := swapInterval(0) END
		END;
		Measure;
		r := WinApi.ShowWindow(hwnd, WinApi.SW_SHOW); r := WinApi.SetForegroundWindow(hwnd);
		ClearKeys; rightHeld := FALSE; relOn := FALSE; cursorHidden := FALSE;
		quit := FALSE; escExit := TRUE; fullscreen := FALSE;
		RETURN TRUE
	END Open;

	PROCEDURE Fullscreen* (on: BOOLEAN);
	(** Окно на весь экран (без рамки, размер рабочего стола) или обратно в окно; width и height обновляются сразу. **)
		VAR r: INTEGER;
	BEGIN
		IF hwnd = 0 THEN RETURN END;
		IF on & ~fullscreen THEN
			r := WinApi.GetWindowRect(hwnd, savedRect);
			r := WinApi.SetWindowLongW(hwnd, WinApi.GWL_STYLE, SYSTEM.VAL(INTEGER, WinApi.WS_POPUP + WinApi.WS_VISIBLE));
			r := WinApi.SetWindowPos(hwnd, WinApi.HWND_TOP, 0, 0, WinApi.GetSystemMetrics(0), WinApi.GetSystemMetrics(1),
				WinApi.SWP_FRAMECHANGED);
			fullscreen := TRUE
		ELSIF ~on & fullscreen THEN
			r := WinApi.SetWindowLongW(hwnd, WinApi.GWL_STYLE, SYSTEM.VAL(INTEGER, WinApi.WS_OVERLAPPEDWINDOW + WinApi.WS_VISIBLE));
			r := WinApi.SetWindowPos(hwnd, WinApi.HWND_TOP, savedRect.left, savedRect.top, savedRect.right - savedRect.left,
				savedRect.bottom - savedRect.top, WinApi.SWP_FRAMECHANGED);
			fullscreen := FALSE
		END;
		Measure
	END Fullscreen;

	PROCEDURE Close*;
	BEGIN
		ReleaseMouse; Destroy
	END Close;

	PROCEDURE IsOpen* (): BOOLEAN;
	BEGIN
		RETURN hwnd # 0
	END IsOpen;

	PROCEDURE Bind*;
	(** Как в Linux (ADR 0156): контекст окна — текущий перед кадром. Окно WGL здесь одно на нить, чужого контекста нет: ничего. **)
	BEGIN
	END Bind;

	PROCEDURE Release*;
	(** Пара Bind: вернуть чужой контекст. В Windows — ничего. **)
	BEGIN
	END Release;

	PROCEDURE Swap*;
		VAR r: INTEGER;
	BEGIN
		IF dc # 0 THEN r := WinApi.SwapBuffers(dc) END
	END Swap;

	PROCEDURE Poll*;
	(** Выбрать сообщения окна; quit — окно закрыто, F10 или (при escExit) Esc; pressed — scancode клавиши, нажатой за этот
		вызов. Состояние клавиш (Key) ведётся по KEYDOWN и KEYUP, при потере фокуса сбрасывается. Правая кнопка мыши: пока
		зажата, мышь захвачена (Mouse даёт смещения, курсор скрыт); отпустили — мышь свободна. Esc отпускает захват. *)
		VAR msg: WinApi.MSG; sc, i, d, vk, lp: INTEGER; x: LONGINT;
	BEGIN
		pressed := 0; wheel := 0;
		IF hwnd = 0 THEN RETURN END;
		WHILE (hwnd # 0) & (WinApi.PeekMessageW(msg, hwnd, 0, 0, WinApi.PM_REMOVE) # 0) DO
			IF (msg.message = WinApi.WM_KEYDOWN) OR (msg.message = WinApi.WM_SYSKEYDOWN) THEN
				SYSTEM.GET(SYSTEM.ADR(msg.wParam), vk); SYSTEM.GET(SYSTEM.ADR(msg.lParam), lp);
				sc := Scancode(vk, lp);
				IF (sc > 0) & (sc < 512) THEN down[sc] := TRUE END;
				IF sc = 67 THEN quit := TRUE	(* F10 *)
				ELSIF sc = 41 THEN
					IF escExit THEN quit := TRUE ELSE ReleaseMouse END
				ELSIF sc > 0 THEN pressed := sc
				END
			ELSIF (msg.message = WinApi.WM_KEYUP) OR (msg.message = WinApi.WM_SYSKEYUP) THEN
				SYSTEM.GET(SYSTEM.ADR(msg.wParam), vk); SYSTEM.GET(SYSTEM.ADR(msg.lParam), lp);
				sc := Scancode(vk, lp);
				IF (sc > 0) & (sc < 512) THEN down[sc] := FALSE END
			ELSIF msg.message = WinApi.WM_MOUSEWHEEL THEN
				x := SYSTEM.VAL(LONGINT, msg.wParam); d := SHORT((x DIV 10000H) MOD 10000H);
				IF d >= 8000H THEN d := d - 10000H END;
				INC(wheel, d DIV 120)
			ELSIF msg.message = WinApi.WM_RBUTTONDOWN THEN rightHeld := TRUE; Relative(TRUE)
			ELSIF msg.message = WinApi.WM_RBUTTONUP THEN ReleaseMouse
			ELSE
				i := WinApi.TranslateMessage(msg); x := SYSTEM.VAL(LONGINT, WinApi.DispatchMessageW(msg))
			END
		END;
		Measure
	END Poll;

	PROCEDURE Key* (scancode: INTEGER): BOOLEAN;
	BEGIN
		RETURN (scancode >= 0) & (scancode < 512) & down[scancode]
	END Key;

	PROCEDURE Mouse* (OUT dx, dy: INTEGER; OUT buttons: INTEGER);
	(** Смещение мыши с прошлого вызова (в режиме Relative) и маска кнопок (1 — левая, 4 — правая, как у SDL). *)
		VAR p: WinApi.POINT; cx, cy, r: INTEGER;
	BEGIN
		dx := 0; dy := 0; buttons := 0;
		IF hwnd = 0 THEN RETURN END;
		IF relOn THEN
			Center(cx, cy);
			IF WinApi.GetCursorPos(p) # 0 THEN dx := p.x - cx; dy := p.y - cy END;
			r := WinApi.SetCursorPos(cx, cy)
		END;
		IF ODD(WinApi.GetAsyncKeyState(WinApi.VK_LBUTTON) DIV 8000H) THEN buttons := 1 END;
		IF ODD(WinApi.GetAsyncKeyState(WinApi.VK_RBUTTON) DIV 8000H) THEN buttons := buttons + 4 END
	END Mouse;

	PROCEDURE Ticks* (): LONGINT;
	(** Счётчик высокого разрешения. *)
		VAR t: LONGINT; r: INTEGER;
	BEGIN
		r := WinApi.QueryPerformanceCounter(t); RETURN t
	END Ticks;

	PROCEDURE Ms* (ticks: LONGINT): REAL;
	(** Длительность ticks в миллисекундах. *)
	BEGIN
		RETURN 1000.0 * ticks / freq
	END Ms;

	PROCEDURE Delay* (ms: INTEGER);
	BEGIN
		WinApi.Sleep(ms)
	END Delay;

BEGIN
	scale := 1; freq := 1;
	IF WinApi.QueryPerformanceFrequency(freq) = 0 THEN freq := 1 END
END Gl3dWin.
