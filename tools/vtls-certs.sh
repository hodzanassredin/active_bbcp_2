#!/bin/sh
# Сертификаты узлов для TLS сети ActorV (ActorVTls, ADR 0100).
#
#   tools/vtls-certs.sh [--cnsa] КАТАЛОГ УЗЕЛ...
#
# Создаёт в КАТАЛОГЕ:
#   ca.pem, ca.key              — корень кластера (CA:TRUE);
#   <узел>.pem, <узел>.key      — сертификат и ключ узла, имя узла — в SAN (DNS),
#                                 EKU serverAuth и clientAuth;
#   foreign-ca.pem, foreign-ca.key — чужой корень (порча «чужой корень»);
#   foreign-<узел>.pem/.key     — тот же узел, подписанный чужим корнем;
#   stolen-<узел>.key           — чужой ключ к сертификату узла (порча «чужой ключ»);
#   <узел>-next.pem, <узел>-next.key — второй сертификат узла (новый ключ, то же имя, тот же корень):
#                                 им заменяют <узел>.pem/.key при смене сертификата без перезапуска.
# Серийный номер сертификата для списка отозванных: openssl x509 -in <узел>.pem -noout -serial
# Ключи — ECDSA P-256 (SHA-256); с --cnsa — P-384 (SHA-384), как требует режим CNSA.
# openssl нужен только для выдачи, не для работы.
set -eu
CURVE=prime256v1; MD=sha256
if [ "${1:-}" = "--cnsa" ]; then CURVE=secp384r1; MD=sha384; shift; fi
[ $# -ge 2 ] || { echo "vtls-certs: нужен каталог и хотя бы один узел" >&2; exit 2; }
DIR=$1; shift
OPENSSL=${OPENSSL:-openssl}
mkdir -p "$DIR"; DIR=$(cd "$DIR" && pwd)

key() { "$OPENSSL" ecparam -name "$CURVE" -genkey -noout | "$OPENSSL" pkcs8 -topk8 -nocrypt -out "$1"; }

root() {	# key pem cn
	key "$1"
	"$OPENSSL" req -x509 -new -key "$1" -"$MD" -days 36500 -subj "/CN=$3" \
		-addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" -out "$2"
}

node() {	# san key pem ca cakey
	ext=$DIR/.ext.$$
	key "$2"
	"$OPENSSL" req -new -key "$2" -subj "/CN=$1" -out "$DIR/.csr.$$"
	printf '%s\n' "basicConstraints=critical,CA:FALSE" "keyUsage=critical,digitalSignature" \
		"extendedKeyUsage=serverAuth,clientAuth" "subjectAltName=DNS:$1" > "$ext"
	"$OPENSSL" x509 -req -in "$DIR/.csr.$$" -CA "$4" -CAkey "$5" -CAcreateserial -days 36500 -"$MD" \
		-extfile "$ext" -out "$3" 2>/dev/null
	rm -f "$ext" "$DIR/.csr.$$"
}

root "$DIR/ca.key" "$DIR/ca.pem" "ActorV cluster root"
root "$DIR/foreign-ca.key" "$DIR/foreign-ca.pem" "Foreign root"
for n in "$@"; do
	case "$n" in *[!A-Za-z0-9_.-]*|'') echo "vtls-certs: недопустимое имя узла '$n'" >&2; exit 2;; esac
	node "$n" "$DIR/$n.key" "$DIR/$n.pem" "$DIR/ca.pem" "$DIR/ca.key"
	node "$n" "$DIR/$n-next.key" "$DIR/$n-next.pem" "$DIR/ca.pem" "$DIR/ca.key"
	node "$n" "$DIR/foreign-$n.key" "$DIR/foreign-$n.pem" "$DIR/foreign-ca.pem" "$DIR/foreign-ca.key"
	key "$DIR/stolen-$n.key"
done
rm -f "$DIR"/*.srl
echo "vtls-certs: $DIR, узлов $#"
