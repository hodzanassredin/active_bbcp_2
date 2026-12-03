#!/bin/sh
# Инструменты вложенного Wayland-сеанса без sudo: sway (headless), grim, wtype, wl-clipboard, xdotool
# скачиваются пакетами apt-get download и распаковываются dpkg -x в .work/wl-root (системные пакеты не
# ставятся). Нужен доступ к зеркалу дистрибутива; пакеты берутся для текущего релиза.
#
#   tools/wayland-tools.sh        # скачать и распаковать (повторно — ничего не делает)
#
# tools/test-wayland.sh сам ищет sway в PATH, затем в .work/wl-root.
set -e
BB="$(cd "$(dirname "$0")/.." && pwd)"
R="$BB/.work/wl-root"
[ -x "$R/usr/bin/sway" ] && { echo "wayland-tools: уже есть $R"; exit 0; }
d="$BB/.work/wl-debs"; mkdir -p "$d" "$R"; cd "$d"
apt-get download sway libwlroots12t64 grim wtype wl-clipboard libxcb-ewmh2 libxcb-render-util0 \
	libxcb-xinput0 xdotool libxdo3 >/dev/null
for f in *.deb; do dpkg -x "$f" "$R"; done
echo "wayland-tools: готово: $R"
