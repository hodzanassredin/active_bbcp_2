MODULE Gl3dCity0;
(**
	Заготовка демо «город»: земля с разметкой улиц и несколько тысяч зданий-параллелепипедов разной высоты — ОДИН вершинный
	буфер (VBO), данные собраны в памяти вне кучи (Gl3dMem), шейдер 3.3 core с освещением, туманом и окнами. Камера:
	свободный полёт (WASD, мышь, Space/LShift — вверх/вниз, Q — быстрее) и режим «по пути» (камера едет по ломаной
	вдоль улиц, взгляд вперёд, поворот на углах ограничен по скорости — заготовка «вид из машины»); M переключает режим, Esc выход.
	На кадре памяти из кучи не выделяется (Step: матрицы в статических массивах, данные — на видеокарте): проверяет Bench.

	Команды (консольная версия, DISPLAY, главная нить):
	  Gl3dCity0.Run    — интерактивный просмотр, vsync, до Esc или закрытия окна.
	  Gl3dCity0.Snap   — кадры 1280x720 в файлы Gl3d/city-path.ppm (по пути) и Gl3d/city-free.ppm (свободная камера, сверху).
	  Gl3dCity0.Bench  — мс на кадр без vsync по пути (600 кадров), максимум кадра, выделения на кадр.
	GUI-версия BlackBox (60 кадров/с без заморозки GTK): Gl3dCity0Gui.
	Шаг кадра для других драйверов: Open, Step, Close.
**)

	IMPORT SYSTEM, Kernel, Files, Log, Math, Gl := Gl3dGl, Glf := Gl3dGlf, Glx := Gl3dGlx, Shader := Gl3dShader, Win := Gl3dWin, Mem := Gl3dMem, Sdl := Gl3dSdl;

	CONST
		W* = 1280; H* = 720;
		N = 72;	(* кварталов в стороне квадрата: N*N мест под здания *)
		Pitch = 20.0;	(* шаг решётки, м; улица — между зданиями, центр улицы на (i + 0.5) * Pitch *)
		Floats = 9; Stride = 36;	(* вершина: положение, нормаль, цвет — по три float *)
		MaxPath = 64;
		EyeHeight = 1.6; PathSpeed = 16.0; TurnRate = 2.2; FlySpeed = 40.0; MouseK = 0.0025;
		Pi = 3.14159265358979;

		VS = "#version 330 core" + 0AX
			+ "layout(location=0) in vec3 aPos; layout(location=1) in vec3 aNrm; layout(location=2) in vec3 aCol;" + 0AX
			+ "uniform mat4 uVP; out vec3 vPos; out vec3 vNrm; out vec3 vCol;" + 0AX
			+ "void main() { vPos = aPos; vNrm = aNrm; vCol = aCol; gl_Position = uVP * vec4(aPos, 1.0); }";

		FS = "#version 330 core" + 0AX
			+ "in vec3 vPos; in vec3 vNrm; in vec3 vCol; uniform vec3 uLight; uniform vec3 uEye; out vec4 oCol;" + 0AX
			+ "void main() {" + 0AX
			+ " vec3 n = normalize(vNrm); vec3 c = vCol;" + 0AX
			+ " if (n.y > 0.99 && vPos.y < 0.01) {" + 0AX	(* земля: асфальт, осевые линии улиц *)
			+ "  vec2 f = fract(vPos.xz / 20.0); c = vec3(0.16, 0.17, 0.18);" + 0AX
			+ "  if (abs(f.x - 0.5) < 0.012 || abs(f.y - 0.5) < 0.012) c = vec3(0.85, 0.8, 0.35); }" + 0AX
			+ " else if (abs(n.y) < 0.5) {" + 0AX	(* стены: ряды окон *)
			+ "  vec2 w = vec2(fract((vPos.x + vPos.z) * 0.35), fract(vPos.y * 0.28));" + 0AX
			+ "  if (w.x > 0.2 && w.x < 0.75 && w.y > 0.3 && w.y < 0.8 && vPos.y > 2.0) c = mix(c, vec3(0.95, 0.85, 0.5), 0.55); }" + 0AX
			+ " float d = max(dot(n, normalize(uLight)), 0.0);" + 0AX
			+ " c *= 0.3 + 0.7 * d;" + 0AX
			+ " float fog = clamp(length(vPos - uEye) / 900.0, 0.0, 1.0);" + 0AX
			+ " oCol = vec4(mix(c, vec3(0.62, 0.72, 0.85), fog * fog), 1.0); }";

	VAR
		vao, vbo, prog, locVP, locLight, locEye: INTEGER;
		vmem: SYSTEM.ADDRESS; vf: Mem.Floats; wi: INTEGER;
		nVerts-, nBuild-: INTEGER;
		built: BOOLEAN;
		(* камера *)
		cx, cy, cz, yaw, pitch: REAL;
		path-: BOOLEAN;	(* режим «по пути» *)
		px, pz, ps, pl: ARRAY MaxPath OF REAL;	(* вершины ломаной, начало отрезка вдоль пути, длина отрезка *)
		nPath: INTEGER; pathLen, pathS: REAL;
		vp: ARRAY 16 OF SHORTREAL; light, eye: ARRAY 3 OF SHORTREAL;
		seed: LONGINT;

	(* --- числа ------------------------------------------------------------------ *)

	PROCEDURE Rnd (i, j, k: INTEGER): REAL;
	(** Детерминированное «случайное» число [0, 1) от трёх целых. *)
		VAR h: LONGINT;
	BEGIN
		h := (i * 73856093 + j * 19349663 + k * 83492791 + seed) MOD 2147483648;
		h := (h * 1103515245 + 12345) MOD 2147483648;
		h := (h * 1103515245 + 12345) MOD 2147483648;
		RETURN (h DIV 4096 MOD 32768) / 32768.0
	END Rnd;

	PROCEDURE Atan2 (y, x: REAL): REAL;
	BEGIN
		IF x > 0 THEN RETURN Math.ArcTan(y / x)
		ELSIF x < 0 THEN
			IF y >= 0 THEN RETURN Math.ArcTan(y / x) + Pi ELSE RETURN Math.ArcTan(y / x) - Pi END
		ELSIF y > 0 THEN RETURN Pi / 2
		ELSIF y < 0 THEN RETURN -Pi / 2
		ELSE RETURN 0
		END
	END Atan2;

	PROCEDURE AngDiff (a, b: REAL): REAL;
		VAR d: REAL;
	BEGIN
		d := a - b;
		WHILE d > Pi DO d := d - 2 * Pi END;
		WHILE d < -Pi DO d := d + 2 * Pi END;
		RETURN d
	END AngDiff;

	(* --- сцена: вершины в памяти вне кучи ------------------------------------------ *)

	PROCEDURE Vtx (x, y, z, nx, ny, nz, r, g, b: REAL);
	BEGIN
		vf[wi] := SHORT(x); vf[wi + 1] := SHORT(y); vf[wi + 2] := SHORT(z);
		vf[wi + 3] := SHORT(nx); vf[wi + 4] := SHORT(ny); vf[wi + 5] := SHORT(nz);
		vf[wi + 6] := SHORT(r); vf[wi + 7] := SHORT(g); vf[wi + 8] := SHORT(b);
		INC(wi, Floats)
	END Vtx;

	PROCEDURE Quad (x0, y0, z0, x1, y1, z1, x2, y2, z2, nx, ny, nz, r, g, b: REAL);
	(* четырёхугольник p0 p1 p2 p3 (p3 = p0 + p2 - p1), две грани против часовой стрелки снаружи *)
		VAR x3, y3, z3: REAL;
	BEGIN
		x3 := x0 + x2 - x1; y3 := y0 + y2 - y1; z3 := z0 + z2 - z1;
		Vtx(x0, y0, z0, nx, ny, nz, r, g, b); Vtx(x1, y1, z1, nx, ny, nz, r, g, b); Vtx(x2, y2, z2, nx, ny, nz, r, g, b);
		Vtx(x0, y0, z0, nx, ny, nz, r, g, b); Vtx(x2, y2, z2, nx, ny, nz, r, g, b); Vtx(x3, y3, z3, nx, ny, nz, r, g, b)
	END Quad;

	PROCEDURE Box (cx, cz, hx, hz, h, r, g, b: REAL);
	(* параллелепипед на земле: крыша и четыре стены (дно не видно) — 10 треугольников *)
		VAR x0, x1, z0, z1: REAL;
	BEGIN
		x0 := cx - hx; x1 := cx + hx; z0 := cz - hz; z1 := cz + hz;
		Quad(x0, h, z1, x1, h, z1, x1, h, z0, 0, 1, 0, r * 1.15, g * 1.15, b * 1.15);
		Quad(x0, 0, z1, x1, 0, z1, x1, h, z1, 0, 0, 1, r, g, b);
		Quad(x1, 0, z0, x0, 0, z0, x0, h, z0, 0, 0, -1, r, g, b);
		Quad(x1, 0, z1, x1, 0, z0, x1, h, z0, 1, 0, 0, r * 0.9, g * 0.9, b * 0.9);
		Quad(x0, 0, z0, x0, 0, z1, x0, h, z1, -1, 0, 0, r * 0.9, g * 0.9, b * 0.9)
	END Box;

	PROCEDURE Build;
	(* Вся сцена в одном массиве вне кучи; заливается в VBO один раз. *)
		VAR i, j: INTEGER; dx, dz, fall, h, base, hx, hz: REAL; bytes: LONGINT; g0, g1: REAL;
	BEGIN
		bytes := (6 + N * N * 30) * Stride;
		vmem := Mem.Alloc(bytes); ASSERT(vmem # 0, 100);
		vf := Mem.AsFloats(vmem); wi := 0; nBuild := 0;
		g0 := -2 * Pitch; g1 := (N + 1) * Pitch;
		Quad(g0, 0, g1, g1, 0, g1, g1, 0, g0, 0, 1, 0, 0.3, 0.3, 0.3);
		FOR i := 0 TO N - 1 DO
			FOR j := 0 TO N - 1 DO
				IF Rnd(i, j, 1) > 0.05 THEN	(* 5% — пустые участки *)
					dx := (i - N / 2) / (N / 2); dz := (j - N / 2) / (N / 2);
					fall := 1 - Math.Sqrt(dx * dx + dz * dz); IF fall < 0 THEN fall := 0 END;
					h := 6 + Rnd(i, j, 2) * (12 + 90 * fall * fall * Rnd(i, j, 3));
					base := 0.5 + 0.4 * Rnd(i, j, 4);
					hx := 4.5 + 3.5 * Rnd(i, j, 5); hz := 4.5 + 3.5 * Rnd(i, j, 6);
					Box(i * Pitch, j * Pitch, hx, hz, h,
						base * (0.85 + 0.3 * Rnd(i, j, 7)), base * (0.85 + 0.2 * Rnd(i, j, 8)), base * (0.9 + 0.2 * Rnd(i, j, 9)));
					INC(nBuild)
				END
			END
		END;
		nVerts := wi DIV Floats;
		ASSERT(LONG(wi) * 4 <= bytes, 101)
	END Build;

	PROCEDURE Upload;
	(* Один раз: VAO, VBO, данные на видеокарту; память вне кучи после этого не нужна. *)
	BEGIN
		Glx.GenVertexArrays(1, SYSTEM.ADR(vao)); Glx.BindVertexArray(vao);
		Glx.GenBuffers(1, SYSTEM.ADR(vbo)); Glx.BindBuffer(Glx.GL_ARRAY_BUFFER, vbo);
		Glx.BufferData(Glx.GL_ARRAY_BUFFER, LONG(wi) * 4, vmem, Glx.GL_STATIC_DRAW);
		Glx.VertexAttribPointer(0, 3, Gl.GL_FLOAT, FALSE, Stride, 0); Glx.EnableVertexAttribArray(0);
		Glx.VertexAttribPointer(1, 3, Gl.GL_FLOAT, FALSE, Stride, 12); Glx.EnableVertexAttribArray(1);
		Glx.VertexAttribPointer(2, 3, Gl.GL_FLOAT, FALSE, Stride, 24); Glx.EnableVertexAttribArray(2);
		Mem.Free(vmem, (6 + N * N * 30) * Stride); vmem := 0
	END Upload;

	(* --- путь «по улицам» --------------------------------------------------------------- *)

	PROCEDURE AddPoint (a, b: INTEGER);
	BEGIN
		IF nPath < MaxPath THEN px[nPath] := (a + 0.5) * Pitch; pz[nPath] := (b + 0.5) * Pitch; INC(nPath) END
	END AddPoint;

	PROCEDURE StepX (d: INTEGER): INTEGER;	(* направления 0..3: +x, +z, -x, -z *)
	BEGIN
		RETURN (d + 1) MOD 2 * (1 - d)
	END StepX;

	PROCEDURE StepZ (d: INTEGER): INTEGER;
	BEGIN
		RETURN d MOD 2 * (2 - d)
	END StepZ;

	PROCEDURE MakePath;
	(* Блуждание по перекрёсткам (улицы 0 .. N-2 по обеим осям) и возвращение в начало двумя прямыми отрезками. *)
		VAR a, b, a0, b0, d, k, steps, m, last: INTEGER; i: INTEGER;
	BEGIN
		nPath := 0; a0 := N DIV 2; b0 := N DIV 2; a := a0; b := b0; AddPoint(a, b); last := -1;
		FOR k := 1 TO 22 DO
			d := SHORT(ENTIER(Rnd(k, 0, 11) * 4)) MOD 4;
			IF (last >= 0) & (d = (last + 2) MOD 4) THEN d := (d + 1) MOD 4 END;
			steps := 2 + SHORT(ENTIER(Rnd(k, 0, 12) * 9));
			m := 0;
			WHILE (m < steps) & (a + StepX(d) >= 0) & (a + StepX(d) <= N - 2) & (b + StepZ(d) >= 0) & (b + StepZ(d) <= N - 2) DO
				a := a + StepX(d); b := b + StepZ(d); INC(m)
			END;
			IF m > 0 THEN AddPoint(a, b); last := d END
		END;
		IF a # a0 THEN AddPoint(a0, b) END;
		IF b # b0 THEN AddPoint(a0, b0) END;
		pathLen := 0;
		FOR i := 0 TO nPath - 1 DO
			k := (i + 1) MOD nPath;
			pl[i] := Math.Sqrt((px[k] - px[i]) * (px[k] - px[i]) + (pz[k] - pz[i]) * (pz[k] - pz[i]));
			ps[i] := pathLen; pathLen := pathLen + pl[i]
		END
	END MakePath;

	PROCEDURE FollowPath (dt: REAL);
		VAR i, k: INTEGER; t, tx, tz, ty, d: REAL;
	BEGIN
		pathS := pathS + PathSpeed * dt;
		WHILE pathS >= pathLen DO pathS := pathS - pathLen END;
		i := 0; WHILE (i < nPath - 1) & (ps[i] + pl[i] <= pathS) DO INC(i) END;
		k := (i + 1) MOD nPath;
		IF pl[i] > 0 THEN t := (pathS - ps[i]) / pl[i] ELSE t := 0 END;
		cx := px[i] + t * (px[k] - px[i]); cz := pz[i] + t * (pz[k] - pz[i]); cy := EyeHeight;
		tx := px[k] - px[i]; tz := pz[k] - pz[i];
		IF pl[i] > 0 THEN
			ty := Atan2(tx, -tz);	(* курс отрезка: вперёд = (sin, -cos) *)
			d := AngDiff(ty, yaw);
			IF d > TurnRate * dt THEN d := TurnRate * dt ELSIF d < -TurnRate * dt THEN d := -TurnRate * dt END;
			yaw := yaw + d
		END;
		pitch := pitch * (1 - 3 * dt)
	END FollowPath;

	PROCEDURE StartPath*;
	(** Включить «по пути»: камера на ближайшем к текущему положению месте начала пути (с начала). *)
	BEGIN
		path := TRUE; pathS := 0; FollowPath(0);
		yaw := Atan2(px[1 MOD nPath] - px[0], -(pz[1 MOD nPath] - pz[0]))
	END StartPath;

	(* --- камера ------------------------------------------------------------------------- *)

	PROCEDURE Fly (dt: REAL; input: BOOLEAN);
		VAR dx, dy, btn: INTEGER; f, s, fx, fy, fz, sx, sz, mv: REAL;
	BEGIN
		IF input THEN
			Win.Mouse(dx, dy, btn);
			yaw := yaw + dx * MouseK; pitch := pitch - dy * MouseK;
			IF pitch > 1.5 THEN pitch := 1.5 ELSIF pitch < -1.5 THEN pitch := -1.5 END;
			fy := Math.Sin(pitch); f := Math.Cos(pitch);
			fx := f * Math.Sin(yaw); fz := -f * Math.Cos(yaw);
			sx := Math.Cos(yaw); sz := Math.Sin(yaw);	(* вправо *)
			mv := FlySpeed * dt; IF Win.Key(Sdl.SC_Q) THEN mv := mv * 4 END;
			IF Win.Key(Sdl.SC_W) THEN cx := cx + fx * mv; cy := cy + fy * mv; cz := cz + fz * mv END;
			IF Win.Key(Sdl.SC_S) THEN cx := cx - fx * mv; cy := cy - fy * mv; cz := cz - fz * mv END;
			IF Win.Key(Sdl.SC_D) THEN cx := cx + sx * mv; cz := cz + sz * mv END;
			IF Win.Key(Sdl.SC_A) THEN cx := cx - sx * mv; cz := cz - sz * mv END;
			IF Win.Key(Sdl.SC_SPACE) THEN cy := cy + mv END;
			IF Win.Key(Sdl.SC_LSHIFT) THEN cy := cy - mv END;
			IF cy < 0.5 THEN cy := 0.5 END
		END
	END Fly;

	PROCEDURE SetFree*;
	(** Свободная камера над городом: вид сверху-сбоку на центр. *)
	BEGIN
		path := FALSE; cx := N * Pitch * 0.5 - 150; cy := 160; cz := N * Pitch * 0.5 + 330; yaw := 0.35; pitch := -0.38
	END SetFree;

	PROCEDURE BuildVP;
	(* vp = проекция * вид, по столбцам (как в GL); eye, light — для шейдера. *)
		VAR fx, fy, fz, sx, sy, sz, ux, uy, uz, cp, fl, a, n, f, l: REAL; v, p: ARRAY 16 OF REAL; i, j, k: INTEGER; acc: REAL;
	BEGIN
		cp := Math.Cos(pitch);
		fx := cp * Math.Sin(yaw); fy := Math.Sin(pitch); fz := -cp * Math.Cos(yaw);
		sx := Math.Cos(yaw); sy := 0; sz := Math.Sin(yaw);
		ux := sy * fz - sz * fy; uy := sz * fx - sx * fz; uz := sx * fy - sy * fx;
		v[0] := sx; v[1] := ux; v[2] := -fx; v[3] := 0;
		v[4] := sy; v[5] := uy; v[6] := -fy; v[7] := 0;
		v[8] := sz; v[9] := uz; v[10] := -fz; v[11] := 0;
		v[12] := -(sx * cx + sy * cy + sz * cz); v[13] := -(ux * cx + uy * cy + uz * cz); v[14] := fx * cx + fy * cy + fz * cz; v[15] := 1;
		a := Win.width / Win.height; n := 0.3; f := 3000; fl := 1 / Math.Tan(0.5 * 70 * Pi / 180);
		FOR i := 0 TO 15 DO p[i] := 0 END;
		p[0] := fl / a; p[5] := fl; p[10] := (f + n) / (n - f); p[11] := -1; p[14] := 2 * f * n / (n - f);
		FOR i := 0 TO 3 DO	(* столбец i, строка j: sum_k p[k*4+j] * v[i*4+k] *)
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
	(** Окно, контекст 3.3 core, шейдер, сцена в VBO. FALSE — нет окна/расширений/шейдера (причина в журнале). *)
	BEGIN
		IF ~Win.Open(title, W, H, TRUE, vsync) THEN RETURN FALSE END;
		IF ~Glx.Load() OR ~Shader.BuildProgram(VS, FS, prog) THEN Win.Close; RETURN FALSE END;
		seed := 12345;
		Build; Upload; MakePath;
		locVP := Glx.GetUniformLocation(prog, "uVP");
		locLight := Glx.GetUniformLocation(prog, "uLight"); locEye := Glx.GetUniformLocation(prog, "uEye");
		Gl.Enable(Gl.GL_DEPTH_TEST); Gl.Enable(Gl.GL_CULL_FACE);
		Glf.ClearColor(0.62, 0.72, 0.85, 1);
		SetFree; pathS := 0; built := TRUE;
		Win.Release;	(* сцена загружена: текущим снова чужой контекст (GTK4), кадр возьмёт свой Bind *)
		RETURN TRUE
	END Open;

	PROCEDURE Close*;
	BEGIN
		Win.Bind;
		IF built THEN
			Glx.DeleteBuffers(1, SYSTEM.ADR(vbo)); Glx.DeleteVertexArrays(1, SYSTEM.ADR(vao)); Glx.DeleteProgram(prog); built := FALSE
		END;
		Win.Close
	END Close;

	PROCEDURE Draw*;
	(** Нарисовать кадр по текущей камере (без Swap). *)
	BEGIN
		BuildVP;
		Gl.Viewport(0, 0, Win.width, Win.height);
		Gl.Clear(Gl.GL_COLOR_BUFFER_BIT + Gl.GL_DEPTH_BUFFER_BIT);
		Glx.UseProgram(prog);
		Glx.UniformMatrix4fv(locVP, 1, FALSE, SYSTEM.ADR(vp));
		Glx.Uniform3fv(locLight, 1, SYSTEM.ADR(light)); Glx.Uniform3fv(locEye, 1, SYSTEM.ADR(eye));
		Glx.BindVertexArray(vao);
		Gl.DrawArrays(Gl.GL_TRIANGLES, 0, nVerts)
	END Draw;

	PROCEDURE Step* (dt: REAL; input: BOOLEAN);
	(** Один кадр: события и ввод (input), камера, рисование, Swap. Выделений памяти нет. *)
	BEGIN
		IF input THEN
			Win.Poll;
			IF Win.pressed = Sdl.SC_M THEN
				IF path THEN SetFree ELSE StartPath END
			END
		END;
		IF path THEN FollowPath(dt) ELSE Fly(dt, input) END;
		Win.Bind;	(* контекст окна — текущий (GTK4 в GUI-процессе держит свой); Swap вернёт чужой *)
		Draw;
		Win.Swap
	END Step;

	PROCEDURE Str (w: Files.Writer; IN s: ARRAY OF CHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO w.WriteByte(SHORT(SHORT(ORD(s[i])))); INC(i) END
	END Str;

	PROCEDURE SavePPM* (IN name: ARRAY OF CHAR);
	(** Кадр (задний буфер) → Gl3d/<name>.ppm; вызывать после Draw, до Swap. *)
		VAR mem: SYSTEM.ADDRESS; p: Mem.Bytes;
			f: Files.File; w: Files.Writer; loc: Files.Locator; x, y, res: INTEGER; fn: Files.Name;
	BEGIN
		mem := Mem.Alloc(Win.width * Win.height * 3); p := Mem.AsBytes(mem);
		Gl.PixelStorei(Gl.GL_PACK_ALIGNMENT, 1);
		Gl.ReadPixels(0, 0, Win.width, Win.height, Gl.GL_RGB, Gl.GL_UNSIGNED_BYTE, mem);
		loc := Files.dir.This("Gl3d");
		f := Files.dir.New(loc, Files.ask); w := f.NewWriter(NIL);
		Str(w, "P6"); w.WriteByte(10); Str(w, "1280 720"); w.WriteByte(10); Str(w, "255"); w.WriteByte(10);
		FOR y := Win.height - 1 TO 0 BY -1 DO
			FOR x := 0 TO Win.width * 3 - 1 DO w.WriteByte(p[y * Win.width * 3 + x]) END
		END;
		fn := name$; f.Register(fn, "ppm", FALSE, res);
		Log.String("Gl3dCity0: кадр " + name + ".ppm, res "); Log.Int(res); Log.Ln;
		Mem.Free(mem, Win.width * Win.height * 3)
	END SavePPM;

	(* --- команды консольной версии ------------------------------------------------------------- *)

	PROCEDURE Run*;
		VAR t0, t1: LONGINT; dt: REAL;
	BEGIN
		IF ~Open("Gl3dCity0", TRUE) THEN Log.String("Gl3dCity0: нет окна"); Log.Ln; RETURN END;
		Win.Relative(TRUE);
		t0 := Win.Ticks();
		WHILE ~Win.quit DO
			t1 := Win.Ticks(); dt := Win.Ms(t1 - t0) / 1000.0; t0 := t1;
			Step(dt, TRUE)
		END;
		Win.Relative(FALSE);
		Close
	END Run;

	PROCEDURE Snap*;
		VAR i: INTEGER;
	BEGIN
		IF ~Open("Gl3dCity0", FALSE) THEN Log.String("Gl3dCity0: нет окна"); Log.Ln; RETURN END;
		Log.String("Gl3dCity0: зданий "); Log.Int(nBuild); Log.String(", вершин "); Log.Int(nVerts);
		Log.String(", треугольников "); Log.Int(nVerts DIV 3); Log.Ln;
		StartPath; FOR i := 1 TO 400 DO Step(1 / 60, FALSE) END;
		Draw; SavePPM("city-path"); Win.Swap;
		SetFree; Draw; SavePPM("city-free"); Win.Swap;
		Log.String("Gl3dCity0: glGetError "); Log.Int(Gl.GetError()); Log.Ln;
		Close
	END Snap;

	PROCEDURE Bench*;
		CONST Frames = 600;
		VAR i: INTEGER; t0, t1, tt, worst: LONGINT; a0, a1: LONGINT; ms: REAL;
	BEGIN
		IF ~Open("Gl3dCity0", FALSE) THEN Log.String("Gl3dCity0: нет окна"); Log.Ln; RETURN END;
		StartPath;
		FOR i := 1 TO 60 DO Step(1 / 60, FALSE) END;	(* прогрев *)
		Gl.Finish; worst := 0;
		a0 := Kernel.AllocCount(); tt := Win.Ticks();
		FOR i := 1 TO Frames DO
			t0 := Win.Ticks(); Step(1 / 60, FALSE); t1 := Win.Ticks();
			IF t1 - t0 > worst THEN worst := t1 - t0 END
		END;
		Gl.Finish; tt := Win.Ticks() - tt; a1 := Kernel.AllocCount();
		ms := Win.Ms(tt) / Frames;
		Log.String("Gl3dCity0.Bench: "); Log.Int(nVerts DIV 3); Log.String(" треугольников, "); Log.Int(Frames);
		Log.String(" кадров, мс/кадр "); Log.RealForm(ms, 6, 0, -3, " ");
		Log.String(" ("); Log.Int(ENTIER(1000 / ms)); Log.String(" кадр/с), наибольший кадр "); Log.RealForm(Win.Ms(worst), 6, 0, -3, " ");
		Log.String(" мс, выделений за все кадры "); Log.Int(a1 - a0); Log.String(", glGetError "); Log.Int(Gl.GetError()); Log.Ln;
		Close
	END Bench;

END Gl3dCity0.
