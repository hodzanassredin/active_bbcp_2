#!/bin/sh
# Запуск 3D-окна Gl3dTrafficGui в BlackBox (ядро active) на дисплее хозяина: проверяет, что GL машины жив, и при поломке драйвера NVIDIA
# (пакет обновился, модуль ядра старый: nvidia-smi «Driver/library version mismatch», glxinfo «BadValue», в Log «Could not create GL context»)
# берёт программный Mesa EGL — окно открывается (кадров меньше). Починка по-настоящему — перезагрузка или перезагрузка модулей nvidia.
#   tools/traffic-gui.sh [Residents|Run|FastPace ...] [--CARS=80000] [--HALF=0] [--START=7] [--DAYS=30]
#   TRAFFIC_GL=mesa  — всегда программный Mesa;  TRAFFIC_GL=native — не проверять
BB="$(cd "$(dirname "$0")/.." && pwd)"
export BB_KERNEL="${BB_KERNEL:-active}"
. "$BB/tools/env.sh"
cmd="${1:-Residents}"; [ $# -gt 0 ] && shift
mode="${TRAFFIC_GL:-auto}"
mesa=/usr/share/glvnd/egl_vendor.d/50_mesa.json
if [ "$mode" = auto ]; then
	if command -v glxinfo >/dev/null 2>&1 && ! glxinfo -B >/dev/null 2>&1; then mode=mesa; else mode=native; fi
fi
if [ "$mode" = mesa ]; then
	[ -f "$mesa" ] || { echo "traffic-gui: нет $mesa (пакет libglx-mesa0 / libegl-mesa0)" >&2; exit 2; }
	echo "traffic-gui: GL драйвера машины не создаёт контекст — программный Mesa EGL (медленнее); починка — перезагрузка" >&2
	export __EGL_VENDOR_LIBRARY_FILENAMES="$mesa"
fi
cd "$INSTALL" && LD_LIBRARY_PATH="$INSTALL" exec ./blackbox --BB_RUN="Gl3dTrafficGui.$cmd" "$@"
