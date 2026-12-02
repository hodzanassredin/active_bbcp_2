MODULE Gl3dTraffic;
(**
	3D-вид демо «Машины-акторы на дорогах» (ADR 0071): граф дорог Калуги полосами, машины коробками, светофоры лампами.
	Мир считает ObxTraffic (акторы ActorV); модуль только рисует и ведёт свободную камеру.

	Сцена. Земля и дороги — статический буфер (VBO): каждое направленное ребро — лента вдоль ломаной шириной по числу
	полос (3,2 м на полосу), сдвинутая вправо от оси, поэтому у двусторонней дороги две ленты рядом; цвет по классу.
	Машины, лампы светофоров и «пробковая подсветка» дорог — динамический буфер, который заполняется на кадре в памяти вне
	кучи (Gl3dMem) и заливается BufferSubData; выделений из кучи на кадре нет. Подсветка: участок с машинами перекрашен по
	средней скорости потока к пределу скорости (зелёный — свободно, красный — пробка). Машина красится по своей скорости к
	пределу участка. Чтобы машины были видны с высоты, коробка растёт с расстоянием до камеры (в 1 + d / 200 раз, не больше
	8 раз); ближе 200 м размеры настоящие (4,5 x 1,8 x 1,5 м). Машины дальше 3 км от камеры не рисуются.
	Мировые координаты: X — восток, Y — вверх, Z — на юг (север — минус Z); метры от юго-западного угла карты.

	Камера свободного полёта: WASD — по взгляду и вбок, Space и LShift — вверх и вниз, Q — в четыре раза быстрее,
		курс и наклон, колесо — приближение вдоль взгляда; скорость растёт с высотой. Клавиши 1, 2, 3 — скорость времени (шаг
	мира каждый 4-й, 2-й, каждый кадр: 3,75, 7,5 и 15 модельных секунд на секунду), H — подсветка дорог, Esc — отпустить захват мыши, F10 или закрытие окна — выход.

	Команды (консольная версия, нужен экран или SDL_VIDEODRIVER=offscreen, главная нить):
	  Gl3dTraffic.Run    — просмотр до F10 или закрытия окна (5000 машин; число — --CARS);
	  Gl3dTraffic.Snap   — кадры 1280x720 Gl3d/traffic-high.ppm (с высоты) и Gl3d/traffic-low.ppm (над улицей) после 600 шагов мира;
	  Gl3dTraffic.Bench  — мс на кадр (с glFinish), машин, шагов мира в секунду.
	GUI-версия BlackBox (60 кадров/с): Gl3dTrafficGui.
**)

	IMPORT SYSTEM, Kernel, Log, Math, Gl := Gl3dGl, Glf := Gl3dGlf, Glx := Gl3dGlx, Win := Gl3dWin, Mem := Gl3dMem,
		Sdl := Gl3dSdl, City := Gl3dCity0, Map := ObxTrafficMap, T := ObxTraffic;

	CONST
		W* = 1280; H* = 720;
		Floats = 9; Stride = 36;
		LaneW = 3.2; Gap = 0.4;
		MaxCars = 6000; MaxHeat = 60000; MaxLamps = 4000;
		DynVerts = MaxCars * 30 + MaxHeat * 6 + MaxLamps * 60;
		DrawDist = 3000.0;
		Pi = 3.14159265358979;
		MouseK = 0.0025;

		VS = "#version 330 core" + 0AX
			+ "layout(location=0) in vec3 aPos; layout(location=1) in vec3 aNrm; layout(location=2) in vec3 aCol;" + 0AX
			+ "uniform mat4 uVP; out vec3 vPos; out vec3 vNrm; out vec3 vCol;" + 0AX
			+ "void main() { vPos = aPos; vNrm = aNrm; vCol = aCol; gl_Position = uVP * vec4(aPos, 1.0); }";

		FS = "#version 330 core" + 0AX
			+ "in vec3 vPos; in vec3 vNrm; in vec3 vCol; uniform vec3 uLight; uniform vec3 uEye; out vec4 oCol;" + 0AX
			+ "void main() {" + 0AX
			+ " vec3 n = normalize(vNrm); vec3 c = vCol;" + 0AX
			+ " float d = max(dot(n, normalize(uLight)), 0.0);" + 0AX
			+ " c *= 0.45 + 0.55 * d;" + 0AX
			+ " float fog = clamp(length(vPos - uEye) / 12000.0, 0.0, 1.0);" + 0AX
			+ " oCol = vec4(mix(c, vec3(0.62, 0.72, 0.85), fog * fog), 1.0); }";

	TYPE
		Buf = RECORD vao, vbo, nVerts: INTEGER END;

	VAR
		sta, dyn: Buf;
		prog, locVP, locLight, locEye: INTEGER;
		vmem: SYSTEM.ADDRESS; vf: Mem.Floats; wi: INTEGER; dynMem: SYSTEM.ADDRESS; dynBytes: LONGINT;
		built: BOOLEAN;
		cx, cy, cz, yaw, pitch: REAL;
		vp: ARRAY 16 OF SHORTREAL; light, eye: ARRAY 3 OF SHORTREAL;
		heat-: BOOLEAN;	(* подсветка дорог по скорости потока *)
		speedLevel-: INTEGER;	(* 1, 2, 3 *)
		frame: INTEGER;
		nCarsDrawn-: INTEGER;
		sx, sz: ARRAY 262 OF REAL;	(* ломаная ребра в мировых координатах *)

	(* --- вершины ----------------------------------------------------------------------- *)

	PROCEDURE Vtx (x, y, z, nx, ny, nz, r, g, b: REAL);
	BEGIN
		vf[wi] := SHORT(x); vf[wi + 1] := SHORT(y); vf[wi + 2] := SHORT(z);
		vf[wi + 3] := SHORT(nx); vf[wi + 4] := SHORT(ny); vf[wi + 5] := SHORT(nz);
		vf[wi + 6] := SHORT(r); vf[wi + 7] := SHORT(g); vf[wi + 8] := SHORT(b);
		INC(wi, Floats)
	END Vtx;

	PROCEDURE Quad (x0, y0, z0, x1, y1, z1, x2, y2, z2, nx, ny, nz, r, g, b: REAL);
	(* p0 p1 p2 и p3 = p0 + p2 - p1; две грани *)
		VAR x3, y3, z3: REAL;
	BEGIN
		x3 := x0 + x2 - x1; y3 := y0 + y2 - y1; z3 := z0 + z2 - z1;
		Vtx(x0, y0, z0, nx, ny, nz, r, g, b); Vtx(x1, y1, z1, nx, ny, nz, r, g, b); Vtx(x2, y2, z2, nx, ny, nz, r, g, b);
		Vtx(x0, y0, z0, nx, ny, nz, r, g, b); Vtx(x2, y2, z2, nx, ny, nz, r, g, b); Vtx(x3, y3, z3, nx, ny, nz, r, g, b)
	END Quad;

	PROCEDURE OBox (cx, cy, cz, fx, fz, hl, hw, h, r, g, b: REAL);
	(* Коробка на высоте cy над землёй: центр (cx, cz), направление длины (fx, fz) единичное, полудлина hl, полуширина hw, высота h. *)
		VAR rx, rz, ax, az, bx, bz, cx2, cz2, dx, dz, y1: REAL;
	BEGIN
		rx := -fz; rz := fx;
		ax := cx + fx * hl + rx * hw; az := cz + fz * hl + rz * hw;
		bx := cx + fx * hl - rx * hw; bz := cz + fz * hl - rz * hw;
		cx2 := cx - fx * hl - rx * hw; cz2 := cz - fz * hl - rz * hw;
		dx := cx - fx * hl + rx * hw; dz := cz - fz * hl + rz * hw;
		y1 := cy + h;
		Quad(ax, y1, az, bx, y1, bz, cx2, y1, cz2, 0, 1, 0, r * 1.15, g * 1.15, b * 1.15);
		Quad(ax, cy, az, bx, cy, bz, bx, y1, bz, fx, 0, fz, r, g, b);
		Quad(bx, cy, bz, cx2, cy, cz2, cx2, y1, cz2, -rx, 0, -rz, r * 0.9, g * 0.9, b * 0.9);
		Quad(cx2, cy, cz2, dx, cy, dz, dx, y1, dz, -fx, 0, -fz, r * 0.8, g * 0.8, b * 0.8);
		Quad(dx, cy, dz, ax, cy, az, ax, y1, az, rx, 0, rz, r * 0.9, g * 0.9, b * 0.9)
	END OBox;

	PROCEDURE Ramp (t: REAL; OUT r, g, b: REAL);
	(* Цвет по доле скорости 0..1: красный - жёлтый - зелёный. *)
		VAR k: REAL;
	BEGIN
		IF t < 0 THEN t := 0 ELSIF t > 1 THEN t := 1 END;
		IF t < 0.5 THEN k := t * 2; r := 0.9; g := 0.15 + 0.7 * k; b := 0.1
		ELSE k := (t - 0.5) * 2; r := 0.9 - 0.7 * k; g := 0.85; b := 0.1 + 0.1 * k
		END
	END Ramp;

	(* --- ленты дорог --------------------------------------------------------------------- *)

	PROCEDURE Polyline (e: INTEGER; OUT n: INTEGER);
	(* Ломаная участка e в мировых координатах: sx, sz (n точек). *)
		VAR k, f: INTEGER;
	BEGIN
		f := Map.ebf[e]; n := Map.ebn[e] + 2;
		sx[0] := Map.nx[Map.efrom[e]]; sz[0] := -Map.ny[Map.efrom[e]];
		FOR k := 0 TO Map.ebn[e] - 1 DO sx[k + 1] := Map.bx[f + k]; sz[k + 1] := -Map.by[f + k] END;
		sx[n - 1] := Map.nx[Map.eto[e]]; sz[n - 1] := -Map.ny[Map.eto[e]]
	END Polyline;

	PROCEDURE Ribbon (e: INTEGER; y, w, r, g, b: REAL);
	(* Лента вдоль участка e от Gap до Gap + w вправо от оси. *)
		VAR n, k: INTEGER; dx, dz, l, rx, rz, o0, o1: REAL;
	BEGIN
		Polyline(e, n);
		o0 := Gap; o1 := Gap + w;
		FOR k := 0 TO n - 2 DO
			dx := sx[k + 1] - sx[k]; dz := sz[k + 1] - sz[k]; l := Math.Sqrt(dx * dx + dz * dz);
			IF l > 0.01 THEN
				dx := dx / l; dz := dz / l; rx := -dz; rz := dx;	(* вправо при взгляде вдоль (dx, dz): Z на юг, поэтому (-dz, dx) *)
				Quad(sx[k] + rx * o0, y, sz[k] + rz * o0, sx[k] + rx * o1, y, sz[k] + rz * o1,
					sx[k + 1] + rx * o1, y, sz[k + 1] + rz * o1, 0, 1, 0, r, g, b)
			END
		END
	END Ribbon;

	PROCEDURE ClassColor (c: INTEGER; OUT r, g, b: REAL);
	BEGIN
		CASE c OF
		0, 1: r := 0.78; g := 0.74; b := 0.62
		| 2: r := 0.68; g := 0.66; b := 0.58
		| 3: r := 0.58; g := 0.58; b := 0.55
		| 4: r := 0.50; g := 0.50; b := 0.50
		ELSE r := 0.40; g := 0.40; b := 0.42
		END
	END ClassColor;

	PROCEDURE Upload (VAR bf: Buf; mem: SYSTEM.ADDRESS; bytes: LONGINT; usage: INTEGER);
	BEGIN
		Glx.GenVertexArrays(1, SYSTEM.ADR(bf.vao)); Glx.BindVertexArray(bf.vao);
		Glx.GenBuffers(1, SYSTEM.ADR(bf.vbo)); Glx.BindBuffer(Glx.GL_ARRAY_BUFFER, bf.vbo);
		Glx.BufferData(Glx.GL_ARRAY_BUFFER, bytes, mem, usage);
		Glx.VertexAttribPointer(0, 3, Gl.GL_FLOAT, FALSE, Stride, 0); Glx.EnableVertexAttribArray(0);
		Glx.VertexAttribPointer(1, 3, Gl.GL_FLOAT, FALSE, Stride, 12); Glx.EnableVertexAttribArray(1);
		Glx.VertexAttribPointer(2, 3, Gl.GL_FLOAT, FALSE, Stride, 24); Glx.EnableVertexAttribArray(2)
	END Upload;

	PROCEDURE BuildStatic;
		VAR e, segs, k: INTEGER; bytes: LONGINT; r, g, b: REAL;
	BEGIN
		segs := 0;
		FOR e := 0 TO Map.ne - 1 DO INC(segs, Map.ebn[e] + 1) END;
		bytes := (LONG(segs) * 6 + 6) * Stride;
		vmem := Mem.Alloc(bytes); ASSERT(vmem # 0, 100);
		vf := Mem.AsFloats(vmem); wi := 0;
		Quad(-2000, -2, 2000, Map.mapW + 2000, -2, 2000, Map.mapW + 2000, -2, -Map.mapH - 2000, 0, 1, 0, 0.17, 0.21, 0.16);
		FOR e := 0 TO Map.ne - 1 DO
			ClassColor(Map.ecls[e], r, g, b);
			Ribbon(e, 0.1, LaneW * Map.elanes[e], r, g, b)
		END;
		sta.nVerts := wi DIV Floats;
		ASSERT(LONG(wi) * 4 <= bytes, 101);
		Upload(sta, vmem, LONG(wi) * 4, Glx.GL_STATIC_DRAW);
		Mem.Free(vmem, bytes); vmem := 0
	END BuildStatic;

	(* --- динамика: подсветка, машины, лампы --------------------------------------------- *)

	PROCEDURE FillDynamic;
		VAR e, i, n, nn: INTEGER; r, g, b, px, py, dx, dy, d2, d, s, ddx, ddz: REAL; q: REAL; lim: REAL; node: INTEGER;
	BEGIN
		vf := Mem.AsFloats(dynMem); wi := 0; nCarsDrawn := 0;
		IF heat THEN
			n := 0;
			FOR e := 0 TO Map.ne - 1 DO
				IF (T.eN[e] > 0) & (n < MaxHeat) THEN
					lim := Map.espeed[e] * 277.0;
					Ramp((T.eV[e] / T.eN[e]) / lim * 1.05, r, g, b);
					ddx := Map.nx[Map.efrom[e]] - cx; ddz := -Map.ny[Map.efrom[e]] - cz;
					s := 1 + Math.Sqrt(ddx * ddx + (cy - 0.2) * (cy - 0.2) + ddz * ddz) / 300; IF s > 10 THEN s := 10 END;	(* лента шире с высоты *)
					Ribbon(e, 0.2, LaneW * Map.elanes[e] * s, r * 0.8, g * 0.8, b * 0.8);
					INC(n, Map.ebn[e] + 1)
				END
			END
		END;
		FOR i := 0 TO T.nc - 1 DO
			IF (T.cEdge[i] >= 0) & (nCarsDrawn < MaxCars) THEN
				T.CarPos(i, px, py, dx, dy);
				ddx := px - cx; ddz := -py - cz;
				d2 := ddx * ddx + (cy - 0.7) * (cy - 0.7) + ddz * ddz;
				IF d2 < DrawDist * DrawDist THEN
					d := Math.Sqrt(d2); s := 1 + d / 200; IF s > 8 THEN s := 8 END;
					lim := Map.espeed[T.cEdge[i]] * 277.0;
					Ramp(T.cSpd[i] / lim * 1.05, r, g, b);
					OBox(px, 0.15, -py, dx, -dy, 2.25 * s, 0.9 * s, 1.5 * s, r, g, b);
					INC(nCarsDrawn)
				END
			END
		END;
		n := 0;
		FOR node := 0 TO Map.nn - 1 DO
			IF (Map.sig[node] = 1) & (n < MaxLamps) THEN
				ddx := Map.nx[node] - cx; ddz := -Map.ny[node] - cz;
				d2 := ddx * ddx + (cy - 6) * (cy - 6) + ddz * ddz;
				IF d2 < 1500.0 * 1500.0 THEN
					s := 1 + Math.Sqrt(d2) / 150; IF s > 8 THEN s := 8 END;
					(* лампа запад-восток (группа 0) и север-юг (группа 1) *)
					IF T.lightG[node] = 0 THEN r := 0.1; g := 0.95; b := 0.2 ELSE r := 0.95; g := 0.1; b := 0.1 END;
					OBox(Map.nx[node] - 3 * s, 6, -Map.ny[node], 1, 0, 0.6 * s, 0.6 * s, 1.2 * s, r, g, b);
					IF T.lightG[node] = 1 THEN r := 0.1; g := 0.95; b := 0.2 ELSE r := 0.95; g := 0.1; b := 0.1 END;
					OBox(Map.nx[node], 6, -Map.ny[node] - 3 * s, 1, 0, 0.6 * s, 0.6 * s, 1.2 * s, r, g, b);
					INC(n)
				END
			END
		END;
		dyn.nVerts := wi DIV Floats;
		ASSERT(dyn.nVerts <= DynVerts, 102);
		Glx.BindBuffer(Glx.GL_ARRAY_BUFFER, dyn.vbo);
		Glx.BufferSubData(Glx.GL_ARRAY_BUFFER, 0, LONG(wi) * 4, dynMem)
	END FillDynamic;

	(* --- камера ------------------------------------------------------------------------- *)

	PROCEDURE SetView*(high: BOOLEAN);
	(** Начальный вид: с высоты над центром или низко над улицей. *)
	BEGIN
		IF high THEN cx := Map.mapW / 2.0; cy := 3500; cz := -Map.mapH / 2.0 + 2500; yaw := 0; pitch := -1.0
		ELSE cx := Map.mapW / 2.0; cy := 60; cz := -Map.mapH / 2.0 + 150; yaw := 0.4; pitch := -0.35
		END
	END SetView;

	PROCEDURE Fly (dt: REAL);
		VAR dx, dy, btn: INTEGER; f, fx, fy, fz, sx0, sz0, mv, hs: REAL;
	BEGIN
		Win.Mouse(dx, dy, btn);
		IF Win.rightHeld THEN yaw := yaw + dx * MouseK; pitch := pitch - dy * MouseK END;
		IF pitch > 1.5 THEN pitch := 1.5 ELSIF pitch < -1.5 THEN pitch := -1.5 END;
		fy := Math.Sin(pitch); f := Math.Cos(pitch);
		fx := f * Math.Sin(yaw); fz := -f * Math.Cos(yaw);
		sx0 := Math.Cos(yaw); sz0 := Math.Sin(yaw);
		hs := 40 + cy * 0.8;	(* скорость растёт с высотой *)
		mv := hs * dt; IF Win.Key(Sdl.SC_Q) THEN mv := mv * 4 END;
		IF Win.Key(Sdl.SC_W) THEN cx := cx + fx * mv; cy := cy + fy * mv; cz := cz + fz * mv END;
		IF Win.Key(Sdl.SC_S) THEN cx := cx - fx * mv; cy := cy - fy * mv; cz := cz - fz * mv END;
		IF Win.Key(Sdl.SC_D) THEN cx := cx + sx0 * mv; cz := cz + sz0 * mv END;
		IF Win.Key(Sdl.SC_A) THEN cx := cx - sx0 * mv; cz := cz - sz0 * mv END;
		IF Win.Key(Sdl.SC_SPACE) THEN cy := cy + mv END;
		IF Win.Key(Sdl.SC_LSHIFT) THEN cy := cy - mv END;
		IF Win.wheel # 0 THEN	(* колесо: вдоль взгляда, шаг ~ 12 % высоты, не меньше 5 м *)
			hs := 5 + cy * 0.12;
			cx := cx + fx * hs * Win.wheel; cy := cy + fy * hs * Win.wheel; cz := cz + fz * hs * Win.wheel
		END;
		IF cy < 1.5 THEN cy := 1.5 END
	END Fly;

	PROCEDURE BuildVP;
		VAR fx, fy, fz, sx0, sy, sz0, ux, uy, uz, cp, fl, a, n, fr, l: REAL; v, p: ARRAY 16 OF REAL; i, j, k: INTEGER; acc: REAL;
	BEGIN
		cp := Math.Cos(pitch);
		fx := cp * Math.Sin(yaw); fy := Math.Sin(pitch); fz := -cp * Math.Cos(yaw);
		sx0 := Math.Cos(yaw); sy := 0; sz0 := Math.Sin(yaw);
		ux := sy * fz - sz0 * fy; uy := sz0 * fx - sx0 * fz; uz := sx0 * fy - sy * fx;
		v[0] := sx0; v[1] := ux; v[2] := -fx; v[3] := 0;
		v[4] := sy; v[5] := uy; v[6] := -fy; v[7] := 0;
		v[8] := sz0; v[9] := uz; v[10] := -fz; v[11] := 0;
		v[12] := -(sx0 * cx + sy * cy + sz0 * cz); v[13] := -(ux * cx + uy * cy + uz * cz); v[14] := fx * cx + fy * cy + fz * cz; v[15] := 1;
		a := Win.width / Win.height; n := 1.5; fr := 60000; fl := 1 / Math.Tan(0.5 * 70 * Pi / 180);
		FOR i := 0 TO 15 DO p[i] := 0 END;
		p[0] := fl / a; p[5] := fl; p[10] := (fr + n) / (n - fr); p[11] := -1; p[14] := 2 * fr * n / (n - fr);
		FOR i := 0 TO 3 DO
			FOR j := 0 TO 3 DO
				acc := 0;
				FOR k := 0 TO 3 DO acc := acc + p[k * 4 + j] * v[i * 4 + k] END;
				vp[i * 4 + j] := SHORT(acc)
			END
		END;
		eye[0] := SHORT(cx); eye[1] := SHORT(cy); eye[2] := SHORT(cz);
		l := 1 / Math.Sqrt(0.4 * 0.4 + 0.8 * 0.8 + 0.45 * 0.45);
		light[0] := SHORT(0.4 * l); light[1] := SHORT(0.8 * l); light[2] := SHORT(0.45 * l)
	END BuildVP;

	(* --- кадр --------------------------------------------------------------------------- *)

	PROCEDURE Open* (title: ARRAY OF CHAR; vsync: BOOLEAN): BOOLEAN;
	(** Окно, шейдер, статическая сцена; мир ObxTraffic уже создан (T.Init). FALSE — нет окна или шейдера. *)
	BEGIN
		IF ~Win.Open(title, W, H, TRUE, vsync) THEN RETURN FALSE END;
		IF ~Glx.Load() OR ~Glx.BuildProgram(VS, FS, prog) THEN Win.Close; RETURN FALSE END;
		BuildStatic;
		dynBytes := LONG(DynVerts) * Stride;
		dynMem := Mem.Alloc(dynBytes); ASSERT(dynMem # 0, 103);
		Upload(dyn, 0, dynBytes, Glx.GL_DYNAMIC_DRAW);
		locVP := Glx.GetUniformLocation(prog, "uVP");
		locLight := Glx.GetUniformLocation(prog, "uLight"); locEye := Glx.GetUniformLocation(prog, "uEye");
		Gl.Enable(Gl.GL_DEPTH_TEST);
		Glf.ClearColor(0.62, 0.72, 0.85, 1);
		Win.escExit := FALSE;
		SetView(TRUE); heat := TRUE; speedLevel := 3; frame := 0; built := TRUE;
		RETURN TRUE
	END Open;

	PROCEDURE Close*;
	BEGIN
		IF built THEN
			Glx.DeleteBuffers(1, SYSTEM.ADR(sta.vbo)); Glx.DeleteVertexArrays(1, SYSTEM.ADR(sta.vao));
			Glx.DeleteBuffers(1, SYSTEM.ADR(dyn.vbo)); Glx.DeleteVertexArrays(1, SYSTEM.ADR(dyn.vao));
			Glx.DeleteProgram(prog); Mem.Free(dynMem, dynBytes); dynMem := 0; built := FALSE
		END;
		Win.Close
	END Close;

	PROCEDURE Draw*;
	(** Кадр по текущей камере и состоянию мира (без Swap). *)
	BEGIN
		FillDynamic;
		BuildVP;
		Gl.Viewport(0, 0, Win.width, Win.height);
		Gl.Clear(Gl.GL_COLOR_BUFFER_BIT + Gl.GL_DEPTH_BUFFER_BIT);
		Glx.UseProgram(prog);
		Glx.UniformMatrix4fv(locVP, 1, FALSE, SYSTEM.ADR(vp));
		Glx.Uniform3fv(locLight, 1, SYSTEM.ADR(light)); Glx.Uniform3fv(locEye, 1, SYSTEM.ADR(eye));
		Glx.BindVertexArray(sta.vao); Gl.DrawArrays(Gl.GL_TRIANGLES, 0, sta.nVerts);
		Glx.BindVertexArray(dyn.vao); Gl.DrawArrays(Gl.GL_TRIANGLES, 0, dyn.nVerts)
	END Draw;

	PROCEDURE Step* (dt: REAL; input, sim: BOOLEAN);
	(** Один кадр: события и ввод (input), заказ шага мира (sim: если мир затих и подошёл кадр), камера, рисование, Swap.
		Выделений из кучи нет. *)
		VAR every: INTEGER;
	BEGIN
		IF input THEN
			Win.Poll;
			IF Win.pressed = 30 THEN speedLevel := 1 ELSIF Win.pressed = 31 THEN speedLevel := 2 ELSIF Win.pressed = 32 THEN speedLevel := 3
			ELSIF Win.pressed = 11 THEN heat := ~heat	(* H *)
			END;
			Fly(dt)
		END;
		IF sim THEN
			IF speedLevel = 1 THEN every := 4 ELSIF speedLevel = 2 THEN every := 2 ELSE every := 1 END;
			IF (frame MOD every = 0) & T.Idle() THEN T.Launch END
		END;
		INC(frame);
		Draw;
		Win.Swap
	END Step;

	(* --- команды консольной версии ------------------------------------------------------------- *)

	PROCEDURE Run*;
		VAR t0, t1: LONGINT; dt: REAL; res: INTEGER;
	BEGIN
		T.Init(5000, 1, res); ASSERT(res = 0, 100);
		IF ~Open("Gl3dTraffic", TRUE) THEN Log.String("Gl3dTraffic: нет окна"); Log.Ln; RETURN END;
		t0 := Win.Ticks();
		WHILE ~Win.quit DO
			t1 := Win.Ticks(); dt := Win.Ms(t1 - t0) / 1000.0; t0 := t1;
			T.Step; Step(dt, TRUE, FALSE)
		END;
		Close
	END Run;

	PROCEDURE Probe*;
	(** Проверка ввода (tools/test-traffic-input.sh): окно на 20 с, раз в секунду строка с камерой, захватом мыши и выходом. *)
		VAR t0, t1, last: LONGINT; dt: REAL; res, sec: INTEGER;
	BEGIN
		T.Init(200, 1, res); ASSERT(res = 0, 100);
		IF ~Open("Gl3dTraffic probe", TRUE) THEN Log.String("Gl3dTraffic.Probe: нет окна"); Log.Ln; RETURN END;
		t0 := Win.Ticks(); last := t0; sec := 0;
		WHILE ~Win.quit & (sec < 20) DO
			t1 := Win.Ticks(); dt := Win.Ms(t1 - t0) / 1000.0; t0 := t1;
			Step(dt, TRUE, FALSE);
			IF Win.Ms(t1 - last) >= 1000 THEN
				last := t1; INC(sec);
				Log.String("Probe t="); Log.Int(sec); Log.String(" x="); Log.Int(ENTIER(cx)); Log.String(" y="); Log.Int(ENTIER(cy));
				Log.String(" z="); Log.Int(ENTIER(cz)); Log.String(" yaw="); Log.Int(ENTIER(yaw * 100));
				Log.String(" right="); IF Win.rightHeld THEN Log.Int(1) ELSE Log.Int(0) END;
				Log.String(" quit="); IF Win.quit THEN Log.Int(1) ELSE Log.Int(0) END; Log.Ln
			END
		END;
		Close
	END Probe;

	PROCEDURE Snap*;
		VAR res, i: INTEGER;
	BEGIN
		T.Init(4000, 1, res); ASSERT(res = 0, 100);
		FOR i := 1 TO 600 DO T.Step END;
		IF ~Open("Gl3dTraffic", FALSE) THEN Log.String("Gl3dTraffic: нет окна"); Log.Ln; RETURN END;
		SetView(TRUE); Draw; City.SavePPM("traffic-high"); Win.Swap;
		SetView(FALSE); Draw; City.SavePPM("traffic-low"); Win.Swap;
		Log.String("Gl3dTraffic: вершин статических "); Log.Int(sta.nVerts); Log.String(", динамических "); Log.Int(dyn.nVerts);
		Log.String(", машин нарисовано "); Log.Int(nCarsDrawn); Log.String(", glGetError "); Log.Int(Gl.GetError()); Log.Ln;
		Close
	END Snap;

	PROCEDURE Bench*;
		CONST Frames = 300;
		VAR i, res, nc: INTEGER; t0, tt, steps0, ts: LONGINT; a0, a1: LONGINT; ms: REAL;
	BEGIN
		T.Init(5000, 1, res); ASSERT(res = 0, 100);
		FOR i := 1 TO 100 DO T.Step END;
		IF ~Open("Gl3dTraffic", FALSE) THEN Log.String("Gl3dTraffic: нет окна"); Log.Ln; RETURN END;
		SetView(FALSE); FOR i := 1 TO 20 DO Step(1 / 60, FALSE, FALSE) END;	(* прогрев *)
		Gl.Finish; a0 := Kernel.AllocCount(); tt := Win.Ticks();
		FOR i := 1 TO Frames DO Step(1 / 60, FALSE, FALSE) END;
		Gl.Finish; tt := Win.Ticks() - tt; a1 := Kernel.AllocCount();
		ms := Win.Ms(tt) / Frames; nc := nCarsDrawn;
		Log.String("Gl3dTraffic.Bench: машин на дорогах "); Log.Int(T.onRoad); Log.String(", нарисовано "); Log.Int(nc);
		Log.String(", мс/кадр "); Log.RealForm(ms, 6, 0, -3, " "); Log.String(" ("); Log.Int(ENTIER(1000 / ms));
		Log.String(" кадр/с), выделений за все кадры "); Log.Int(a1 - a0); Log.String(", glGetError "); Log.Int(Gl.GetError()); Log.Ln;
		Close
	END Bench;

END Gl3dTraffic.
