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
	Автобусы (ObxTraffic, ADR 0078) — длинные коробки цвета маршрута, остановки — столбы с синей табличкой, пешеходы (ObxTrafficPed) — фигуры у камеры.
	Мировые координаты: X — восток, Y — вверх, Z — на юг (север — минус Z); метры от юго-западного угла карты.

	Камера свободного полёта: WASD — по взгляду и вбок, Space и LShift — вверх и вниз, Q — в четыре раза быстрее,
		курс и наклон, колесо — приближение вдоль взгляда; скорость растёт с высотой. Клавиши 1, 2, 3 — скорость времени (шаг
	мира каждый 4-й, 2-й, каждый кадр: 3,75, 7,5 и 15 модельных секунд на секунду), H — подсветка дорог, N — звук (гул, моторы, гудки, птицы, ветер; Gl3dAudio), Esc — отпустить захват мыши, F10 или закрытие окна — выход.

	Команды (консольная версия, нужен экран или SDL_VIDEODRIVER=offscreen, главная нить):
	  Gl3dTraffic.Run    — просмотр до F10 или закрытия окна (5000 машин);
	  Gl3dTraffic.RunWith(машин, нитей) — то же с числом машин и рабочих нитей шага мира (ADR 0148);
	  Gl3dTraffic.Snap   — кадры 1280x720 Gl3d/traffic-high.ppm (с высоты) и Gl3d/traffic-low.ppm (над улицей) и traffic-x3.ppm (низко, вертикальный масштаб ×3), traffic-dawn/-night/-night-high.ppm (утро, вечер, ночь) после 600 шагов мира;
	  Gl3dTraffic.Bench  — мс на кадр (с glFinish), машин, шагов мира в секунду.
	Шаг мира на рабочих нитях ActorV — StartThreads (ADR 0138, с жителями — 0148): кадр рисует, пока нити считают шаг.
	GUI-версия BlackBox (60 кадров/с): Gl3dTrafficGui.
**)

	IMPORT SYSTEM, Kernel, Log, Math, Dialog, Strings, ActorV, Gl := Gl3dGl, Glf := Gl3dGlf, Glx := Gl3dGlx, Shader := Gl3dShader, Win := Gl3dWin, Mem := Gl3dMem,
		Sdl := Gl3dSdl, Aud := Gl3dAudio, City := Gl3dCity0, Map := ObxTrafficMap, Bld := ObxTrafficBld, Dem := ObxTrafficDem, Sun := ObxSun, Sky := Gl3dSky, Lc := ObxTrafficLc, T := ObxTraffic, Bus := ObxTrafficBus, Ped := ObxTrafficPed;

	CONST
		latDeg = 54.513; lonDeg = 36.261;	(* Калуга *)
		W* = 1280; H* = 720;
		Floats = 9; Stride = 36;
		LaneW = 3.2; Gap = 0.4;
		StepSec = 0.25; MaxCars* = 200000; MaxHeat = 120000; MaxLamps = 4000; PieceLen = 25.0; ChunkCells = 20; MaxLit = 1500; HudVerts = 120000; MaxBoxes = 8000; MaxPts = MaxCars; InstStride = 32; BoxDist = 1500.0; PtDist = 14000.0;
		MaxBuses = 1500; MaxPeds = 3000; MaxPosts = 900; BusDist = 3000.0; PedDist = 350.0; PostDist = 700.0;
		DynVerts = MaxHeat * 6 + MaxLamps * 60 + MaxLit * 120 + HudVerts + MaxBuses * 90 + MaxPeds * 30 + MaxPosts * 60;
		DrawDist = 3000.0;
		Pi = 3.14159265358979;
		MouseK = 0.0025;

		VS = "#version 330 core" + 0AX
			+ "layout(location=0) in vec3 aPos; layout(location=1) in vec3 aNrm; layout(location=2) in vec3 aCol;" + 0AX
			+ "uniform mat4 uVP; uniform float uVz; out vec3 vPos; out vec3 vNrm; out vec3 vCol;" + 0AX
			+ "void main() { vec3 p = vec3(aPos.x, aPos.y * uVz, aPos.z); vPos = p; vNrm = aNrm; vCol = aCol; gl_Position = uVP * vec4(p, 1.0); }";

		FS = "#version 330 core" + 0AX
			+ "in vec3 vPos; in vec3 vNrm; in vec3 vCol; uniform vec3 uLight; uniform vec3 uEye; uniform float uWin; uniform float uTer; uniform float uVz; uniform vec3 uAmb; uniform vec3 uSunCol; uniform vec3 uSky; uniform float uNight; out vec4 oCol;" + 0AX
			+ "uniform sampler2D uLc; uniform vec3 uLcInfo;" + 0AX
			+ "float hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }" + 0AX
			+ "float vnoise(vec2 p) { vec2 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);" + 0AX
			+ " return mix(mix(hash(i), hash(i + vec2(1.0, 0.0)), f.x), mix(hash(i + vec2(0.0, 1.0)), hash(i + vec2(1.0, 1.0)), f.x), f.y); }" + 0AX
			+ "vec3 lcCol(int k, vec2 p) {" + 0AX
			+ " float n = 0.55 * vnoise(p * 0.12) + 0.45 * vnoise(p * 0.7);" + 0AX
			+ " if (k == 1) return vec3(0.15, 0.33, 0.58) * (0.9 + 0.2 * vnoise(p * 0.05));" + 0AX
			+ " if (k == 2) return vec3(0.10, 0.27, 0.11) * (0.65 + 0.7 * vnoise(p * 0.35));" + 0AX
			+ " if (k == 3) return vec3(0.36, 0.55, 0.22) * (0.85 + 0.3 * n);" + 0AX
			+ " if (k == 4) return vec3(0.47, 0.50, 0.38) * (0.9 + 0.2 * n);" + 0AX
			+ " if (k == 5) return vec3(0.46, 0.45, 0.43) * (0.9 + 0.2 * n);" + 0AX
			+ " if (k == 6) { float s = 0.5 + 0.5 * sin((p.x * 0.8 + p.y * 0.3) * 0.5 + n * 3.0); return mix(vec3(0.62, 0.55, 0.30), vec3(0.50, 0.52, 0.25), s); }" + 0AX
			+ " if (k == 7) return vec3(0.28, 0.38, 0.26) * (0.85 + 0.3 * n);" + 0AX
			+ " return vec3(0.42, 0.50, 0.28) * (0.85 + 0.3 * n); }" + 0AX
			+ "vec4 lcBlend(vec2 p) {" + 0AX
			+ " vec2 t = p / uLcInfo.z - 0.5; ivec2 i0 = ivec2(floor(t)); vec2 f = fract(t); ivec2 sz = ivec2(uLcInfo.xy); vec4 acc = vec4(0.0);" + 0AX
			+ " for (int dy = 0; dy < 2; dy++) for (int dx = 0; dx < 2; dx++) {" + 0AX
			+ "  ivec2 ij = clamp(i0 + ivec2(dx, dy), ivec2(0), sz - 1); int k = int(texelFetch(uLc, ij, 0).r * 255.0 + 0.5);" + 0AX
			+ "  float w = (dx == 0 ? 1.0 - f.x : f.x) * (dy == 0 ? 1.0 - f.y : f.y); acc += w * vec4(lcCol(k, p), k == 1 ? 1.0 : 0.0); }" + 0AX
			+ " return acc; }" + 0AX
			+ "void main() {" + 0AX
			+ " float nl = length(vNrm); vec3 n = vNrm / max(nl, 0.0001); vec3 c = vCol;" + 0AX
			+ " if (nl < 0.5) { oCol = vec4(c, 1.0); return; }" + 0AX
			+ " if (uTer > 0.5) {" + 0AX
			+ "  n = normalize(cross(dFdx(vPos), dFdy(vPos)));" + 0AX
			+ "  if (uLcInfo.x > 0.5) { vec4 lc = lcBlend(vec2(vPos.x, -vPos.z)); c = lc.rgb;" + 0AX
			+ "   c = mix(c, vec3(0.45, 0.38, 0.30), smoothstep(0.2, 0.5, 1.0 - n.y) * (1.0 - lc.a));" + 0AX
			+ "   n = normalize(mix(n, vec3(0.0, 1.0, 0.0), lc.a)); } }" + 0AX
			+ " float win = 0.0; vec2 wc = vec2(0.0);" + 0AX
			+ " if (uWin > 0.5 && abs(n.y) < 0.5) {" + 0AX
			+ "  vec2 q = vec2((vPos.x + vPos.z) * 0.33, vPos.y / uVz * 0.3); vec2 w = fract(q); wc = floor(q);" + 0AX
			+ "  if (w.x > 0.2 && w.x < 0.75 && w.y > 0.3 && w.y < 0.8) { win = 1.0; c = mix(c, vec3(0.95, 0.85, 0.5), 0.5); } }" + 0AX
			+ " float d = max(dot(n, normalize(uLight)), 0.0);" + 0AX
			+ " c *= uAmb + uSunCol * d;" + 0AX
			+ " if (win > 0.5 && hash(wc + floor(vPos.xz * 0.02)) < 0.42) c = mix(c, vec3(1.0, 0.8, 0.4), uNight);" + 0AX
			+ " float fog = clamp(length(vPos - uEye) / 12000.0, 0.0, 1.0);" + 0AX
			+ " oCol = vec4(mix(c, uSky, fog * fog), 1.0); }";

		VSI = "#version 330 core" + 0AX
			+ "layout(location=0) in vec3 aPos; layout(location=1) in vec3 aNrm;" + 0AX
			+ "layout(location=2) in vec3 aIp; layout(location=3) in vec3 aIf; layout(location=4) in vec4 aIc;" + 0AX
			+ "uniform mat4 uVP; out vec3 vPos; out vec3 vNrm; out vec3 vCol;" + 0AX
			+ "void main() {" + 0AX
			+ " vec3 f = vec3(aIf.x, 0.0, aIf.y); vec3 r = vec3(-aIf.y, 0.0, aIf.x); float s = aIf.z;" + 0AX
			+ " vec3 l = vec3(aPos.x * 2.25 * s, aPos.y * 1.5 * s, aPos.z * 0.9 * s);" + 0AX
			+ " vec3 p = aIp + f * l.x + r * l.z + vec3(0.0, l.y, 0.0);" + 0AX
			+ " vPos = p; vNrm = f * aNrm.x + r * aNrm.z + vec3(0.0, aNrm.y, 0.0);" + 0AX
			+ " vCol = aIc.rgb * (1.0 + 0.15 * aNrm.y - 0.1 * abs(aNrm.z) - 0.2 * max(-aNrm.x, 0.0));" + 0AX
			+ " gl_Position = uVP * vec4(p, 1.0); }";

		VSP = "#version 330 core" + 0AX
			+ "layout(location=2) in vec3 aIp; layout(location=4) in vec4 aIc; uniform mat4 uVP; out vec3 vCol;" + 0AX
			+ "void main() { vec4 q = uVP * vec4(aIp, 1.0); gl_Position = q; gl_PointSize = clamp(1800.0 / max(q.w, 1.0), 2.0, 6.0); vCol = aIc.rgb; }";

		FSP = "#version 330 core" + 0AX
			+ "in vec3 vCol; uniform float uNight; uniform vec3 uSky; out vec4 oCol;" + 0AX
			+ "void main() { oCol = vec4(mix(vCol * (0.75 + 0.25 * uNight), uSky, 0.15), 1.0); }";

	TYPE
		HudText* = RECORD	(** строки счётчиков табло (HudLines): n строк, у каждой цвет (0 жители, 1 машины, 2 автобусы, 3 пешеходы, 4 служебное) **)
			n*: INTEGER;
			s*: ARRAY 20 OF ARRAY 40 OF CHAR;
			col*: ARRAY 20 OF INTEGER
		END;
		Buf = RECORD vao, vbo, nVerts: INTEGER END;

	VAR
		sta, dyn, bld, ter: Buf;
		progI, progP, boxVbo, instVbo, vaoBox, vaoPts: INTEGER; instMem: SYSTEM.ADDRESS; instBytes: LONGINT; nBox, nPts: INTEGER;
		nPtsDrawn-: INTEGER;
		cellFirst, cellN, terFirst, terN: POINTER TO ARRAY OF INTEGER; cw, chh, tcw, tch: INTEGER; locWin, locTer, locVz, locLc, locLcInfo, lcTex: INTEGER; hasBld, hasDem, hasLc: BOOLEAN;
		vz-: REAL;	(* вертикальный масштаб: 1 — как есть, 3 — рельеф и здания втрое выше (клавиша V) *)
		ribLim: INTEGER;
		nBldDrawn-: INTEGER;	(* зданий в нарисованных ячейках на последнем кадре *)
		prog, locVP, locLight, locEye: INTEGER;
		vmem: SYSTEM.ADDRESS; vf: Mem.Floats; wi: INTEGER; dynMem: SYSTEM.ADDRESS; dynBytes: LONGINT;
		built: BOOLEAN;
		cx, cy, cz, yaw, pitch: REAL;
		vp: ARRAY 16 OF SHORTREAL; lcInfo: ARRAY 3 OF SHORTREAL; ortho: ARRAY 16 OF SHORTREAL; fontChars: ARRAY 96 OF CHAR; fontTab: ARRAY 1400 OF CHAR; sunCol, amb, sky: ARRAY 3 OF SHORTREAL; nightK: SHORTREAL; helpOn: BOOLEAN; fpsT: REAL; utDays: REAL; fpsN, fpsShown, msTenths, carEx, carMeso, carPark, fDrv, fStart, fBg, fPark, busEx, busMeso, busStop: INTEGER; cen: T.Census; locAmb, locSunCol, locSky, locNight: INTEGER;
		emis: BOOLEAN; hudFirst: INTEGER;
		extraMin-: REAL;	(* прибавка к часам клавишей T, минуты *)
		clockMin-: REAL;	(* часы модели: минуты от местной полуночи начального дня *)
		dayOff-: INTEGER;	(* дней от начальной даты *)
		elevDeg, azimDeg: REAL;	(* солнце сейчас *)
		riseMin, setMin: REAL; light, eye: ARRAY 3 OF SHORTREAL;
		heat-: BOOLEAN;	(* подсветка дорог по скорости потока *)
		speedLevel-: INTEGER;	(* ход времени: 0 пауза, 1 x1 (реальное время), 2 x10, 3 x60, 4 x600 *)
		stepsN, realX: INTEGER;	(* шагов мира за полсекунды; фактический ход (модельных секунд в секунду) *)
		debt: REAL;	(* модельных секунд, которые осталось отсчитать (набегает dt * множитель, шаг модели 0,25 с) *)
		frame: INTEGER;
		nCarsDrawn-: INTEGER;
		threads-: INTEGER;	(* рабочих нитей ActorV, на которых идёт шаг мира (StartThreads); 0 — последовательно *)
		nBusDrawn-, nPedDrawn-, nPostDrawn-: INTEGER;	(* автобусов, пешеходов, столбов остановок нарисовано на последнем кадре *)
		aCars: ARRAY 12 OF Aud.Car; aIdx: ARRAY 12 OF INTEGER; aN: INTEGER;	(* звук: ближайшие машины (Gl3dAudio) *)
		sx, sz: ARRAY 262 OF REAL;	(* ломаная ребра в мировых координатах *)

	(* --- вершины ----------------------------------------------------------------------- *)

	PROCEDURE Vtx6 (x, y, z, nx, ny, nz: REAL);
	BEGIN
		vf[wi] := SHORT(x); vf[wi + 1] := SHORT(y); vf[wi + 2] := SHORT(z);
		vf[wi + 3] := SHORT(nx); vf[wi + 4] := SHORT(ny); vf[wi + 5] := SHORT(nz);
		INC(wi, 6)
	END Vtx6;

	PROCEDURE Vtx (x, y, z, nx, ny, nz, r, g, b: REAL);
	BEGIN
		IF emis THEN nx := 0; ny := 0; nz := 0 END;	(* нулевая нормаль — вершина светится, шейдер не затеняет *)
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

	PROCEDURE Ground (x, z: REAL): REAL;
	(* Высота земли в мировой точке (x, z), метры над самой низкой точкой карты. *)
	BEGIN
		RETURN Dem.GroundAt(x, -z)
	END Ground;

	PROCEDURE Ribbon (e: INTEGER; y, w, r, g, b, k: REAL);
	(* Лента вдоль участка e от Gap до Gap + w вправо от оси, посаженная на рельеф: ломаная режется на куски не длиннее PieceLen,
		высота каждого угла — земля * k + y * k (k = 1 для статического буфера, там масштаб ставит шейдер; в динамическом — vz). *)
		VAR n, kk, m, q: INTEGER; dx, dz, l, rx, rz, o0, o1, t0, t1: REAL; ax, az, bx, bz, cx2, cz2, dx2, dz2: REAL;
	BEGIN
		Polyline(e, n);
		o0 := Gap; o1 := Gap + w;
		FOR kk := 0 TO n - 2 DO
			dx := sx[kk + 1] - sx[kk]; dz := sz[kk + 1] - sz[kk]; l := Math.Sqrt(dx * dx + dz * dz);
			IF l > 0.01 THEN
				m := SHORT(ENTIER(l / PieceLen)) + 1;
				rx := -dz / l; rz := dx / l;	(* вправо при взгляде вдоль (dx, dz): Z на юг, поэтому (-dz, dx) *)
				FOR q := 0 TO m - 1 DO
					IF wi + 6 * Floats <= ribLim THEN
						t0 := q / m; t1 := (q + 1) / m;
						ax := sx[kk] + dx * t0 + rx * o0; az := sz[kk] + dz * t0 + rz * o0;
						bx := sx[kk] + dx * t0 + rx * o1; bz := sz[kk] + dz * t0 + rz * o1;
						cx2 := sx[kk] + dx * t1 + rx * o1; cz2 := sz[kk] + dz * t1 + rz * o1;
						dx2 := sx[kk] + dx * t1 + rx * o0; dz2 := sz[kk] + dz * t1 + rz * o0;
						Vtx(ax, Ground(ax, az) * k + y * k, az, 0, 1, 0, r, g, b);
						Vtx(bx, Ground(bx, bz) * k + y * k, bz, 0, 1, 0, r, g, b);
						Vtx(cx2, Ground(cx2, cz2) * k + y * k, cz2, 0, 1, 0, r, g, b);
						Vtx(ax, Ground(ax, az) * k + y * k, az, 0, 1, 0, r, g, b);
						Vtx(cx2, Ground(cx2, cz2) * k + y * k, cz2, 0, 1, 0, r, g, b);
						Vtx(dx2, Ground(dx2, dz2) * k + y * k, dz2, 0, 1, 0, r, g, b)
					END
				END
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

	PROCEDURE RibbonPieces (e: INTEGER): INTEGER;
	(* Сколько кусков даст Ribbon для участка e. *)
		VAR n, k, c: INTEGER; dx, dz, l: REAL;
	BEGIN
		Polyline(e, n); c := 0;
		FOR k := 0 TO n - 2 DO
			dx := sx[k + 1] - sx[k]; dz := sz[k + 1] - sz[k]; l := Math.Sqrt(dx * dx + dz * dz);
			IF l > 0.01 THEN INC(c, SHORT(ENTIER(l / PieceLen)) + 1) END
		END;
		RETURN c
	END RibbonPieces;

	PROCEDURE BuildStatic;
		VAR e, segs: INTEGER; bytes: LONGINT; r, g, b: REAL;
	BEGIN
		segs := 0;
		FOR e := 0 TO Map.ne - 1 DO INC(segs, RibbonPieces(e)) END;
		bytes := (LONG(segs) * 6 + 6) * Stride;
		vmem := Mem.Alloc(bytes); ASSERT(vmem # 0, 100);
		vf := Mem.AsFloats(vmem); wi := 0; ribLim := MAX(INTEGER);
		Quad(-2000, -2, 2000, Map.mapW + 2000, -2, 2000, Map.mapW + 2000, -2, -Map.mapH - 2000, 0, 1, 0, 0.17, 0.21, 0.16);
		FOR e := 0 TO Map.ne - 1 DO
			ClassColor(Map.ecls[e], r, g, b);
			Ribbon(e, 0.1, LaneW * Map.elanes[e], r, g, b, 1)
		END;
		sta.nVerts := wi DIV Floats;
		ASSERT(LONG(wi) * 4 <= bytes, 101);
		Upload(sta, vmem, LONG(wi) * 4, Glx.GL_STATIC_DRAW);
		Mem.Free(vmem, bytes); vmem := 0
	END BuildStatic;

	(* --- рельеф --------------------------------------------------------------------------- *)

	PROCEDURE TerColor (h: REAL; OUT r, g, b: REAL);
	(* Цвет поверхности по высоте над самой низкой точкой: низ (пойма Оки) — тёмно-зелёный, верх — светлее и суше. *)
		VAR t: REAL;
	BEGIN
		t := h / 140.0; IF t > 1 THEN t := 1 END;
		r := 0.20 + 0.32 * t; g := 0.34 + 0.18 * t; b := 0.17 + 0.14 * t
	END TerColor;

	PROCEDURE BuildTerrain;
	(* Поверхность сеткой треугольников: клетка делится диагональю (i + 1, j) - (i, j + 1), как в Dem.GroundAt. Куски по ChunkCells
		клеток, чтобы рисовать по расстоянию. Нормали из вершин не нужны: шейдер берёт нормаль грани по производным. *)
		VAR ci, cj, i, j, i0, i1, j0, j1: INTEGER; bytes: LONGINT; h00, h10, h01, h11, x0, x1, z0, z1, r, g, b: REAL; st: REAL;
			chunk: INTEGER;
	BEGIN
		st := Dem.step;
		bytes := (6 * LONG(Dem.cols - 1) * (Dem.rows - 1) + 6) * Stride;
		vmem := Mem.Alloc(bytes); ASSERT(vmem # 0, 106);
		vf := Mem.AsFloats(vmem); wi := 0;
		tcw := (Dem.cols - 2) DIV ChunkCells + 1; tch := (Dem.rows - 2) DIV ChunkCells + 1;
		NEW(terFirst, tcw * tch); NEW(terN, tcw * tch);
		FOR cj := 0 TO tch - 1 DO
			FOR ci := 0 TO tcw - 1 DO
				chunk := cj * tcw + ci; terFirst[chunk] := wi DIV Floats;
				i0 := ci * ChunkCells; i1 := i0 + ChunkCells; IF i1 > Dem.cols - 1 THEN i1 := Dem.cols - 1 END;
				j0 := cj * ChunkCells; j1 := j0 + ChunkCells; IF j1 > Dem.rows - 1 THEN j1 := Dem.rows - 1 END;
				FOR j := j0 TO j1 - 1 DO
					FOR i := i0 TO i1 - 1 DO
						h00 := Dem.Node(i, j); h10 := Dem.Node(i + 1, j); h01 := Dem.Node(i, j + 1); h11 := Dem.Node(i + 1, j + 1);
						x0 := i * st; x1 := (i + 1) * st; z0 := -(j * st); z1 := -((j + 1) * st);
						TerColor((h00 + h10 + h01) / 3, r, g, b);
						Vtx(x0, h00, z0, 0, 1, 0, r, g, b); Vtx(x0, h01, z1, 0, 1, 0, r, g, b); Vtx(x1, h10, z0, 0, 1, 0, r, g, b);
						TerColor((h11 + h10 + h01) / 3, r, g, b);
						Vtx(x1, h10, z0, 0, 1, 0, r, g, b); Vtx(x0, h01, z1, 0, 1, 0, r, g, b); Vtx(x1, h11, z1, 0, 1, 0, r, g, b)
					END
				END;
				terN[chunk] := wi DIV Floats - terFirst[chunk]
			END
		END;
		ter.nVerts := wi DIV Floats;
		ASSERT(LONG(wi) * 4 <= bytes, 107);
		Upload(ter, vmem, LONG(wi) * 4, Glx.GL_STATIC_DRAW);
		Mem.Free(vmem, bytes); vmem := 0
	END BuildTerrain;

	PROCEDURE BuildLandCover;
	(* Покров земли (ObxTrafficLc) — текстура одного канала, класс в байте; шейдер сам красит и смешивает соседние тексели. *)
		VAR res: INTEGER;
	BEGIN
		Lc.Load(Lc.defPath, res); hasLc := (res = Lc.ok) & hasDem;
		IF hasLc THEN
			Gl.PixelStorei(Gl.GL_UNPACK_ALIGNMENT, 1);
			Gl.GenTextures(1, SYSTEM.ADR(lcTex)); Gl.BindTexture(Gl.GL_TEXTURE_2D, lcTex);
			Gl.TexParameteri(Gl.GL_TEXTURE_2D, Gl.GL_TEXTURE_MIN_FILTER, Gl.GL_NEAREST);
			Gl.TexParameteri(Gl.GL_TEXTURE_2D, Gl.GL_TEXTURE_MAG_FILTER, Gl.GL_NEAREST);
			Gl.TexParameteri(Gl.GL_TEXTURE_2D, Gl.GL_TEXTURE_WRAP_S, Gl.GL_CLAMP_TO_EDGE);
			Gl.TexParameteri(Gl.GL_TEXTURE_2D, Gl.GL_TEXTURE_WRAP_T, Gl.GL_CLAMP_TO_EDGE);
			Gl.TexImage2D(Gl.GL_TEXTURE_2D, 0, Gl.GL_RED, Lc.cols, Lc.rows, 0, Gl.GL_RED, Gl.GL_UNSIGNED_BYTE, SYSTEM.ADR(Lc.cls[0]))
		ELSE Log.String("Gl3dTraffic: покрова земли нет (Obx/Rsrc/Traffic/kaluga.lc), res "); Log.Int(res); Log.Ln
		END
	END BuildLandCover;

	(* --- здания --------------------------------------------------------------------------- *)

	PROCEDURE Cross (ax, ay, bx, by, cx2, cy2: INTEGER): LONGINT;
	BEGIN
		RETURN LONG(bx - ax) * (cy2 - ay) - LONG(by - ay) * (cx2 - ax)
	END Cross;

	PROCEDURE Roof (b: INTEGER; y: REAL; r, g, bl: REAL);
	(* Крыша: контур против часовой стрелки режется на треугольники «ушами»; если ухо не нашлось (самопересечение), веер. *)
		VAR idx: ARRAY 256 OF INTEGER; n, i, j, a, c, d, f, k: INTEGER; found, inside: BOOLEAN; c1, c2, c3: LONGINT;
	BEGIN
		n := Bld.bn[b]; f := Bld.bv[b];
		FOR i := 0 TO n - 1 DO idx[i] := f + i END;
		WHILE n > 3 DO
			found := FALSE; i := 0;
			WHILE (i < n) & ~found DO
				a := idx[(i + n - 1) MOD n]; d := idx[i]; c := idx[(i + 1) MOD n];
				IF Cross(Bld.vx[a], Bld.vy[a], Bld.vx[d], Bld.vy[d], Bld.vx[c], Bld.vy[c]) > 0 THEN
					inside := FALSE; j := 0;
					WHILE (j < n) & ~inside DO
						k := idx[j];
						IF (k # a) & (k # d) & (k # c) THEN
							c1 := Cross(Bld.vx[a], Bld.vy[a], Bld.vx[d], Bld.vy[d], Bld.vx[k], Bld.vy[k]);
							c2 := Cross(Bld.vx[d], Bld.vy[d], Bld.vx[c], Bld.vy[c], Bld.vx[k], Bld.vy[k]);
							c3 := Cross(Bld.vx[c], Bld.vy[c], Bld.vx[a], Bld.vy[a], Bld.vx[k], Bld.vy[k]);
							IF (c1 >= 0) & (c2 >= 0) & (c3 >= 0) THEN inside := TRUE END
						END;
						INC(j)
					END;
					IF ~inside THEN
						found := TRUE;
						Vtx(Bld.vx[a], y, -Bld.vy[a], 0, 1, 0, r, g, bl); Vtx(Bld.vx[d], y, -Bld.vy[d], 0, 1, 0, r, g, bl);
						Vtx(Bld.vx[c], y, -Bld.vy[c], 0, 1, 0, r, g, bl);
						FOR j := i TO n - 2 DO idx[j] := idx[j + 1] END; DEC(n)
					END
				END;
				IF ~found THEN INC(i) END
			END;
			IF ~found THEN	(* веер от первой вершины *)
				FOR j := 1 TO n - 2 DO
					Vtx(Bld.vx[idx[0]], y, -Bld.vy[idx[0]], 0, 1, 0, r, g, bl);
					Vtx(Bld.vx[idx[j]], y, -Bld.vy[idx[j]], 0, 1, 0, r, g, bl);
					Vtx(Bld.vx[idx[j + 1]], y, -Bld.vy[idx[j + 1]], 0, 1, 0, r, g, bl)
				END;
				n := 0
			END
		END;
		IF n = 3 THEN
			FOR j := 0 TO 2 DO Vtx(Bld.vx[idx[j]], y, -Bld.vy[idx[j]], 0, 1, 0, r, g, bl) END
		END
	END Roof;

	PROCEDURE BuildBuildings;
	(* Все здания одним буфером: стены призмой, крыша; порядок по ячейкам 500 м, чтобы рисовать ячейки по расстоянию. *)
		VAR i, k, f, c, n, a, b2, cellNo, last: INTEGER; bytes: LONGINT; h, x0, z0, x1, z1, dx, dz, l, r, g, bl, v, top, base, gh: REAL; verts: LONGINT;
	BEGIN
		verts := 9 * LONG(Bld.nv) - 6 * LONG(Bld.nb);
		bytes := (verts + 64) * Stride;
		vmem := Mem.Alloc(bytes); ASSERT(vmem # 0, 104);
		vf := Mem.AsFloats(vmem); wi := 0;
		cw := Bld.mapW DIV 500 + 1; chh := Bld.mapH DIV 500 + 1;
		NEW(cellFirst, cw * chh); NEW(cellN, cw * chh);
		FOR i := 0 TO cw * chh - 1 DO cellFirst[i] := 0; cellN[i] := 0 END;
		last := -1;
		FOR i := 0 TO Bld.nb - 1 DO
			cellNo := Bld.by[i] DIV 500 * cw + Bld.bx[i] DIV 500;
			IF cellNo # last THEN
				IF last >= 0 THEN cellN[last] := wi DIV Floats - cellFirst[last] END;
				cellFirst[cellNo] := wi DIV Floats; last := cellNo
			END;
			f := Bld.bv[i]; n := Bld.bn[i]; h := Bld.bh[i] * 0.5;
			base := Ground(Bld.bx[i], -Bld.by[i]);	(* основание — самая низкая земля под контуром, тогда на склоне нет зазора *)
			FOR k := 0 TO n - 1 DO gh := Ground(Bld.vx[f + k], -Bld.vy[f + k]); IF gh < base THEN base := gh END END;
			top := base + h;
			v := ((Bld.bid[i] DIV 7) MOD 100) / 100.0;	(* оттенок от номера пути OSM: детерминирован *)
			CASE Bld.bkind[i] OF
			0: r := 0.70 + 0.2 * v; g := 0.62 + 0.15 * v; bl := 0.52 + 0.1 * v
			| 1: r := 0.50 + 0.1 * v; g := 0.56 + 0.1 * v; bl := 0.66 + 0.1 * v
			| 2: r := 0.92; g := 0.76; bl := 0.30
			ELSE r := 0.82; g := 0.46; bl := 0.40
			END;
			FOR k := 0 TO n - 1 DO
				a := f + k; b2 := f + (k + 1) MOD n;
				x0 := Bld.vx[a]; z0 := -Bld.vy[a]; x1 := Bld.vx[b2]; z1 := -Bld.vy[b2];
				dx := Bld.vx[b2] - Bld.vx[a]; dz := Bld.vy[b2] - Bld.vy[a]; l := Math.Sqrt(dx * dx + dz * dz);
				IF l > 0.01 THEN
					Quad(x0, base, z0, x1, base, z1, x1, top, z1, dz / l, 0, dx / l, r, g, bl)	(* внешняя нормаль: (dy, dx) в мировых осях *)
				END
			END;
			Roof(i, top, r * 0.8, g * 0.8, bl * 0.8)
		END;
		IF last >= 0 THEN cellN[last] := wi DIV Floats - cellFirst[last] END;
		bld.nVerts := wi DIV Floats;
		ASSERT(LONG(wi) * 4 <= bytes, 105);
		Upload(bld, vmem, LONG(wi) * 4, Glx.GL_STATIC_DRAW);
		Mem.Free(vmem, bytes); vmem := 0
	END BuildBuildings;

	(* --- часы, солнце, небо ------------------------------------------------------------------- *)

	PROCEDURE DayNumber (y, m, d: INTEGER): INTEGER;
	(* Юлианское число дня (полдень) по григорианскому календарю. *)
		VAR a, b: INTEGER;
	BEGIN
		a := (14 - m) DIV 12; b := y + 4800 - a;
		RETURN d + (153 * (m + 12 * a - 3) + 2) DIV 5 + 365 * b + b DIV 4 - b DIV 100 + b DIV 400 - 32045
	END DayNumber;

	PROCEDURE FromDayNumber (n: INTEGER; OUT y, m, d: INTEGER);
		VAR a, b, c, dd, e, mm: INTEGER;
	BEGIN
		a := n + 32044; b := (4 * a + 3) DIV 146097; c := a - 146097 * b DIV 4;
		dd := (4 * c + 3) DIV 1461; e := c - 1461 * dd DIV 4; mm := (5 * e + 2) DIV 153;
		d := e - (153 * mm + 2) DIV 5 + 1; m := mm + 3 - 12 * (mm DIV 10); y := 100 * b + dd - 4800 + mm DIV 10
	END FromDayNumber;

	PROCEDURE SunPos (day: INTEGER; minLocal: REAL; OUT elev, azim: REAL);
	(* Положение Солнца (ObxSun, NOAA) на местные минуты дня day (юлианское число); рефракция входит в высоту.
		Пояс берёт ObxSun.Zone по координатам Калуги. *)
		VAR ld, tz: INTEGER; u, g: REAL; approx: BOOLEAN; nm: ARRAY 32 OF CHAR;
	BEGIN
		ld := day - 2440588;
		Sun.Zone(latDeg, lonDeg, ld, tz, approx, nm);
		u := ld + (minLocal - tz) / 1440; utDays := u;
		Sun.Position(latDeg, lonDeg, u, azim, g);
		elev := g + Sun.Refraction(g)
	END SunPos;

	PROCEDURE SunRiseSet (day: INTEGER; OUT rise, set: REAL);
	(* Восход и закат местной даты (ObxSun.Times, зенит 90,833 градуса). *)
		VAR ld, tz, kind: INTEGER; noon: REAL; approx: BOOLEAN; nm: ARRAY 32 OF CHAR;
	BEGIN
		ld := day - 2440588;
		Sun.Zone(latDeg, lonDeg, ld, tz, approx, nm);
		Sun.Times(latDeg, lonDeg, ld, tz, rise, noon, set, kind)
	END SunRiseSet;

	PROCEDURE Clamp01 (x: REAL): REAL;
	BEGIN
		IF x < 0 THEN RETURN 0 ELSIF x > 1 THEN RETURN 1 ELSE RETURN x END
	END Clamp01;

	PROCEDURE UpdateSky;
	(* Часы модели, положение солнца, цвет и яркость света и неба по высоте солнца. *)
		VAR sec: REAL; k, warm, ce, e, a, lx, ly, lz, l: REAL; i: INTEGER; dn, d0: INTEGER; sw: REAL;
	BEGIN
		sec := T.tick * 0.25;
		clockMin := T.startTod / 60.0 + sec / 60 + extraMin;
		dayOff := SHORT(ENTIER(clockMin / 1440)); clockMin := clockMin - 1440 * dayOff;
		d0 := DayNumber(2026, 12, 2) + dayOff;
		SunPos(d0, clockMin, elevDeg, azimDeg);
		SunRiseSet(d0, riseMin, setMin);
		e := elevDeg; k := Clamp01((e + 6) / 16); k := k * k * (3 - 2 * k);
		warm := Clamp01(1 - ABS(e - 3) / 9);
		sw := warm * 0.6;
		sunCol[0] := SHORT(k * (1.0 - 0.0 * sw)); sunCol[1] := SHORT(k * (0.96 - 0.42 * sw)); sunCol[2] := SHORT(k * (0.88 - 0.58 * sw));
		sunCol[0] := sunCol[0] + SHORT((1 - k) * 0.05); sunCol[1] := sunCol[1] + SHORT((1 - k) * 0.07); sunCol[2] := sunCol[2] + SHORT((1 - k) * 0.12);	(* луна *)
		amb[0] := SHORT(0.15 + (0.45 - 0.15) * k + 0.05 * warm); amb[1] := SHORT(0.18 + (0.48 - 0.18) * k + 0.02 * warm);
		amb[2] := SHORT(0.31 + (0.52 - 0.31) * k);
		sky[0] := SHORT(0.03 + (0.62 - 0.03) * k + 0.30 * warm * k); sky[1] := SHORT(0.05 + (0.72 - 0.05) * k + 0.10 * warm * k);
		sky[2] := SHORT(0.12 + (0.85 - 0.12) * k - 0.06 * warm * k);
		IF sky[0] > 1 THEN sky[0] := 1 END;
		nightK := SHORT(1 - k);
		IF e > -3 THEN
			ce := Math.Cos(e * Pi / 180);
			lx := Math.Sin(azimDeg * Pi / 180) * ce; ly := Math.Sin(e * Pi / 180); lz := -Math.Cos(azimDeg * Pi / 180) * ce;
			IF ly < 0.04 THEN ly := 0.04 END
		ELSE lx := Sky.moonDir[0]; ly := Sky.moonDir[1]; lz := Sky.moonDir[2]; IF ly < 0.3 THEN ly := 0.3 END	(* ночью свет — от Луны, не ниже 17 градусов *)
		END;
		l := 1 / Math.Sqrt(lx * lx + ly * ly + lz * lz);
		light[0] := SHORT(lx * l); light[1] := SHORT(ly * l); light[2] := SHORT(lz * l);
		FOR i := 0 TO 2 DO IF sunCol[i] > 1.2 THEN sunCol[i] := 1.2 END END;
		Sky.Update(utDays, latDeg, lonDeg, azimDeg, elevDeg, sky, T.tick * 0.25)
	END UpdateSky;

	PROCEDURE SetClock* (min: REAL);
	(** Поставить часы модели на минуты от местной полуночи начального дня (для снимков и проверок). *)
	BEGIN
		extraMin := min - T.startTod / 60.0 - T.tick * 0.25 / 60
	END SetClock;

	(* --- шрифт 5 x 7 для HUD ------------------------------------------------------------------ *)

	PROCEDURE HexVal (c: CHAR): INTEGER;
	BEGIN
		IF (c >= "0") & (c <= "9") THEN RETURN ORD(c) - 48 ELSE RETURN ORD(c) - 55 END
	END HexVal;

	PROCEDURE Fold (ch: CHAR): CHAR;
	(* Строчные — в прописные (латиница, кириллица, ё), русские буквы, похожие на латинские, — в латинские: шрифт 5 x 7 один на оба алфавита. *)
		VAR c: INTEGER;
	BEGIN
		c := ORD(ch);
		IF (c >= 97) & (c <= 122) THEN RETURN CHR(c - 32) END;
		IF c = 1105 THEN c := 1045 ELSIF c = 1025 THEN c := 1045 ELSIF (c >= 1072) & (c <= 1103) THEN c := c - 32 END;
		CASE c OF
			1040: RETURN "A" | 1042: RETURN "B" | 1045: RETURN "E" | 1050: RETURN "K" | 1052: RETURN "M" | 1053: RETURN "H"
		| 1054: RETURN "O" | 1056: RETURN "P" | 1057: RETURN "C" | 1058: RETURN "T" | 1061: RETURN "X"
		ELSE RETURN CHR(c)
		END
	END Fold;

	PROCEDURE GlyphRow (ch: CHAR; row: INTEGER): INTEGER;
	(* Строка row (0..6) символа ch: пять бит, старший — левый столбец; нет символа — 0. *)
		VAR i: INTEGER;
	BEGIN
		ch := Fold(ch);
		IF fontChars[0] = 0X THEN fontChars := "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789:.,-+/()=!?БГДЖЗИЙЛПУФЦЧШЩЪЫЬЭЮЯ"; fontTab := "0E11111F1111111E11111E11111E0E11101010110E1E11111111111E1F10101E10101F1F10101E1010100E11101711110F" +
				"1111111F1111110E04040404040E0702020202120C111214181412111010101010101F111B151511111111191513111111" +
				"0E11111111110E1E11111E1010100E11111115120D1E11111E1412110F10100E01011E1F0404040404041111111111110E" +
				"11111111110A0411111115151B1111110A040A111111110A040404041F01020408101F0E11131519110E040C040404040E" +
				"0E11010204081F1E01010E01011E02060A121F02021F101E0101110E0608101E11110E1F0102040808080E11110E11110E" +
				"0E11110F01020C000C0C000C0C0000000000000C0C000000000C04080000001F0000000004041F04040001020204080810" +
				"020408080804020804020202040800001F001F0000040404040400040E1101020400041F10101E11111E1F101010101010" +
				"0F090909091F111515150E1515151E01010E01011E111113151911110A111315191111070909090909111F111111111111" +
				"1111110F01110E040E1515150E0412121212121F011111110F0101011515151515151F15151515151F011808080E09090E" +
				"1111111D15151D1010101E11111E0E11010701110E1215151D1515120F11110F050911" END;
		i := 0;
		WHILE (i < LEN(fontChars$)) & (fontChars[i] # ch) DO INC(i) END;
		IF i >= LEN(fontChars$) THEN RETURN 0 END;
		RETURN HexVal(fontTab[i * 14 + row * 2]) * 16 + HexVal(fontTab[i * 14 + row * 2 + 1])
	END GlyphRow;

	PROCEDURE Rect (x0, y0, x1, y1, r, g, b: REAL);
	(* Прямоугольник в пикселях экрана, светится. *)
	BEGIN
		Vtx(x0, y0, 0, 0, 0, 0, r, g, b); Vtx(x1, y0, 0, 0, 0, 0, r, g, b); Vtx(x1, y1, 0, 0, 0, 0, r, g, b);
		Vtx(x0, y0, 0, 0, 0, 0, r, g, b); Vtx(x1, y1, 0, 0, 0, 0, r, g, b); Vtx(x0, y1, 0, 0, 0, 0, r, g, b)
	END Rect;

	PROCEDURE Text (x, y, sc: REAL; IN s: ARRAY OF CHAR; r, g, b: REAL);
	(* Строка s с левым верхним углом (x, y), пиксель шрифта — sc экранных пикселей. *)
		VAR i, row, col, bits: INTEGER; cx: REAL;
	BEGIN
		i := 0; cx := x;
		WHILE (i < LEN(s)) & (s[i] # 0X) DO
			FOR row := 0 TO 6 DO
				bits := GlyphRow(s[i], row);
				FOR col := 0 TO 4 DO
					IF ODD(bits DIV ASH(1, 4 - col)) THEN Rect(cx + col * sc, y + row * sc, cx + (col + 1) * sc, y + (row + 1) * sc, r, g, b) END
				END
			END;
			cx := cx + 6 * sc; INC(i)
		END
	END Text;

	PROCEDURE Two (VAR s: ARRAY OF CHAR; at, v: INTEGER);
	BEGIN
		s[at] := CHR(48 + v DIV 10 MOD 10); s[at + 1] := CHR(48 + v MOD 10)
	END Two;

	PROCEDURE Num (VAR s: ARRAY OF CHAR; at, width, v: INTEGER);
	(* Число v в поле из width цифр, ведущие пробелы. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := width - 1 TO 0 BY -1 DO
			IF (v > 0) OR (i = width - 1) THEN s[at + i] := CHR(48 + v MOD 10); v := v DIV 10 ELSE s[at + i] := " " END
		END
	END Num;

	PROCEDURE Mult (): REAL;
	(* Множитель хода времени: пауза, x1, x10, x60, x600. *)
	BEGIN
		CASE speedLevel OF
			0: RETURN 0.0 | 1: RETURN 1.0 | 2: RETURN 10.0 | 3: RETURN 60.0
		ELSE RETURN 600.0
		END
	END Mult;

	PROCEDURE SetSpeed* (level: INTEGER);
	(** Ход времени: 0 пауза, 1 x1, 2 x10, 3 x60, 4 x600. **)
	BEGIN
		IF (level >= 0) & (level <= 4) THEN speedLevel := level END
	END SetSpeed;

	PROCEDURE Cat (VAR s: ARRAY OF CHAR; IN t: ARRAY OF CHAR);
	(* s := s + t без выделений; не больше LEN(s) - 1 знаков. *)
		VAR i, j: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO INC(i) END;
		j := 0; WHILE (t[j] # 0X) & (i < LEN(s) - 1) DO s[i] := t[j]; INC(i); INC(j) END;
		s[i] := 0X
	END Cat;

	PROCEDURE CatNum (VAR s: ARRAY OF CHAR; v, width: INTEGER);
	(* Число v в поле из width знаков (ведущие пробелы) в конец s. *)
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO INC(i) END;
		IF i + width < LEN(s) THEN
			s[i + width] := 0X;
			IF v < 0 THEN s[i] := "-"; v := -v; INC(i); DEC(width) END;
			Num(s, i, width, v)
		END
	END CatNum;

	PROCEDURE Put (VAR h: HudText; col: INTEGER; IN a: ARRAY OF CHAR; v, w: INTEGER; IN b: ARRAY OF CHAR; u, wu: INTEGER);
	(* Строка «a v b u» (b пусто — без второго числа). *)
	BEGIN
		h.s[h.n] := ""; Cat(h.s[h.n], a); CatNum(h.s[h.n], v, w);
		IF b # "" THEN Cat(h.s[h.n], b); CatNum(h.s[h.n], u, wu) END;
		h.col[h.n] := col; INC(h.n)
	END Put;

	PROCEDURE HudRefresh*;
	(** Снять счётчики табло (жители, машины, автобусы); кадр зовёт раз в 0,5 с, консольный прогон — перед HudLines. **)
	BEGIN
		IF T.residents # NIL THEN T.residents(cen) END;
		T.Counts(carEx, carMeso, carPark); T.Fleet(fDrv, fStart, fBg, fPark);
		IF T.nb > 0 THEN T.BusCounts(busEx, busMeso, busStop) ELSE busEx := 0; busMeso := 0; busStop := 0 END
	END HudRefresh;

	PROCEDURE HudLines* (VAR h: HudText);
	(** Строки счётчиков табло по последнему HudRefresh (docs/traffic.md, «Табло»; ADR 0214). Жители: ЖИТЕЛЕЙ = СПЯТ ДОМА + ДОМА + НА РАБОТЕ +
		В ШКОЛЕ + В МАГАЗИНЕ + В ПУТИ; В ПУТИ = ПЕШКОМ + АВТОБУС ЖДУТ + АВТОБУС ЕДУТ + ЖДУТ МАШИНУ + В МАШИНЕ. Личные машины: МАШИН = С ЖИТЕЛЕМ
		+ ФОНОВЫЕ + СТОЯТ; ЕДУТ ТОЧНО и МЕЗО — те из них, что на дороге, по модели движения. Автобусы — отдельно от машин. **)
		VAR c: T.Census; inTrip: INTEGER;
	BEGIN
		h.n := 0;
		IF T.residents # NIL THEN
			c := cen; inTrip := c.walk + c.waitBus + c.onBus + c.waitCar + c.inCar;
			Put(h, 0, "ЖИТЕЛЕЙ ", c.total, 7, "", 0, 0);
			Put(h, 0, " СПЯТ ДОМА ", c.asleep, 7, "  ДОМА ", c.home, 7);
			Put(h, 0, " НА РАБОТЕ ", c.work, 7, "  В ШКОЛЕ ", c.school, 6);
			Put(h, 0, " В МАГАЗИНЕ ", c.shop, 6, "", 0, 0);
			Put(h, 0, " В ПУТИ ", inTrip, 7, "", 0, 0);
			Put(h, 3, "  ПЕШКОМ ", c.walk, 6, "  В МАШИНЕ ", c.inCar, 6);
			Put(h, 2, "  АВТОБУС ЖДУТ ", c.waitBus, 6, " ЕДУТ ", c.onBus, 6);
			Put(h, 1, "  ЖДУТ МАШИНУ ", c.waitCar, 6, "", 0, 0)
		END;
		Put(h, 1, "МАШИН ", fDrv + fStart + fBg + fPark, 6, "", 0, 0);
		IF T.residents # NIL THEN Put(h, 1, " С ЖИТЕЛЕМ ", fDrv + fStart, 6, "  ФОНОВЫЕ ", fBg, 6)
		ELSE Put(h, 1, " ФОНОВЫЕ ", fDrv + fStart + fBg, 6, "", 0, 0)
		END;
		Put(h, 1, " СТОЯТ ", fPark, 6, "", 0, 0);
		Put(h, 1, " ЕДУТ ТОЧНО ", carEx, 6, " МЕЗО ", carMeso, 6);
		IF T.nb > 0 THEN Put(h, 2, "АВТОБУСОВ ", T.nb, 4, "  В РЕЙСЕ ", busEx + busMeso, 4) END;
		IF (T.residents = NIL) & (Ped.active > 0) THEN Put(h, 3, "ПЕШЕХОДОВ ", Ped.active, 6, "", 0, 0) END;
		IF T.residents # NIL THEN Put(h, 4, "ВЫГРУЖЕНО НА ДИСК ", c.stored, 7, "", 0, 0) END
	END HudLines;

	PROCEDURE HudCol (k: INTEGER; OUT r, g, b: REAL);
	BEGIN
		CASE k OF
			0: r := 1.0; g := 0.8; b := 0.6 | 1: r := 0.6; g := 0.9; b := 1.0 | 2: r := 1.0; g := 0.85; b := 0.4 | 3: r := 0.6; g := 1.0; b := 0.7
		ELSE r := 0.7; g := 0.7; b := 0.7
		END
	END HudCol;

	PROCEDURE Hud;
	(* Часы модели, дата, восход и закат, кадры в секунду, счётчики (HudLines), подсказка по клавишам (F1); вершины пикселей экрана идут в конец
		динамического буфера. Размеры растут с высотой окна (720 — как есть, 1080 — вдвое); на HiDPI (--HIDPI 1) высота считается в логических пикселях и умножается на масштаб поверхности. *)
		VAR l1, l2, l3, l4, l9, la: ARRAY 40 OF CHAR; h: HudText; ly, bottom, ne, ee: INTEGER; hh, mm, y, m, d, r1, s1, i: INTEGER; u, cr, cg, cb: REAL; hy: REAL;
	BEGIN
		emis := TRUE;
		u := (Win.height DIV Win.scale DIV 540) * Win.scale; IF u < 1 THEN u := 1 END;	(* HiDPI: размер надписей по логической высоте окна, в пикселях поверхности *)
		FromDayNumber(DayNumber(2026, 12, 2) + dayOff, y, m, d);
		hh := SHORT(ENTIER(clockMin / 60)); mm := SHORT(ENTIER(clockMin)) MOD 60;
		l1 := "00:00  00.00.0000";
		Two(l1, 0, hh); Two(l1, 3, mm); Two(l1, 7, d); Two(l1, 10, m); Two(l1, 13, y DIV 100); Two(l1, 15, y);
		r1 := SHORT(ENTIER(riseMin)); s1 := SHORT(ENTIER(setMin));
		l2 := "ВОСХОД 00:00  ЗАКАТ 00:00";
		Two(l2, 7, r1 DIV 60); Two(l2, 10, r1 MOD 60); Two(l2, 20, s1 DIV 60); Two(l2, 23, s1 MOD 60);
		l3 := "КАДР/С 000  00.0 МС";
		Num(l3, 7, 3, fpsShown); Num(l3, 12, 2, msTenths DIV 10); l3[15] := CHR(48 + msTenths MOD 10);
		l4 := "F1 ПОМОЩЬ  F11 ЭКРАН";
		IF speedLevel = 0 THEN l9 := "ХОД  ПАУЗА" ELSE l9 := "ХОД X0000 ФАКТ X000"; Num(l9, 5, 4, SHORT(ENTIER(Mult()))); Num(l9, 17, 3, realX) END;
		HudLines(h);
		bottom := 116 + h.n * 18;
		IF Aud.Active() THEN
			la := "МАШ 00 БЛИЖ 000М МОТ 000 СОЛ +00";
			Num(la, 4, 2, aN); ne := SHORT(ENTIER(Aud.Nearest())); IF ne > 999 THEN ne := 999 END; Num(la, 12, 3, ne);
			ee := SHORT(ENTIER(Aud.Engine() * 100)); Num(la, 21, 3, ee);
			IF elevDeg < 0 THEN la[29] := "-" END; Two(la, 30, SHORT(ENTIER(ABS(elevDeg))));
			IF Aud.muted THEN la := "ЗВУК ВЫКЛЮЧЕН (N)" END;
			INC(bottom, 18)
		END;
		Rect(8 * u, 8 * u, (8 + 6 * 2 * 33 + 8) * u, bottom * u, 0.03, 0.04, 0.08);
		Text(14 * u, 12 * u, 3 * u, l1, 1.0, 0.95, 0.7);
		Text(14 * u, 39 * u, 2 * u, l2, 0.75, 0.85, 1.0);
		Text(14 * u, 57 * u, 2 * u, l3, 0.7, 1.0, 0.75);
		Text(14 * u, 75 * u, 2 * u, l4, 0.8, 0.8, 0.8);
		Text(14 * u, 93 * u, 2 * u, l9, 1.0, 0.9, 0.5);
		ly := 111;
		FOR i := 0 TO h.n - 1 DO HudCol(h.col[i], cr, cg, cb); Text(14 * u, ly * u, 2 * u, h.s[i], cr, cg, cb); INC(ly, 18) END;
		IF Aud.Active() THEN Text(14 * u, ly * u, 2 * u, la, 1.0, 0.8, 0.5) END;
		IF helpOn THEN
			hy := bottom + 10;
			Rect(8 * u, (hy - 6) * u, (8 + 6 * 2 * 41 + 12) * u, (hy + 18 * 15 + 4) * u, 0.03, 0.04, 0.08);
			Text(14 * u, hy * u, 2 * u, "ПОМОЩЬ", 1.0, 0.95, 0.7);
			Text(14 * u, (hy + 18) * u, 2 * u, "W A S D  ЛЕТАТЬ", 0.85, 0.9, 1.0);
			Text(14 * u, (hy + 36) * u, 2 * u, "ПРОБЕЛ  ВВЕРХ  SHIFT  ВНИЗ", 0.85, 0.9, 1.0);
			Text(14 * u, (hy + 54) * u, 2 * u, "Q  БЫСТРЕЕ, ПОКА ЗАЖАТА", 0.85, 0.9, 1.0);
			Text(14 * u, (hy + 72) * u, 2 * u, "КОЛЕСО  ВПЕРЕД И НАЗАД", 0.85, 0.9, 1.0);
			Text(14 * u, (hy + 90) * u, 2 * u, "ПРАВАЯ КНОПКА  ПОВОРОТ", 0.85, 0.9, 1.0);
			Text(14 * u, (hy + 108) * u, 2 * u, "+ -  ХОД ВРЕМЕНИ X1 10 60 600", 0.85, 0.9, 1.0);
			Text(14 * u, (hy + 126) * u, 2 * u, "P  ПАУЗА   T  ЧАС ВПЕРЕД", 0.85, 0.9, 1.0);
			Text(14 * u, (hy + 144) * u, 2 * u, "H  ПОДСВЕТКА ЗАТОРОВ", 0.85, 0.9, 1.0);
			Text(14 * u, (hy + 162) * u, 2 * u, "V  РЕЛЬЕФ В 1 ИЛИ 3 РАЗА", 0.85, 0.9, 1.0);
			Text(14 * u, (hy + 180) * u, 2 * u, "M  ДВЕ МОДЕЛИ ДВИЖЕНИЯ", 0.85, 0.9, 1.0);
			Text(14 * u, (hy + 198) * u, 2 * u, "F11  НА ВЕСЬ ЭКРАН", 0.85, 0.9, 1.0);
			Text(14 * u, (hy + 216) * u, 2 * u, "F1  ЭТА ПОДСКАЗКА", 0.85, 0.9, 1.0);
			Text(14 * u, (hy + 234) * u, 2 * u, "N  ЗВУК ВКЛ И ВЫКЛ", 0.85, 0.9, 1.0);
			Text(14 * u, (hy + 252) * u, 2 * u, "ESC ИЛИ F10  ВЫХОД", 0.85, 0.9, 1.0)
		END;
		emis := FALSE
	END Hud;

	(* --- динамика: подсветка, машины, лампы --------------------------------------------- *)

	PROCEDURE ColorWord (r, g, b: REAL): INTEGER;
	(* Цвет четырьмя байтами (r, g, b, 0) для атрибута экземпляра. *)
		VAR ri, gi, bi: INTEGER;
	BEGIN
		ri := SHORT(ENTIER(Clamp01(r) * 255)); gi := SHORT(ENTIER(Clamp01(g) * 255)); bi := SHORT(ENTIER(Clamp01(b) * 255));
		RETURN ri + 256 * gi + 65536 * bi
	END ColorWord;

	PROCEDURE DrawTransit;
	(* Автобусы (длинные коробки цвета маршрута, ближе 3 км; размеры растут с расстоянием, не больше 6 раз), столбы остановок (ближе 700 м) и
		пешеходы (фигуры 1,7 м, ближе 350 м). Вершины идут в динамический буфер после подсветки и ламп. *)
		VAR i, k, n, node, ln: INTEGER; px, py, dx, dy, ddx, ddz, d2, d, s, gy, r, g, b: REAL; col: INTEGER;
	BEGIN
		nBusDrawn := 0; nPedDrawn := 0; nPostDrawn := 0;
		IF T.nb > 0 THEN
			FOR i := T.nPriv TO T.nc - 1 DO
				T.BusPos(i, px, py, dx, dy);
				ddx := px - cx; ddz := -py - cz; d2 := ddx * ddx + (cy - 1.5) * (cy - 1.5) + ddz * ddz;
				IF (d2 < BusDist * BusDist) & (nBusDrawn < MaxBuses) THEN
					d := Math.Sqrt(d2); s := 1 + d / 300; IF s > 6 THEN s := 6 END;
					ln := T.bLine[i]; col := Bus.lColor[ln];
					r := (col MOD 256) / 255.0; g := (col DIV 256 MOD 256) / 255.0; b := (col DIV 65536) / 255.0;
					gy := Ground(px, -py) * vz + 0.25 * vz;
					OBox(px - dx * 5.5 * s, gy, -py + dy * 5.5 * s, dx, -dy, 6.0 * s, 1.3 * s, 3.0 * s, r, g, b);
					OBox(px - dx * 5.5 * s, gy + 1.1 * s, -py + dy * 5.5 * s, dx, -dy, 6.02 * s, 1.32 * s, 1.0 * s, 0.12, 0.17, 0.26);
					INC(nBusDrawn)
				END
			END;
			n := 0;
			FOR k := 0 TO Bus.nu - 1 DO
				node := Bus.uNode[k];
				ddx := Map.nx[node] - cx; ddz := -Map.ny[node] - cz; d2 := ddx * ddx + ddz * ddz;
				IF (d2 < PostDist * PostDist) & (n < MaxPosts) THEN
					d := Math.Sqrt(d2); s := 1 + d / 120; IF s > 6 THEN s := 6 END;
					gy := Ground(Map.nx[node] + 4, -Map.ny[node]) * vz;
					OBox(Map.nx[node] + 4, gy, -Map.ny[node], 1, 0, 0.08 * s, 0.08 * s, 3.2 * s, 0.7, 0.7, 0.72);
					OBox(Map.nx[node] + 4, gy + 3.0 * s, -Map.ny[node], 1, 0, 0.1 * s, 0.6 * s, 0.7 * s, 0.1, 0.35, 0.95);
					INC(n)
				END
			END;
			nPostDrawn := n
		END;
		IF Ped.active > 0 THEN
			n := 0;
			FOR i := 0 TO Ped.hiMark - 1 DO
				IF Ped.Walking(i) & (n < MaxPeds) THEN
					Ped.Pos(i, px, py, dx, dy);
					ddx := px - cx; ddz := -py - cz; d2 := ddx * ddx + (cy - 1.0) * (cy - 1.0) + ddz * ddz;
					IF d2 < PedDist * PedDist THEN
						d := Math.Sqrt(d2); s := 1 + d / 60; IF s > 6 THEN s := 6 END;
						gy := Ground(px, -py) * vz;
						CASE i MOD 4 OF
						| 0: r := 0.95; g := 0.55; b := 0.15
						| 1: r := 0.9; g := 0.9; b := 0.3
						| 2: r := 0.9; g := 0.25; b := 0.3
						| 3: r := 0.95; g := 0.95; b := 0.95
						END;
						OBox(px, gy, -py, dx, -dy, 0.2 * s, 0.25 * s, 1.7 * s, r, g, b);
						INC(n)
					END
				END
			END;
			nPedDrawn := n
		END
	END DrawTransit;

	PROCEDURE FillDynamic;
		VAR e, i, n, nn, nLit, k: INTEGER; iv: Mem.Floats; r, g, b, px, py, dx, dy, d2, d, s, ddx, ddz, gy: REAL; q: REAL; lim: REAL; node: INTEGER;
	BEGIN
		vf := Mem.AsFloats(dynMem); wi := 0; nCarsDrawn := 0; nLit := 0; emis := FALSE;
		IF heat THEN
			n := 0; ribLim := (MaxHeat * 6) * Floats;
			FOR e := 0 TO Map.ne - 1 DO
				k := T.eN[e];	(* на нитях счётчик участка меняется во время кадра: читаем один раз *)
				IF (k > 0) & (n < MaxHeat) THEN
					lim := Map.espeed[e] * 277.0;
					Ramp((T.eV[e] / k) / lim * 1.05, r, g, b);
					ddx := Map.nx[Map.efrom[e]] - cx; ddz := -Map.ny[Map.efrom[e]] - cz;
					s := 1 + Math.Sqrt(ddx * ddx + (cy - 0.2) * (cy - 0.2) + ddz * ddz) / 300; IF s > 10 THEN s := 10 END;	(* лента шире с высоты *)
					Ribbon(e, 0.2, LaneW * Map.elanes[e] * s, r * 0.8, g * 0.8, b * 0.8, vz);
					INC(n, Map.ebn[e] + 1)
				END
			END
		END;
		iv := Mem.AsFloats(instMem); nBox := 0; nPts := 0; nPtsDrawn := 0;
		FOR i := 0 TO T.nPriv - 1 DO
			e := T.cEdge[i];	(* на нитях мир пишется во время кадра: участок читаем один раз *)
			IF e >= 0 THEN
				T.CarPos(i, px, py, dx, dy);
				ddx := px - cx; ddz := -py - cz;
				d2 := ddx * ddx + (cy - 0.7) * (cy - 0.7) + ddz * ddz;
				IF (d2 < BoxDist * BoxDist) & (nBox < MaxBoxes) THEN
					d := Math.Sqrt(d2); s := 1 + d / 200; IF s > 8 THEN s := 8 END;
					lim := Map.espeed[e] * 277.0;
					Ramp(T.cSpd[i] / lim * 1.05, r, g, b);
					gy := Ground(px, -py) * vz + 0.15 * vz;
					k := nBox * 8; INC(nBox);
					iv[k] := SHORT(px); iv[k + 1] := SHORT(gy); iv[k + 2] := SHORT(-py);
					iv[k + 3] := SHORT(dx); iv[k + 4] := SHORT(-dy); iv[k + 5] := SHORT(s);
					SYSTEM.PUT(instMem + (k + 6) * 4, ColorWord(r, g, b)); iv[k + 7] := 0;
					IF (nightK > 0.15) & (nLit < MaxLit) & (d2 < 900.0 * 900.0) THEN
						emis := TRUE; INC(nLit);
						gy := Ground(px, -py) * vz + 0.55 * vz;
						OBox(px + dx * 2.2 * s + dy * 0.6 * s, gy, -py - dy * 2.2 * s + dx * 0.6 * s, dx, -dy, 0.2 * s, 0.22 * s, 0.25 * s, 1.0, 0.95, 0.7);
						OBox(px + dx * 2.2 * s - dy * 0.6 * s, gy, -py - dy * 2.2 * s - dx * 0.6 * s, dx, -dy, 0.2 * s, 0.22 * s, 0.25 * s, 1.0, 0.95, 0.7);
						OBox(px - dx * 2.2 * s + dy * 0.6 * s, gy, -py + dy * 2.2 * s + dx * 0.6 * s, dx, -dy, 0.2 * s, 0.22 * s, 0.25 * s, 0.9, 0.1, 0.1);
						OBox(px - dx * 2.2 * s - dy * 0.6 * s, gy, -py + dy * 2.2 * s - dx * 0.6 * s, dx, -dy, 0.2 * s, 0.22 * s, 0.25 * s, 0.9, 0.1, 0.1);
						emis := FALSE
					END
				ELSIF (d2 < PtDist * PtDist) & (nPts < MaxPts) THEN
					lim := Map.espeed[e] * 277.0;
					Ramp(T.cSpd[i] / lim * 1.05, r, g, b);
					k := (MaxBoxes + nPts) * 8; INC(nPts);
					iv[k] := SHORT(px); iv[k + 1] := SHORT(Ground(px, -py) * vz + 1.0); iv[k + 2] := SHORT(-py);
					iv[k + 3] := 0; iv[k + 4] := 0; iv[k + 5] := 1;
					SYSTEM.PUT(instMem + (k + 6) * 4, ColorWord(r, g, b)); iv[k + 7] := 0
				END
			END
		END;
		nCarsDrawn := nBox; nPtsDrawn := nPts;
		n := 0;
		FOR node := 0 TO Map.nn - 1 DO
			IF (Map.sig[node] = 1) & (n < MaxLamps) THEN
				ddx := Map.nx[node] - cx; ddz := -Map.ny[node] - cz;
				d2 := ddx * ddx + (cy - 6) * (cy - 6) + ddz * ddz;
				IF d2 < 1500.0 * 1500.0 THEN
					s := 1 + Math.Sqrt(d2) / 150; IF s > 8 THEN s := 8 END;
					(* лампа запад-восток (группа 0) и север-юг (группа 1) *)
					IF T.lightG[node] = 0 THEN r := 0.1; g := 0.95; b := 0.2 ELSE r := 0.95; g := 0.1; b := 0.1 END;
					OBox(Map.nx[node] - 3 * s, Ground(Map.nx[node] - 3 * s, -Map.ny[node]) * vz + 6, -Map.ny[node], 1, 0, 0.6 * s, 0.6 * s, 1.2 * s, r, g, b);
					IF T.lightG[node] = 1 THEN r := 0.1; g := 0.95; b := 0.2 ELSE r := 0.95; g := 0.1; b := 0.1 END;
					OBox(Map.nx[node], Ground(Map.nx[node], -Map.ny[node] - 3 * s) * vz + 6, -Map.ny[node] - 3 * s, 1, 0, 0.6 * s, 0.6 * s, 1.2 * s, r, g, b);
					INC(n)
				END
			END
		END;
		DrawTransit;
		hudFirst := wi DIV Floats;
		Hud;
		dyn.nVerts := wi DIV Floats;
		ASSERT(dyn.nVerts <= DynVerts, 102);
		Glx.BindBuffer(Glx.GL_ARRAY_BUFFER, dyn.vbo);
		Glx.BufferSubData(Glx.GL_ARRAY_BUFFER, 0, LONG(wi) * 4, dynMem);
		Glx.BindBuffer(Glx.GL_ARRAY_BUFFER, instVbo);
		IF nBox > 0 THEN Glx.BufferSubData(Glx.GL_ARRAY_BUFFER, 0, LONG(nBox) * InstStride, instMem) END;
		IF nPts > 0 THEN Glx.BufferSubData(Glx.GL_ARRAY_BUFFER, LONG(MaxBoxes) * InstStride, LONG(nPts) * InstStride, instMem + LONG(MaxBoxes) * InstStride) END
	END FillDynamic;

	(* --- камера ------------------------------------------------------------------------- *)

	PROCEDURE SetView*(high: BOOLEAN);
	(** Начальный вид: с высоты над центром или низко над улицей. *)
	BEGIN
		IF high THEN cx := Map.mapW / 2.0; cy := 3500; cz := -Map.mapH / 2.0 + 2500; yaw := 0; pitch := -1.0
		ELSE cx := Map.mapW / 2.0; cz := -Map.mapH / 2.0 + 150; cy := Ground(cx, cz) * vz + 60; yaw := 0.4; pitch := -0.35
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
		IF cy < Ground(cx, cz) * vz + 1.5 THEN cy := Ground(cx, cz) * vz + 1.5 END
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
	END BuildVP;

	(* --- кадр --------------------------------------------------------------------------- *)

	PROCEDURE BuildCars;
	(* Машины одной партией (instancing): статическая коробка 30 вершин и буфер экземпляров по 32 байта (x, y, z; направление fx, fz,
		масштаб; цвет четырьмя байтами). Первые MaxBoxes экземпляров — коробки вблизи, дальше MaxPts — точки вдали. *)
		VAR m: SYSTEM.ADDRESS; bytes: LONGINT; k: INTEGER;
		PROCEDURE Face (nx, ny, nz: REAL; x0, y0, z0, x1, y1, z1, x2, y2, z2: REAL);
			VAR x3, y3, z3: REAL;
		BEGIN
			x3 := x0 + x2 - x1; y3 := y0 + y2 - y1; z3 := z0 + z2 - z1;
			Vtx6(x0, y0, z0, nx, ny, nz); Vtx6(x1, y1, z1, nx, ny, nz); Vtx6(x2, y2, z2, nx, ny, nz);
			Vtx6(x0, y0, z0, nx, ny, nz); Vtx6(x2, y2, z2, nx, ny, nz); Vtx6(x3, y3, z3, nx, ny, nz)
		END Face;
	BEGIN
		bytes := 30 * 24; m := Mem.Alloc(bytes); ASSERT(m # 0, 108);
		vf := Mem.AsFloats(m); wi := 0;
		Face(0, 1, 0, -1, 1, 1, 1, 1, 1, 1, 1, -1);	(* крыша *)
		Face(1, 0, 0, 1, 0, 1, 1, 0, -1, 1, 1, -1);	(* перед *)
		Face(-1, 0, 0, -1, 0, -1, -1, 0, 1, -1, 1, 1);	(* зад *)
		Face(0, 0, 1, -1, 0, 1, 1, 0, 1, 1, 1, 1);	(* борт z+ *)
		Face(0, 0, -1, 1, 0, -1, -1, 0, -1, -1, 1, -1);	(* борт z- *)
		Glx.GenVertexArrays(1, SYSTEM.ADR(vaoBox)); Glx.BindVertexArray(vaoBox);
		Glx.GenBuffers(1, SYSTEM.ADR(boxVbo)); Glx.BindBuffer(Glx.GL_ARRAY_BUFFER, boxVbo);
		Glx.BufferData(Glx.GL_ARRAY_BUFFER, bytes, m, Glx.GL_STATIC_DRAW);
		Glx.VertexAttribPointer(0, 3, Gl.GL_FLOAT, FALSE, 24, 0); Glx.EnableVertexAttribArray(0);
		Glx.VertexAttribPointer(1, 3, Gl.GL_FLOAT, FALSE, 24, 12); Glx.EnableVertexAttribArray(1);
		Mem.Free(m, bytes);
		instBytes := LONG(MaxBoxes + MaxPts) * InstStride;
		instMem := Mem.Alloc(instBytes); ASSERT(instMem # 0, 109);
		Glx.GenBuffers(1, SYSTEM.ADR(instVbo)); Glx.BindBuffer(Glx.GL_ARRAY_BUFFER, instVbo);
		Glx.BufferData(Glx.GL_ARRAY_BUFFER, instBytes, 0, Glx.GL_DYNAMIC_DRAW);
		FOR k := 2 TO 4 DO Glx.EnableVertexAttribArray(k); Glx.VertexAttribDivisor(k, 1) END;
		Glx.VertexAttribPointer(2, 3, Gl.GL_FLOAT, FALSE, InstStride, 0);
		Glx.VertexAttribPointer(3, 3, Gl.GL_FLOAT, FALSE, InstStride, 12);
		Glx.VertexAttribPointer(4, 4, Gl.GL_UNSIGNED_BYTE, TRUE, InstStride, 24);
		Glx.GenVertexArrays(1, SYSTEM.ADR(vaoPts)); Glx.BindVertexArray(vaoPts);
		Glx.BindBuffer(Glx.GL_ARRAY_BUFFER, instVbo);
		FOR k := 2 TO 4 DO Glx.EnableVertexAttribArray(k) END;
		Glx.VertexAttribPointer(2, 3, Gl.GL_FLOAT, FALSE, InstStride, LONG(MaxBoxes) * InstStride);
		Glx.VertexAttribPointer(3, 3, Gl.GL_FLOAT, FALSE, InstStride, LONG(MaxBoxes) * InstStride + 12);
		Glx.VertexAttribPointer(4, 4, Gl.GL_UNSIGNED_BYTE, TRUE, InstStride, LONG(MaxBoxes) * InstStride + 24)
	END BuildCars;

	PROCEDURE Open* (title: ARRAY OF CHAR; vsync: BOOLEAN): BOOLEAN;
	(** Окно, шейдер, статическая сцена; мир ObxTraffic уже создан (T.Init). FALSE — нет окна или шейдера. *)
		VAR res: INTEGER;
	BEGIN
		IF ~Win.Open(title, W, H, TRUE, vsync) THEN RETURN FALSE END;
		IF ~Glx.Load() OR ~Sky.Init() OR ~Shader.BuildProgram(VS, FS, prog) OR ~Shader.BuildProgram(VSI, FS, progI) OR ~Shader.BuildProgram(VSP, FSP, progP) THEN Win.Close; RETURN FALSE END;
		Dem.Load(Dem.defPath, res); hasDem := res = Dem.ok; vz := 1;
		IF hasDem THEN BuildTerrain ELSE Log.String("Gl3dTraffic: рельефа нет (Obx/Rsrc/Traffic/kaluga.dem)"); Log.Ln END;
		BuildStatic;
		BuildLandCover;
		Bld.Load(Bld.defPath, res);
		hasBld := res = Bld.ok;
		IF hasBld THEN BuildBuildings ELSE Log.String("Gl3dTraffic: зданий нет (Obx/Rsrc/Traffic/kaluga.bld)"); Log.Ln END;
		BuildCars;
		dynBytes := LONG(DynVerts) * Stride;
		dynMem := Mem.Alloc(dynBytes); ASSERT(dynMem # 0, 103);
		Upload(dyn, 0, dynBytes, Glx.GL_DYNAMIC_DRAW);
		locVP := Glx.GetUniformLocation(prog, "uVP");
		locLight := Glx.GetUniformLocation(prog, "uLight"); locEye := Glx.GetUniformLocation(prog, "uEye"); locWin := Glx.GetUniformLocation(prog, "uWin"); locTer := Glx.GetUniformLocation(prog, "uTer"); locVz := Glx.GetUniformLocation(prog, "uVz");
		locLc := Glx.GetUniformLocation(prog, "uLc"); locLcInfo := Glx.GetUniformLocation(prog, "uLcInfo");
		locAmb := Glx.GetUniformLocation(prog, "uAmb"); locSunCol := Glx.GetUniformLocation(prog, "uSunCol");
		locSky := Glx.GetUniformLocation(prog, "uSky"); locNight := Glx.GetUniformLocation(prog, "uNight");
		Gl.Enable(Gl.GL_DEPTH_TEST);
		Win.escExit := FALSE; extraMin := 0; emis := FALSE;
		helpOn := FALSE; fpsT := 0; fpsN := 0; fpsShown := 0; msTenths := 0; carEx := 0; carMeso := 0; carPark := 0; fDrv := 0; fStart := 0; fBg := 0; fPark := 0; busEx := 0; busMeso := 0; busStop := 0; cen.total := 0;
		T.SetMeso(TRUE); T.SetZone(1600);	(* IDM у камеры (чуть дальше коробок), вдали очередь на участках (ADR 0075) *)
		SetView(TRUE); heat := TRUE; speedLevel := 1; debt := 0; stepsN := 0; realX := 0; frame := 0; built := TRUE;
		Win.Release;	(* сцена загружена: текущим снова чужой контекст (GTK4), кадр возьмёт свой Bind *)
		RETURN TRUE
	END Open;

	PROCEDURE Close*;
	BEGIN
		Aud.Close; Win.Bind;
		IF built THEN
			Glx.DeleteBuffers(1, SYSTEM.ADR(sta.vbo)); Glx.DeleteVertexArrays(1, SYSTEM.ADR(sta.vao));
			IF hasLc THEN Gl.DeleteTextures(1, SYSTEM.ADR(lcTex)); hasLc := FALSE END;
			IF hasDem THEN Glx.DeleteBuffers(1, SYSTEM.ADR(ter.vbo)); Glx.DeleteVertexArrays(1, SYSTEM.ADR(ter.vao)) END;
			Glx.DeleteBuffers(1, SYSTEM.ADR(dyn.vbo)); Glx.DeleteVertexArrays(1, SYSTEM.ADR(dyn.vao));
			Glx.DeleteBuffers(1, SYSTEM.ADR(boxVbo)); Glx.DeleteBuffers(1, SYSTEM.ADR(instVbo)); Glx.DeleteVertexArrays(1, SYSTEM.ADR(vaoBox)); Glx.DeleteVertexArrays(1, SYSTEM.ADR(vaoPts));
			Mem.Free(instMem, instBytes); instMem := 0; Glx.DeleteProgram(progI); Glx.DeleteProgram(progP);
			Glx.DeleteProgram(prog); Mem.Free(dynMem, dynBytes); dynMem := 0; built := FALSE
		END;
		Win.Close
	END Close;

	PROCEDURE DrawCells;
	(* Ячейки зданий ближе R (1,5 км + высота камеры) — каждая одним вызовом; дальше туман. *)
		VAR i, gx, gy: INTEGER; ddx, ddz, R2: REAL;
	BEGIN
		R2 := (1500 + cy * 1.2) * (1500 + cy * 1.2);
		FOR i := 0 TO cw * chh - 1 DO
			IF cellN[i] > 0 THEN
				gx := i MOD cw; gy := i DIV cw;
				ddx := gx * 500 + 250 - cx; ddz := -(gy * 500 + 250) - cz;
				IF ddx * ddx + ddz * ddz < R2 THEN Gl.DrawArrays(Gl.GL_TRIANGLES, cellFirst[i], cellN[i]); INC(nBldDrawn) END
			END
		END
	END DrawCells;

	PROCEDURE DrawTerrain;
	(* Куски рельефа ближе 15 км (дальше — туман и плоская земля). *)
		VAR i, gx, gy: INTEGER; ddx, ddz: REAL;
	BEGIN
		FOR i := 0 TO tcw * tch - 1 DO
			IF terN[i] > 0 THEN
				gx := i MOD tcw; gy := i DIV tcw;
				ddx := (gx * ChunkCells + ChunkCells DIV 2) * Dem.step - cx; ddz := -((gy * ChunkCells + ChunkCells DIV 2) * Dem.step) - cz;
				IF ddx * ddx + ddz * ddz < 15000.0 * 15000.0 THEN Gl.DrawArrays(Gl.GL_TRIANGLES, terFirst[i], terN[i]) END
			END
		END
	END DrawTerrain;

	PROCEDURE Draw*;
	(** Кадр по текущей камере и состоянию мира (без Swap). *)
		VAR i: INTEGER;
	BEGIN
		UpdateSky;
		FillDynamic;
		BuildVP;
		Glf.ClearColor(sky[0], sky[1], sky[2], 1);
		Gl.Viewport(0, 0, Win.width, Win.height);
		Gl.Clear(Gl.GL_COLOR_BUFFER_BIT + Gl.GL_DEPTH_BUFFER_BIT);
		Sky.Draw(yaw, pitch, Win.width / Win.height, 70);
		Glx.UseProgram(prog);
		Glx.UniformMatrix4fv(locVP, 1, FALSE, SYSTEM.ADR(vp));
		Glx.Uniform3fv(locLight, 1, SYSTEM.ADR(light)); Glx.Uniform3fv(locEye, 1, SYSTEM.ADR(eye));
		Glx.Uniform3fv(locAmb, 1, SYSTEM.ADR(amb)); Glx.Uniform3fv(locSunCol, 1, SYSTEM.ADR(sunCol)); Glx.Uniform3fv(locSky, 1, SYSTEM.ADR(sky));
		Glf.Uniform1f(locNight, nightK);
		Glf.Uniform1f(locVz, SHORT(vz)); Glf.Uniform1f(locTer, 0.0); Glf.Uniform1f(locWin, 0.0);
		IF hasLc THEN
			lcInfo[0] := Lc.cols; lcInfo[1] := Lc.rows; lcInfo[2] := Lc.texel;
			Glx.ActiveTexture(Glx.GL_TEXTURE0); Gl.BindTexture(Gl.GL_TEXTURE_2D, lcTex); Glx.Uniform1i(locLc, 0)
		ELSE lcInfo[0] := 0; lcInfo[1] := 0; lcInfo[2] := 1
		END;
		Glx.Uniform3fv(locLcInfo, 1, SYSTEM.ADR(lcInfo));
		Glx.BindVertexArray(sta.vao); Gl.DrawArrays(Gl.GL_TRIANGLES, 0, sta.nVerts);
		IF hasDem THEN Glf.Uniform1f(locTer, 1.0); Glx.BindVertexArray(ter.vao); DrawTerrain; Glf.Uniform1f(locTer, 0.0) END;
		nBldDrawn := 0;
		IF hasBld THEN
			Glf.Uniform1f(locWin, 1.0);
			Glx.BindVertexArray(bld.vao); DrawCells;
			Glf.Uniform1f(locWin, 0.0)
		END;
		Glf.Uniform1f(locVz, 1.0);	(* динамика уже посажена на масштабированную землю на CPU *)
		Glx.BindVertexArray(dyn.vao); Gl.DrawArrays(Gl.GL_TRIANGLES, 0, hudFirst);
		(* машины: коробки одной партией, вдали точки *)
		IF nBox > 0 THEN
			Glx.UseProgram(progI);
			Glx.UniformMatrix4fv(Glx.GetUniformLocation(progI, "uVP"), 1, FALSE, SYSTEM.ADR(vp));
			Glx.Uniform3fv(Glx.GetUniformLocation(progI, "uLight"), 1, SYSTEM.ADR(light)); Glx.Uniform3fv(Glx.GetUniformLocation(progI, "uEye"), 1, SYSTEM.ADR(eye));
			Glx.Uniform3fv(Glx.GetUniformLocation(progI, "uAmb"), 1, SYSTEM.ADR(amb)); Glx.Uniform3fv(Glx.GetUniformLocation(progI, "uSunCol"), 1, SYSTEM.ADR(sunCol));
			Glx.Uniform3fv(Glx.GetUniformLocation(progI, "uSky"), 1, SYSTEM.ADR(sky)); Glf.Uniform1f(Glx.GetUniformLocation(progI, "uNight"), nightK);
			Glf.Uniform1f(Glx.GetUniformLocation(progI, "uVz"), 1.0);
			Glx.BindVertexArray(vaoBox); Glx.DrawArraysInstanced(Gl.GL_TRIANGLES, 0, 30, nBox)
		END;
		IF nPts > 0 THEN
			Gl.Enable(8642H);	(* GL_PROGRAM_POINT_SIZE: размер точки задаёт шейдер *)
			Glx.UseProgram(progP);
			Glx.UniformMatrix4fv(Glx.GetUniformLocation(progP, "uVP"), 1, FALSE, SYSTEM.ADR(vp));
			Glf.Uniform1f(Glx.GetUniformLocation(progP, "uNight"), nightK); Glx.Uniform3fv(Glx.GetUniformLocation(progP, "uSky"), 1, SYSTEM.ADR(sky));
			Glx.BindVertexArray(vaoPts); Gl.DrawArrays(Gl.GL_POINTS, 0, nPts)
		END;
		Glx.UseProgram(prog);
		(* HUD: пиксели экрана, без глубины *)
		FOR i := 0 TO 15 DO ortho[i] := 0 END;
		ortho[0] := SHORT(2.0 / Win.width); ortho[5] := SHORT(-2.0 / Win.height); ortho[10] := 1; ortho[12] := -1; ortho[13] := 1; ortho[15] := 1;
		Glx.UniformMatrix4fv(locVP, 1, FALSE, SYSTEM.ADR(ortho));
		Gl.Disable(Gl.GL_DEPTH_TEST);
		Glx.BindVertexArray(dyn.vao);
		Gl.DrawArrays(Gl.GL_TRIANGLES, hudFirst, dyn.nVerts - hudFirst);
		Gl.Enable(Gl.GL_DEPTH_TEST)
	END Draw;

	PROCEDURE Sim* (dt: REAL; allowStep: BOOLEAN): BOOLEAN;
	(** Ход мира за dt реальных секунд: набегает долг dt * множитель (не больше 2 с модельного времени: под x1 мир не бежит вперёд),
		и если мир затих и долг не меньше шага, а allowStep, заказывается один шаг (считают акторы в исполнителе). Звать из обработчика
		кадра; несколько шагов за кадр — несколько вызовов в разных письмах (ActorV.Run из обработчика нельзя — ADR 0069), так что
		блокирующий T.Step здесь не годится. TRUE — шаг заказан. **)
	BEGIN
		debt := debt + dt * Mult();
		IF debt > 2.0 THEN debt := 2.0 END;
		IF speedLevel = 0 THEN debt := 0 END;
		IF allowStep & (debt >= StepSec) & T.Idle() THEN
			T.SetFocus(SHORT(ENTIER(cx)), SHORT(ENTIER(-cz)));
			IF T.driver # NIL THEN
				IF ~T.driver() THEN RETURN FALSE END;	(* граница часа жителей идёт письмами: шаг позже, долг не списан *)
				IF (threads > 0) & (T.Threads() = 0) THEN	(* нити не запустились снова после паузы границы (ADR 0160) *)
					threads := 0;
					Log.String("Gl3dTraffic: рабочие нити не запустились снова после границы минуты или часа (ObxTraffic.ResumeThreads, ActorV.StartWorkers = FALSE), шаг мира последовательный"); Log.Ln
				END
			ELSE T.Launch
			END;
			debt := debt - StepSec; INC(stepsN);
			RETURN TRUE
		END;
		RETURN FALSE
	END Sim;

	PROCEDURE StartThreads* (n: INTEGER): BOOLEAN;
	(** Шаг мира на n рабочих нитях ActorV (ObxTraffic.StartThreads, ADR 0079 и 0138); n = 0 — снова последовательно. Кадр не ждёт
		шага: Sim заказывает шаг (T.Launch), когда мир затих (T.Idle доделывает вторую половину шага по номерам на этой нити),
		а Draw рисует мир, пока нити его пишут (каждое поле машины читается один раз). Хеш мира не зависит от n. С жителями
		(T.driver # NIL, ObxTrafficCity) граница минуты и часа идёт на паузе нитей последовательно (ADR 0148), граница часа — кусками
		между кадрами (ADR 0178): пока она идёт, Sim шага не заказывает. Нити не запустились снова после паузы границы — Sim ставит threads := 0 и пишет отказ в Log: шаг
		дальше последовательный, исполнитель письмами (ADR 0160). Пред: мир создан, письма в пути нет (дирижёр города не работает). **)
	BEGIN
		IF ~T.StartThreads(n) THEN threads := 0; RETURN FALSE END;
		threads := n; RETURN TRUE
	END StartThreads;

	PROCEDURE SimBlocking* (dt: REAL; budgetMs: INTEGER);
	(** То же для консольного цикла (не из обработчика ActorV): долг dt * множитель отсчитывается блокирующими шагами T.Step подряд, не
		дольше budgetMs мс (остаток долга — на следующий кадр; не больше 2 с модельного времени). Под x1 один модельный шаг (0,25 с)
		набегает за 250 мс реального времени, а не каждый кадр. **)
		VAR t0: LONGINT;
	BEGIN
		debt := debt + dt * Mult();
		IF debt > 2.0 THEN debt := 2.0 END;
		IF speedLevel = 0 THEN debt := 0 END;
		IF debt >= StepSec THEN
			T.SetFocus(SHORT(ENTIER(cx)), SHORT(ENTIER(-cz)));
			t0 := Win.Ticks();
			WHILE (debt >= StepSec) & (Win.Ms(Win.Ticks() - t0) < budgetMs) DO
				IF T.boundary # NIL THEN T.boundary END;
				T.Step; debt := debt - StepSec; INC(stepsN)
			END
		END
	END SimBlocking;

	PROCEDURE WaitMs* (): INTEGER;
	(** Через сколько мс долг дорастёт до шага (1 — мир ещё считает или шаг сейчас; не больше 1000; пауза — 1000). **)
		VAR m: REAL;
	BEGIN
		m := Mult();
		IF m <= 0 THEN RETURN 1000 END;
		IF ~T.Idle() OR (debt >= StepSec) THEN RETURN 1 END;
		RETURN MIN(1000, 1 + SHORT(ENTIER((StepSec - debt) / m * 1000)))
	END WaitMs;

	PROCEDURE Sound*;
	(** Включить звук (Gl3dAudio); нет звуковой карты — молча без звука. Клавиша N — выключить и включить. *)
	BEGIN
		IF Aud.Init() THEN END
	END Sound;

	PROCEDURE AudioTick (dt: REAL);
	(* Звук (Gl3dAudio): раз в 4 кадра ищем 12 ближайших к камере машин (не дальше 170 м), на каждом кадре обновляем
		их положение и скорость и отдаём камеру (высота — над землёй: машины на земле, рельеф Калуги — около 90 м над нулём), взгляд, машины и высоту солнца. Выделений нет. *)
		VAR i, k, j, c: INTEGER; px, py, dx, dy, d2: REAL; best: ARRAY 12 OF REAL;
	BEGIN
		IF frame MOD 4 = 0 THEN
			aN := 0;
			FOR i := 0 TO T.nPriv - 1 DO
				IF T.cEdge[i] >= 0 THEN
					T.CarPos(i, px, py, dx, dy);
					dx := px - cx; dy := -py - cz; d2 := dx * dx + dy * dy;
					IF d2 < 170.0 * 170.0 THEN
						IF aN < 12 THEN k := aN; INC(aN) ELSIF d2 < best[11] THEN k := 11 ELSE k := -1 END;
						IF k >= 0 THEN
							WHILE (k > 0) & (best[k - 1] > d2) DO best[k] := best[k - 1]; aIdx[k] := aIdx[k - 1]; DEC(k) END;
							best[k] := d2; aIdx[k] := i
						END
					END
				END
			END
		END;
		c := 0;
		FOR j := 0 TO aN - 1 DO
			i := aIdx[j];
			IF T.cEdge[i] >= 0 THEN
				T.CarPos(i, px, py, dx, dy);
				aCars[c].id := i; aCars[c].x := px; aCars[c].z := -py; aCars[c].v := T.cSpd[i] / 1000.0; INC(c)
			END
		END;
		Aud.Update(cx, cy - Ground(cx, cz) * vz, cz, Math.Sin(yaw), -Math.Cos(yaw), aCars, c, elevDeg, dt)
	END AudioTick;

	PROCEDURE Step* (dt: REAL; input, sim: BOOLEAN);
	(** Один кадр: события и ввод (input), заказ шага мира (sim: если мир затих и подошёл кадр), камера, рисование, Swap.
		Выделений из кучи нет. *)
	BEGIN
		IF dt > 0 THEN
			fpsT := fpsT + dt; INC(fpsN);
			IF fpsT >= 0.5 THEN
				fpsShown := SHORT(ENTIER(fpsN / fpsT + 0.5)); msTenths := SHORT(ENTIER(fpsT * 10000 / fpsN + 0.5));
				IF msTenths > 999 THEN msTenths := 999 END;
				IF fpsShown > 999 THEN fpsShown := 999 END;
				realX := SHORT(ENTIER(stepsN * StepSec / fpsT + 0.5)); stepsN := 0;
				fpsT := 0; fpsN := 0;
				HudRefresh
			END
		END;
		IF input THEN
			Win.Poll;
			IF Win.pressed = 30 THEN speedLevel := 1 ELSIF Win.pressed = 31 THEN speedLevel := 2 ELSIF Win.pressed = 32 THEN speedLevel := 3
			ELSIF Win.pressed = 33 THEN speedLevel := 4	(* 4: x600 *)
			ELSIF (Win.pressed = 46) OR (Win.pressed = 87) THEN IF speedLevel < 4 THEN INC(speedLevel) END	(* + : быстрее *)
			ELSIF (Win.pressed = 45) OR (Win.pressed = 86) THEN IF speedLevel > 1 THEN DEC(speedLevel) END	(* - : медленнее, до x1 *)
			ELSIF Win.pressed = 19 THEN IF speedLevel = 0 THEN speedLevel := 1 ELSE speedLevel := 0 END	(* P: пауза *)
			ELSIF Win.pressed = 11 THEN heat := ~heat	(* H *)
			ELSIF Win.pressed = Sdl.SC_F1 THEN helpOn := ~helpOn	(* F1: подсказка *)
			ELSIF Win.pressed = Sdl.SC_F11 THEN Win.Fullscreen(~Win.fullscreen)	(* F11: на весь экран и обратно; вьюпорт и проекция идут от Win.width и Win.height *)
			ELSIF Win.pressed = 16 THEN T.SetMeso(~T.mesoOn)	(* M: вторая модель движения вне зоны камеры *)
			ELSIF Win.pressed = Sdl.SC_N THEN Aud.Toggle	(* N: звук вкл и выкл *)
			ELSIF (Win.pressed = 23) & (T.residents = NIL) THEN extraMin := extraMin + 60	(* T: часы модели на час вперёд *)
			ELSIF Win.pressed = 25 THEN	(* V: вертикальный масштаб 1 <-> 3; камеру пересаживаем так, чтобы высота над землёй осталась *)
				IF vz < 2 THEN cy := Ground(cx, cz) * 3 + (cy - Ground(cx, cz)); vz := 3 ELSE cy := Ground(cx, cz) + (cy - Ground(cx, cz) * 3); vz := 1 END
			END;
			Fly(dt)
		END;
		IF sim THEN IF Sim(dt, TRUE) THEN END END;
		INC(frame);
		Win.Bind;	(* контекст окна — текущий (GTK4 в GUI-процессе держит свой); Swap вернёт чужой *)
		Draw;
		IF Aud.Active() & ~Aud.muted THEN AudioTick(dt) END;
		Win.Swap
	END Step;

	(* --- команды консольной версии ------------------------------------------------------------- *)

	PROCEDURE Pace*;
	(** Проверка хода времени (tools/test-traffic-pace.sh, окно без экрана): 10 с реального при x1 и 10 с при x10, печатает пройденные
		модельные секунды и часы HUD. Ждём: x1 — 10 +- 0,5 с, x10 — 100 +- 5 с. **)
		VAR t0, t1, start: LONGINT; dt: REAL; res, lev, k0, k1: INTEGER;
	BEGIN
		T.Init(300, 1, res); ASSERT(res = 0, 100);
		IF ~Open("Gl3dTraffic pace", FALSE) THEN Log.String("Gl3dTraffic: нет окна"); Log.Ln; RETURN END;
		FOR lev := 1 TO 2 DO
			speedLevel := lev; debt := 0; k0 := T.tick; t0 := Win.Ticks(); start := t0;
			WHILE Win.Ms(t0 - start) < 10000 DO
				t1 := Win.Ticks(); dt := Win.Ms(t1 - t0) / 1000.0; t0 := t1;
				SimBlocking(dt, 10); Step(dt, FALSE, FALSE)
			END;
			k1 := T.tick;
			Log.String("Pace x"); Log.Int(SHORT(ENTIER(Mult()))); Log.String(" model_ms "); Log.Int((k1 - k0) * 250);
			Log.String(" real_ms "); Log.Int(SHORT(ENTIER(Win.Ms(t0 - start)))); Log.String(" clock_min_x100 "); Log.Int(SHORT(ENTIER(clockMin * 100))); Log.Ln
		END;
		Close
	END Pace;

	PROCEDURE RunWith* (cars, n: INTEGER);
	(** Просмотр до F10 или закрытия окна: cars машин (1 .. MaxCars), шаг мира на n рабочих нитях ActorV (0 — последовательно,
		блокирующими шагами между кадрами; n > 0 — StartThreads, кадр не ждёт шага, ADR 0148). Нити не запустились — последовательно.
		Пример: echo 'Gl3dTraffic.RunWith(50000, 8)' | tools/run64.sh --active. **)
		VAR t0, t1: LONGINT; dt: REAL; res: INTEGER;
	BEGIN
		IF cars < 1 THEN cars := 1 ELSIF cars > MaxCars THEN cars := MaxCars END;
		IF threads > 0 THEN IF StartThreads(0) THEN END END;
		T.Init(cars, 1, res); ASSERT(res = 0, 100);
		IF ~Open("Gl3dTraffic", TRUE) THEN Log.String("Gl3dTraffic: нет окна"); Log.Ln; RETURN END;
		IF n > 0 THEN
			IF StartThreads(n) THEN Log.String("Gl3dTraffic: рабочих нитей "); Log.Int(ActorV.Workers())
			ELSE Log.String("Gl3dTraffic: нити не запущены (ActorV.StartWorkers = FALSE), шаг последовательный")
			END;
			Log.Ln
		END;
		Sound;
		t0 := Win.Ticks();
		WHILE ~Win.quit DO
			t1 := Win.Ticks(); dt := Win.Ms(t1 - t0) / 1000.0; t0 := t1;
			IF threads = 0 THEN SimBlocking(dt, 10) END;
			Step(dt, TRUE, threads > 0)
		END;
		Close;
		IF threads > 0 THEN WHILE ~T.Idle() DO END; IF StartThreads(0) THEN END END
	END RunWith;

	PROCEDURE Par* (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
	(** Целый параметр командной строки --key=n (Dialog.GetPar); нет или не число — def. **)
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res); IF res # 0 THEN RETURN def END;
		Strings.StringToInt(s, x, res); IF res # 0 THEN RETURN def END;
		RETURN x
	END Par;

	PROCEDURE Run*;
	(** RunWith(CARS, THREADS): параметры командной строки, как у окна Gl3dTrafficGui (--CARS=5000, --THREADS=0 по умолчанию).
		Пример: tools/run64.sh --active --CARS=50000 --THREADS=8 и команда Gl3dTraffic.Run. **)
	BEGIN
		RunWith(Par("CARS", 5000), Par("THREADS", 0))
	END Run;

	PROCEDURE Listen*;
	(** Камера у дороги (рядом с едущей машиной, 3 м над землёй, 11:00) со звуком на 30 секунд (проверка на слух; запись — SDL_AUDIODRIVER=disk, см. Gl3dAudio). *)
		VAR t0, t1, start: LONGINT; dt, px, py, dx, dy: REAL; res, i, last: INTEGER;
	BEGIN
		T.Init(5000, 1, res); ASSERT(res = 0, 100);
		IF ~Open("Gl3dTraffic listen", TRUE) THEN Log.String("Gl3dTraffic.Listen: нет окна"); Log.Ln; RETURN END;
		Sound; SetView(FALSE); SetClock(11 * 60);
		FOR i := 1 TO 1200 DO T.Step END;
		Log.String("Listen: на дорогах "); Log.Int(T.onRoad); Log.Ln;
		i := 0; WHILE (i < T.nc) & ((T.cEdge[i] < 0) OR (T.cSpd[i] < 4000)) DO INC(i) END;
		IF i < T.nc THEN	(* камера у дороги: рядом с едущей машиной, в трёх метрах над землёй *)
			T.CarPos(i, px, py, dx, dy); cx := px + 6; cz := -py; cy := Ground(cx, cz) * vz + 3; yaw := 0; pitch := 0
		END;
		t0 := Win.Ticks(); start := t0; last := 0;
		WHILE ~Win.quit & (Win.Ms(t0 - start) < 30000) DO
			t1 := Win.Ticks(); dt := Win.Ms(t1 - t0) / 1000.0; t0 := t1;
			SimBlocking(dt, 10); Step(dt, TRUE, FALSE);
			IF Win.Ms(t0 - start) >= (last + 1) * 3000 THEN
				INC(last); Log.String("Listen t="); Log.Int(last * 3); Log.String(" машин "); Log.Int(aN);
				Log.String(" ближайшая "); Log.Int(SHORT(ENTIER(Aud.Nearest()))); Log.String(" м, мотор "); Log.Int(SHORT(ENTIER(Aud.Engine() * 100)));
				Log.String(", солнце "); Log.Int(SHORT(ENTIER(elevDeg))); Log.String(" кам "); Log.Int(SHORT(ENTIER(cx))); Log.String(" "); Log.Int(SHORT(ENTIER(cz))); Log.String(" высота "); Log.Int(SHORT(ENTIER(cy))); Log.Ln
			END
		END;
		Log.String("Listen: машин рядом "); Log.Int(aN); Log.String(" звук "); IF Aud.Active() THEN Log.String("есть") ELSE Log.String("нет") END; Log.Ln;
		Close
	END Listen;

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

	PROCEDURE SnapRes (VAR c: T.Census);
	(* Табло для снимка: части складываются (324 989 жителей, 08:19 полного города). *)
	BEGIN
		c.total := 324989; c.asleep := 0; c.home := 179197; c.work := 92000; c.school := 18000; c.shop := 23207;
		c.walk := 6983; c.waitBus := 120; c.onBus := 880; c.waitCar := 0; c.inCar := 4602; c.stored := 126681
	END SnapRes;

	PROCEDURE Snap*;
		VAR res, i: INTEGER;
	BEGIN
		T.Init(4000, 1, res); ASSERT(res = 0, 100);
		FOR i := 1 TO 600 DO T.Step END;
		IF ~Open("Gl3dTraffic", FALSE) THEN Log.String("Gl3dTraffic: нет окна"); Log.Ln; RETURN END;
		SetClock(12 * 60 + 30);
		SetView(TRUE); Draw; City.SavePPM("traffic-high"); Win.Swap;
		SetView(FALSE); Draw; City.SavePPM("traffic-low"); Win.Swap;
		vz := 3; SetView(FALSE); cx := cx - 1500; cz := cz + 600; cy := cy + 120; pitch := -0.2; Draw; City.SavePPM("traffic-x3"); Win.Swap; vz := 1;
		SetClock(8 * 60 + 55); SetView(FALSE); yaw := 2.25; pitch := -0.08; Draw; City.SavePPM("traffic-dawn"); Win.Swap;
		SetClock(18 * 60 + 30); SetView(FALSE); Draw; City.SavePPM("traffic-night"); Win.Swap;
		SetClock(19 * 60); SetView(TRUE); Draw; City.SavePPM("traffic-night-high"); Win.Swap;
		SetClock(12 * 60 + 30); SetView(FALSE); pitch := 0.45; Draw; City.SavePPM("sky-day"); Win.Swap;
		SetClock(15 * 60 + 50); SetView(FALSE); yaw := 3.3; pitch := 0.15; Draw; City.SavePPM("sky-sunset"); Win.Swap;
		SetClock(16 * 60 + 40); SetView(FALSE); yaw := 3.4; pitch := 0.25; Draw; City.SavePPM("sky-dusk"); Win.Swap;
		SetClock(21 * 60); SetView(FALSE); yaw := 3.14; pitch := 0.5; Draw; City.SavePPM("sky-night"); Win.Swap;
		SetClock(3 * 60 + 30); SetView(FALSE); Draw; Win.Swap;
		Log.String("Moon az "); Log.Int(ENTIER(Sky.moonAz)); Log.String(" alt "); Log.Int(ENTIER(Sky.moonAlt)); Log.String(" phase% "); Log.Int(ENTIER(Sky.moonPhase * 100)); Log.Ln;
		yaw := Sky.moonAz * Pi / 180; pitch := Sky.moonAlt * Pi / 180 - 0.05; Draw; City.SavePPM("sky-night2"); Win.Swap;
		fpsShown := 62; msTenths := 162; helpOn := TRUE; SetView(FALSE); Draw; City.SavePPM("traffic-help"); Win.Swap; helpOn := FALSE;
		T.residents := SnapRes; SnapRes(cen); fDrv := 4602; fStart := 0; fBg := 0; fPark := 4398; carEx := 812; carMeso := 3790; carPark := 4398;
		SetView(FALSE); Draw; City.SavePPM("traffic-residents"); Win.Swap; helpOn := TRUE; Draw; City.SavePPM("traffic-residents-help"); Win.Swap; helpOn := FALSE; T.residents := NIL;
		Win.Fullscreen(TRUE); Draw; Log.String("Gl3dTraffic: на весь экран "); IF Win.fullscreen THEN Log.String("да") ELSE Log.String("нет (драйвер не дал)") END;
		Log.String(", окно "); Log.Int(Win.width); Log.String(" x "); Log.Int(Win.height); Log.Ln; Win.Fullscreen(FALSE); Draw;
		Log.String("Gl3dTraffic: вершин статических "); Log.Int(sta.nVerts); Log.String(", динамических "); Log.Int(dyn.nVerts);
		Log.String(", машин нарисовано "); Log.Int(nCarsDrawn); Log.String(", glGetError "); Log.Int(Gl.GetError()); Log.Ln;
		Close
	END Snap;

	PROCEDURE PedPulse (n: INTEGER);
	BEGIN
		Ped.Step(n)
	END PedPulse;

	PROCEDURE SnapTransit*;
	(* Кадры 1280x720 Gl3d/traffic-transit*.ppm: автобусы, остановки и пешеходы у остановки ближе всего к центру карты (2000 машин, 1500 пешеходов, 8 минут модельного времени). *)
		VAR res, i, k, a, b, best, node, dx, dy, bd: INTEGER; d: LONGINT; ok: BOOLEAN;
	BEGIN
		T.SetBuses(TRUE); T.Init(2000, 1, res); ASSERT(res = 0, 100);
		IF ~T.busesOn THEN Log.String("Gl3dTraffic: нет файла маршрутов"); Log.Ln; RETURN END;
		Ped.Open(Ped.defPath, res); T.pulse := PedPulse;
		best := Bus.uNode[0]; bd := MAX(INTEGER);
		FOR k := 0 TO Bus.nu - 1 DO
			dx := Map.nx[Bus.uNode[k]] - Map.mapW DIV 2; dy := Map.ny[Bus.uNode[k]] - Map.mapH DIV 2;
			d := LONG(dx) * dx + LONG(dy) * dy;
			IF d < bd THEN bd := SHORT(d); best := Bus.uNode[k] END
		END;
		node := best;
		FOR i := 0 TO 1499 DO	(* пешеходы между перекрёстками в 150..600 м вокруг остановки *)
			a := Map.Nearest(Map.nx[node] + (i * 37) MOD 500 - 250, Map.ny[node] + (i * 53) MOD 500 - 250);
			b := Map.Nearest(Map.nx[node] + (i * 91) MOD 700 - 350, Map.ny[node] + (i * 29) MOD 700 - 350);
			IF a # b THEN ok := Ped.Start(i, i, a, b, 0) END
		END;
		FOR i := 1 TO 1900 DO T.Step END;
		IF ~Open("Gl3dTraffic", FALSE) THEN Log.String("Gl3dTraffic: нет окна"); Log.Ln; RETURN END;
		SetClock(8 * 60 + 30);
		cx := Map.nx[node] + 30.0; cz := -Map.ny[node] + 110.0; cy := Ground(cx, cz) * vz + 35; yaw := -0.2; pitch := -0.4;
		Draw; City.SavePPM("traffic-transit"); Win.Swap;
		cx := Map.nx[node] + 40.0; cz := -Map.ny[node] + 220.0; cy := Ground(cx, cz) * vz + 90; yaw := -0.1; pitch := -0.45;
		Draw; City.SavePPM("traffic-transit-far"); Win.Swap;
		Log.String("Gl3dTraffic: автобусов нарисовано "); Log.Int(nBusDrawn); Log.String(", столбов "); Log.Int(nPostDrawn); Log.String(", пешеходов "); Log.Int(nPedDrawn);
		Log.String(", пешеходов идёт "); Log.Int(Ped.active); Log.String(", glGetError "); Log.Int(Gl.GetError()); Log.Ln;
		T.pulse := NIL; Close
	END SnapTransit;

	PROCEDURE BenchView (high: BOOLEAN);
		CONST Frames = 300;
		VAR i, nc: INTEGER; tt: LONGINT; a0, a1: LONGINT; ms: REAL;
	BEGIN
		SetView(high); FOR i := 1 TO 20 DO Step(1 / 60, FALSE, FALSE) END;	(* прогрев *)
		Gl.Finish; a0 := Kernel.AllocCount(); tt := Win.Ticks();
		FOR i := 1 TO Frames DO Step(1 / 60, FALSE, FALSE) END;
		Gl.Finish; tt := Win.Ticks() - tt; a1 := Kernel.AllocCount();
		ms := Win.Ms(tt) / Frames; nc := nCarsDrawn;
		IF high THEN Log.String("  с высоты:") ELSE Log.String("  над улицей:") END;
		Log.String(" машин-коробок "); Log.Int(nc); Log.String(", точек "); Log.Int(nPtsDrawn); Log.String(", ячеек зданий "); Log.Int(nBldDrawn);
		Log.String(", мс/кадр "); Log.RealForm(ms, 6, 0, -3, " "); Log.String(" ("); Log.Int(ENTIER(1000 / ms));
		Log.String(" кадр/с), выделений за все кадры "); Log.Int(a1 - a0); Log.String(", glGetError "); Log.Int(Gl.GetError()); Log.Ln
	END BenchView;

	PROCEDURE BenchN (cars: INTEGER);
		VAR i, res: INTEGER;
	BEGIN
		T.Init(cars, 1, res); ASSERT(res = 0, 100);
		FOR i := 1 TO 100 DO T.Step END;
		IF ~Open("Gl3dTraffic", FALSE) THEN Log.String("Gl3dTraffic: нет окна"); Log.Ln; RETURN END;
		Log.String("Gl3dTraffic.Bench: машин задано "); Log.Int(cars); Log.String(", на дорогах "); Log.Int(T.onRoad); Log.Ln;
		BenchView(FALSE); BenchView(TRUE);
		Close
	END BenchN;

	PROCEDURE Bench*; BEGIN BenchN(5000) END Bench;
	PROCEDURE Bench20k*; BEGIN BenchN(20000) END Bench20k;

END Gl3dTraffic.
