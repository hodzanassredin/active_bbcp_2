MODULE Gl3dSky;
(**
	Небо 3D-вида: градиент по высоте Солнца, диск Солнца в его направлении, Луна (положение и фаза), звёзды, облака.
	Всё считает один фрагментный шейдер на весь экран (треугольник без буфера, gl_VertexID): на кадре нет выделений из кучи и
	нет загрузки данных, из процессора идут только юниформы (векторы по адресу).

	Мировые оси те же, что у Gl3dTraffic: X — восток, Y — вверх, Z — на юг; направление по азимуту a (от севера по часовой) и высоте h:
	(sin a cos h, sin h, -cos a cos h).

	Луна — упрощённый ряд Меекса (глава 47, 11 членов долготы и 6 широты; точность около 0,3 градуса, без параллакса, до 1 градуса
	высоты): эклиптические координаты в экваториальные, часовой угол по звёздному времени Гринвича и долготе. Фаза — угол
	Солнце-Луна (освещённая доля (1 - cos)/2), рисуется освещением шара из направления Солнца.
	Звёзды — детерминированное поле (хеш ячейки сферы), поле вращается со звёздным временем и широтой места; гаснут по высоте
	Солнца от -4 до -14 градусов. Облака — шум на плоскости над головой, плывут по ходу модельного времени; цвет — от Солнца
	днём, от Луны ночью.
**)

	IMPORT SYSTEM, Math, Gl := Gl3dGl, Glx := Gl3dGlx, Shader := Gl3dShader;

	CONST
		Pi = 3.14159265358979;
		Deg = Pi / 180;

		VS = "#version 330 core" + 0AX
			+ "out vec2 vN;" + 0AX
			+ "void main() { vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2)); vN = p * 2.0 - 1.0; gl_Position = vec4(vN, 0.0, 1.0); }";

		FS = "#version 330 core" + 0AX
			+ "in vec2 vN; out vec4 oCol;" + 0AX
			+ "uniform vec3 uFwd; uniform vec3 uRight; uniform vec3 uUp; uniform vec3 uSun; uniform vec3 uMoon;" + 0AX
			+ "uniform vec3 uHor; uniform vec3 uZen; uniform vec3 uGlow; uniform vec3 uSunTint; uniform vec3 uCloud;" + 0AX
			+ "uniform vec3 uSR0; uniform vec3 uSR1; uniform vec3 uSR2;" + 0AX
			+ "uniform vec4 uP0; uniform vec4 uP1;" + 0AX
			+ "float hash(vec3 p) { p = fract(p * 0.3183099 + 0.1); p *= 17.0; return fract(p.x * p.y * p.z * (p.x + p.y + p.z)); }" + 0AX
			+ "float hash2(vec2 p) { return hash(vec3(p, 1.37)); }" + 0AX
			+ "float vnoise(vec2 p) { vec2 i = floor(p); vec2 f = fract(p); f = f * f * (3.0 - 2.0 * f);" + 0AX
			+ " return mix(mix(hash2(i), hash2(i + vec2(1.0, 0.0)), f.x), mix(hash2(i + vec2(0.0, 1.0)), hash2(i + vec2(1.0, 1.0)), f.x), f.y); }" + 0AX
			+ "float fbm(vec2 p) { float s = 0.0; float a = 0.5; for (int i = 0; i < 4; i++) { s += a * vnoise(p); p = p * 2.03 + vec2(17.0, 9.0); a *= 0.5; } return s; }" + 0AX
			+ "void main() {" + 0AX
			+ " vec3 r = normalize(uFwd + vN.x * uP0.x * uRight + vN.y * uP0.y * uUp);" + 0AX
			+ " float up = max(r.y, 0.0);" + 0AX
			+ " vec3 col = mix(uHor, uZen, pow(up, 0.45));" + 0AX
			+ " float cs = dot(r, uSun);" + 0AX
			+ " col += uGlow * (pow(max(cs, 0.0), 5.0) * 0.55 + pow(max(cs, 0.0), 60.0) * 0.6);" + 0AX
			+ " float above = smoothstep(-0.02, 0.01, r.y);" + 0AX
			+ " float cl = 0.0; vec3 clc = uCloud;" + 0AX
			+ " if (r.y > 0.0) { vec2 p = r.xz / (r.y + 0.2) * 0.9 + vec2(uP0.w * 0.004, uP0.w * 0.0015);" + 0AX
			+ "  float n = fbm(p); float n2 = fbm(p + uSun.xz * 0.06);" + 0AX
			+ "  cl = smoothstep(1.0 - uP1.y, 1.0 - uP1.y + 0.22, n) * smoothstep(0.0, 0.14, r.y);" + 0AX
			+ "  clc = uCloud * clamp(0.72 + (n - n2) * 3.0, 0.35, 1.15); }" + 0AX
			+ " if (uP0.z > 0.0 && r.y > -0.05) {" + 0AX
			+ "  vec3 sd = vec3(dot(uSR0, r), dot(uSR1, r), dot(uSR2, r)); vec3 q = sd * 70.0; vec3 id = floor(q); vec3 f = q - id;" + 0AX
			+ "  float hv = hash(id);" + 0AX
			+ "  if (hv > 0.94) { vec3 c = vec3(hash(id + 1.7), hash(id + 5.3), hash(id + 9.1)) * 0.6 + 0.2; float d = length(f - c);" + 0AX
			+ "   float b = hash(id + 3.3); b = b * b * b * 0.9 + 0.1; float s = exp(-(d * d) / 0.02) * b * 2.2;" + 0AX
			+ "   vec3 tint = mix(vec3(0.75, 0.85, 1.0), vec3(1.0, 0.85, 0.65), hash(id + 7.7));" + 0AX
			+ "   col += tint * s * uP0.z * above * (1.0 - cl); } }" + 0AX
			+ " float cm = dot(r, uMoon); float R = 0.017;" + 0AX
			+ " if (uP1.x > 0.0 && cm > 0.97) {" + 0AX
			+ "  vec3 e1 = normalize(cross(uMoon, vec3(0.0, 1.0, 0.0))); vec3 e2 = cross(e1, uMoon);" + 0AX
			+ "  vec2 xy = vec2(dot(r, e1), dot(r, e2)) / R; float rr = dot(xy, xy);" + 0AX
			+ "  col += vec3(0.45, 0.5, 0.65) * pow(max(cm, 0.0), 900.0) * 0.25 * uP1.x * above * (1.0 - cl);" + 0AX
			+ "  if (rr < 1.0) { vec3 n = vec3(xy, -sqrt(1.0 - rr)); vec3 s = vec3(dot(uSun, e1), dot(uSun, e2), dot(uSun, uMoon));" + 0AX
			+ "   float lit = smoothstep(-0.02, 0.05, dot(n, s));" + 0AX
			+ "   float mar = 0.8 + 0.2 * vnoise(xy * 3.5 + 11.0) + 0.15 * vnoise(xy * 9.0);" + 0AX
			+ "   vec3 mc = mix(vec3(0.035, 0.04, 0.055), vec3(1.0, 0.97, 0.88) * mar, lit);" + 0AX
			+ "   float a = smoothstep(1.0, 0.94, sqrt(rr)) * uP1.x * above * (1.0 - 0.85 * cl);" + 0AX
			+ "   col = mix(col, mc, a); } }" + 0AX
			+ " float R2 = 0.0093;" + 0AX
			+ " if (cs > 0.99) { float ang = acos(clamp(cs, -1.0, 1.0)); float disc = smoothstep(R2 * 1.15, R2 * 0.85, ang);" + 0AX
			+ "  col = mix(col, uSunTint, disc * above * (1.0 - 0.9 * cl)); col += uSunTint * pow(max(cs, 0.0), 2500.0) * 0.4 * above * (1.0 - cl); }" + 0AX
			+ " col = mix(col, clc, cl * 0.92 * above);" + 0AX
			+ " oCol = vec4(col, 1.0); }";

	VAR
		prog, vao: INTEGER;
		loc: ARRAY 15 OF INTEGER;
		fwd, right, upv, sun, moon, hor, zen, glow, tint, cloud, sr0, sr1, sr2: ARRAY 3 OF SHORTREAL;
		p0, p1: ARRAY 4 OF SHORTREAL;
		cover: REAL;
		moonAz-, moonAlt-: REAL;	(** положение Луны, градусы *)
		moonPhase-: REAL;	(** освещённая доля диска, 0 новолуние .. 1 полнолуние *)
		moonDir-: ARRAY 3 OF REAL;	(** направление на Луну (мировые оси) *)
		ready: BOOLEAN;

	PROCEDURE Clamp (x, a, b: REAL): REAL;
	BEGIN
		IF x < a THEN RETURN a ELSIF x > b THEN RETURN b ELSE RETURN x END
	END Clamp;

	PROCEDURE Smooth (x: REAL): REAL;
	BEGIN
		x := Clamp(x, 0, 1); RETURN x * x * (3 - 2 * x)
	END Smooth;

	PROCEDURE Mix (a, b, t: REAL): REAL;
	BEGIN
		RETURN a + (b - a) * t
	END Mix;

	PROCEDURE Rev (x: REAL): REAL;
	(* x в градусах, приведено к [0, 360). *)
	BEGIN
		RETURN x - 360 * Math.Floor(x / 360)
	END Rev;

	PROCEDURE SinD (x: REAL): REAL;
	BEGIN
		RETURN Math.Sin(x * Deg)
	END SinD;

	PROCEDURE Gmst* (jd: REAL): REAL;
	(** Среднее звёздное время Гринвича, градусы. **)
	BEGIN
		RETURN Rev(280.46061837 + 360.98564736629 * (jd - 2451545.0))
	END Gmst;

	PROCEDURE MoonPos* (jd, lat, lon: REAL; OUT az, alt: REAL);
	(** Положение Луны (азимут от севера по часовой, высота, градусы) на момент jd (юлианская дата UT) для места lat, lon (восточная
		долгота положительна). Упрощённый ряд Меекса, глава 47. **)
		VAR t, lp, d, m, mp, f, lam, bet, eps, ra, dec, h, sl, cl, sb, cb, se, ce, sd, cd, e, n, u, sphi, cphi: REAL;
	BEGIN
		t := (jd - 2451545.0) / 36525;
		lp := Rev(218.3164477 + 481267.88123421 * t);
		d := Rev(297.8501921 + 445267.1114034 * t);
		m := Rev(357.5291092 + 35999.0502909 * t);
		mp := Rev(134.9633964 + 477198.8675055 * t);
		f := Rev(93.2720950 + 483202.0175233 * t);
		lam := lp + 6.288774 * SinD(mp) + 1.274027 * SinD(2 * d - mp) + 0.658314 * SinD(2 * d) + 0.213618 * SinD(2 * mp)
			- 0.185116 * SinD(m) - 0.114332 * SinD(2 * f) + 0.058793 * SinD(2 * d - 2 * mp) + 0.057066 * SinD(2 * d - m - mp)
			+ 0.053322 * SinD(2 * d + mp) + 0.045758 * SinD(2 * d - m);
		bet := 5.128122 * SinD(f) + 0.280602 * SinD(mp + f) + 0.277693 * SinD(mp - f) + 0.173237 * SinD(2 * d - f)
			+ 0.055413 * SinD(2 * d - mp + f) + 0.046271 * SinD(2 * d - mp - f);
		eps := (23.4392911 - 0.0130042 * t) * Deg;
		lam := lam * Deg; bet := bet * Deg;
		sl := Math.Sin(lam); cl := Math.Cos(lam); sb := Math.Sin(bet); cb := Math.Cos(bet); se := Math.Sin(eps); ce := Math.Cos(eps);
		ra := Math.ArcTan2(sl * ce - (sb / cb) * se, cl);
		dec := Math.ArcSin(Clamp(sb * ce + cb * se * sl, -1, 1));
		h := (Gmst(jd) + lon) * Deg - ra;
		sd := Math.Sin(dec); cd := Math.Cos(dec); sphi := Math.Sin(lat * Deg); cphi := Math.Cos(lat * Deg);
		e := -cd * Math.Sin(h);
		n := sd * cphi - cd * Math.Cos(h) * sphi;
		u := sd * sphi + cd * Math.Cos(h) * cphi;
		az := Rev(Math.ArcTan2(e, n) / Deg); alt := Math.ArcSin(Clamp(u, -1, 1)) / Deg
	END MoonPos;

	PROCEDURE Dir (az, alt: REAL; OUT x, y, z: REAL);
	BEGIN
		x := Math.Sin(az * Deg) * Math.Cos(alt * Deg); y := Math.Sin(alt * Deg); z := -Math.Cos(az * Deg) * Math.Cos(alt * Deg)
	END Dir;

	PROCEDURE Init* (): BOOLEAN;
	(** Шейдер неба и пустой массив вершин; после Glx.Load и открытия окна. **)
		VAR names: ARRAY 15 OF ARRAY 12 OF SHORTCHAR; i: INTEGER;
	BEGIN
		IF ready THEN RETURN TRUE END;
		IF ~Shader.BuildProgram(VS, FS, prog) THEN RETURN FALSE END;
		names[0] := "uFwd"; names[1] := "uRight"; names[2] := "uUp"; names[3] := "uSun"; names[4] := "uMoon"; names[5] := "uHor"; names[6] := "uZen";
		names[7] := "uGlow"; names[8] := "uSunTint"; names[9] := "uCloud"; names[10] := "uSR0"; names[11] := "uSR1"; names[12] := "uSR2"; names[13] := "uP0"; names[14] := "uP1";
		FOR i := 0 TO 14 DO loc[i] := Glx.GetUniformLocation(prog, names[i]) END;
		Glx.GenVertexArrays(1, SYSTEM.ADR(vao));
		cover := 0.5; ready := TRUE;
		RETURN TRUE
	END Init;

	PROCEDURE SetCover* (c: REAL);
	(** Облачность 0 .. 1 (по умолчанию 0,5). **)
	BEGIN
		cover := Clamp(c, 0, 1)
	END SetCover;

	PROCEDURE Update* (utDays, lat, lon, sunAz, sunElev: REAL; horizon: ARRAY OF SHORTREAL; seconds: REAL);
	(** Состояние неба на момент utDays (сутки с 1970-01-01 0:00 UT), место lat, lon; Солнце — азимут и высота (ObxSun, с рефракцией);
		horizon — цвет у горизонта (тот же, что туман земли); seconds — модельные секунды для хода облаков. **)
		VAR jd, gm, lst, sl, cl, sphi, cphi, x, y, z, sx, sy, sz, dayK, warm, night, el, mi, moonUp, mlight, cs, dk: REAL;
	BEGIN
		jd := utDays + 2440587.5;
		MoonPos(jd, lat, lon, moonAz, moonAlt);
		Dir(moonAz, moonAlt, x, y, z); moonDir[0] := x; moonDir[1] := y; moonDir[2] := z;
		Dir(sunAz, sunElev, sx, sy, sz);
		cs := Clamp(sx * x + sy * y + sz * z, -1, 1);
		moonPhase := (1 - cs) / 2;	(* cs — косинус угла Солнце - Луна: 1 новолуние, -1 полнолуние *)
		el := sunElev;
		dayK := Smooth((el + 6) / 16); warm := Clamp(1 - ABS(el - 3) / 9, 0, 1); night := 1 - dayK;
		(* звёздное вращение: строки матрицы из мировых (x, y, z) в небесные *)
		gm := Gmst(jd); lst := (gm + lon) * Deg; sl := Math.Sin(lst); cl := Math.Cos(lst); sphi := Math.Sin(lat * Deg); cphi := Math.Cos(lat * Deg);
		sr0[0] := SHORT(-sl); sr0[1] := SHORT(cl * cphi); sr0[2] := SHORT(cl * sphi);
		sr1[0] := SHORT(cl); sr1[1] := SHORT(sl * cphi); sr1[2] := SHORT(sl * sphi);
		sr2[0] := 0; sr2[1] := SHORT(sphi); sr2[2] := SHORT(-cphi);
		sun[0] := SHORT(sx); sun[1] := SHORT(sy); sun[2] := SHORT(sz);
		moon[0] := SHORT(x); moon[1] := SHORT(y); moon[2] := SHORT(z);
		hor[0] := horizon[0]; hor[1] := horizon[1]; hor[2] := horizon[2];
		(* зенит: ночью тёмно-синий, днём голубой, в сумерках синее и теплее у края *)
		zen[0] := SHORT(Mix(0.004, 0.20, dayK) + 0.05 * warm * dayK); zen[1] := SHORT(Mix(0.009, 0.42, dayK) + 0.02 * warm * dayK);
		zen[2] := SHORT(Mix(0.035, 0.86, dayK) - 0.08 * warm * dayK);
		(* свечение у Солнца: днём бледное, у горизонта оранжевое *)
		mi := Clamp((el + 8) / 12, 0, 1);
		glow[0] := SHORT((0.25 * dayK + 0.85 * warm) * mi); glow[1] := SHORT((0.25 * dayK + 0.40 * warm) * mi); glow[2] := SHORT((0.22 * dayK + 0.12 * warm) * mi);
		tint[0] := SHORT(1.6 * Clamp(dayK + warm, 0, 1)); tint[1] := SHORT(Mix(1.45, 0.9, warm) * Clamp(dayK + warm, 0, 1));
		tint[2] := SHORT(Mix(1.25, 0.55, warm) * Clamp(dayK + warm, 0, 1));
		(* облака: от Солнца днём (оранжевые в сумерках), от Луны ночью *)
		moonUp := Smooth((moonAlt + 3) / 15);
		mlight := moonUp * moonPhase * night;
		dk := Mix(0.03, 0.97, dayK);
		cloud[0] := SHORT(dk * (1 - 0.1 * warm) + 0.25 * warm * dayK + 0.33 * mlight + 0.02);
		cloud[1] := SHORT(dk * (1 - 0.3 * warm) + 0.12 * warm * dayK + 0.37 * mlight + 0.03);
		cloud[2] := SHORT(dk * (1 - 0.45 * warm) + 0.45 * mlight + 0.06);
		p0[2] := SHORT(Clamp((-el - 4) / 10, 0, 1) * (1 - 0.5 * mlight));	(* звёзды гаснут в сумерках и от яркой Луны *)
		p0[3] := SHORT(seconds - 100000 * Math.Floor(seconds / 100000));
		p1[0] := SHORT(Clamp(0.15 + 0.85 * night, 0, 1) * Clamp((moonAlt + 1) / 3, 0, 1));	(* днём Луна бледная *)
		p1[1] := SHORT(cover); p1[2] := SHORT(mlight); p1[3] := SHORT(dayK)
	END Update;

	PROCEDURE Draw* (yaw, pitch, aspect, fovDeg: REAL);
	(** Небо фоном кадра (после очистки, до сцены); глубина не пишется и не проверяется. Камера — как в Gl3dTraffic.BuildVP. **)
		VAR cp, fx, fy, fz, rx, rz, ux, uy, uz, th: REAL;
	BEGIN
		ASSERT(ready, 20);
		cp := Math.Cos(pitch);
		fx := cp * Math.Sin(yaw); fy := Math.Sin(pitch); fz := -cp * Math.Cos(yaw);
		rx := Math.Cos(yaw); rz := Math.Sin(yaw);
		ux := -rz * fy; uy := rz * fx - rx * fz; uz := rx * fy;
		th := Math.Tan(0.5 * fovDeg * Deg);
		fwd[0] := SHORT(fx); fwd[1] := SHORT(fy); fwd[2] := SHORT(fz);
		right[0] := SHORT(rx); right[1] := 0; right[2] := SHORT(rz);
		upv[0] := SHORT(ux); upv[1] := SHORT(uy); upv[2] := SHORT(uz);
		p0[0] := SHORT(th * aspect); p0[1] := SHORT(th);
		Gl.Disable(Gl.GL_DEPTH_TEST);
		Glx.UseProgram(prog);
		Glx.Uniform3fv(loc[0], 1, SYSTEM.ADR(fwd)); Glx.Uniform3fv(loc[1], 1, SYSTEM.ADR(right)); Glx.Uniform3fv(loc[2], 1, SYSTEM.ADR(upv));
		Glx.Uniform3fv(loc[3], 1, SYSTEM.ADR(sun)); Glx.Uniform3fv(loc[4], 1, SYSTEM.ADR(moon)); Glx.Uniform3fv(loc[5], 1, SYSTEM.ADR(hor));
		Glx.Uniform3fv(loc[6], 1, SYSTEM.ADR(zen)); Glx.Uniform3fv(loc[7], 1, SYSTEM.ADR(glow)); Glx.Uniform3fv(loc[8], 1, SYSTEM.ADR(tint));
		Glx.Uniform3fv(loc[9], 1, SYSTEM.ADR(cloud)); Glx.Uniform3fv(loc[10], 1, SYSTEM.ADR(sr0)); Glx.Uniform3fv(loc[11], 1, SYSTEM.ADR(sr1));
		Glx.Uniform3fv(loc[12], 1, SYSTEM.ADR(sr2)); Glx.Uniform4fv(loc[13], 1, SYSTEM.ADR(p0));
		Glx.Uniform4fv(loc[14], 1, SYSTEM.ADR(p1));
		Glx.BindVertexArray(vao);
		Gl.DrawArrays(Gl.GL_TRIANGLES, 0, 3);
		Gl.Enable(Gl.GL_DEPTH_TEST)
	END Draw;

BEGIN
	ready := FALSE; cover := 0.5
END Gl3dSky.
