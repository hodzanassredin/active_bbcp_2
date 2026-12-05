#!/bin/sh
# Сертификаты узлов для TLS сети ActorV (ActorVTls, ADR 0100).
#
#   tools/vtls-certs.sh [--cnsa | --slhdsa] КАТАЛОГ УЗЕЛ...
#
# Создаёт в КАТАЛОГЕ:
#   ca.pem, ca.key              — корень кластера (CA:TRUE);
#   <узел>.pem, <узел>.key      — сертификат и ключ узла, имя узла — в SAN (DNS),
#                                 EKU serverAuth и clientAuth;
#   foreign-ca.pem, foreign-ca.key — чужой корень (порча «чужой корень»);
#   foreign-<узел>.pem/.key     — тот же узел, подписанный чужим корнем;
#   stolen-<узел>.key           — чужой ключ к сертификату узла (порча «чужой ключ»);
#   <узел>-next.pem, <узел>-next.key — второй сертификат узла (новый ключ, то же имя, тот же корень):
#                                 им заменяют <узел>.pem/.key при смене сертификата без перезапуска;
#   <узел>-expired.pem/.key     — сертификат узла с истёкшим сроком (2020-01-01 .. 2021-01-01), тот же корень;
#   <узел>-future.pem/.key      — сертификат узла, срок которого ещё не начался (2099 .. 2100);
#   crl-<узел>.pem              — CRL корня кластера с отозванным <узел>.pem;
#   crl-empty.pem               — CRL корня без отозванных;
#   crl-expired.pem             — CRL корня с истёкшим nextUpdate (отзывает первый узел);
#   crl-foreign.pem             — CRL чужого корня (другой издатель) с первым узлом;
#   crl-forged.pem              — CRL с именем издателя корня кластера, но подписью другого ключа.
# Серийный номер сертификата для списка отозванных: openssl x509 -in <узел>.pem -noout -serial
# Ключи — ECDSA P-256 (SHA-256); с --cnsa — P-384 (SHA-384), как требует режим CNSA; с --slhdsa — SLH-DSA-SHA2-128s
# (FIPS 205, RFC 9909; подпись чистая, без хеша: рукопожатие ActorVTls с ней подписывает схема slhdsa_sha2_128s, ADR 0109).
# Режимы --cnsa и --slhdsa несовместимы: SLH-DSA в список CNSA 2.0 не входит (ADR 0102).
# --slhdsa требует openssl 3.5 и новее (SLH-DSA); без него скрипт отказывается. Ветка --slhdsa прогнана с openssl 3.5.10
# (05.12.2026, OPENSSL=путь): корень и лист проверены Crypto_devO35.TestVtlsChain; Actor_devVTls.TestProcSlhDsa проверяет
# тот же путь на сертификатах, собранных кодом.
# openssl нужен только для выдачи, не для работы.
set -eu
CURVE=prime256v1; MD=sha256; MDOPT=-sha256; MDCNF=sha256; ALG=ec
if [ "${1:-}" = "--cnsa" ]; then CURVE=secp384r1; MD=sha384; MDOPT=-sha384; MDCNF=sha384; shift
elif [ "${1:-}" = "--slhdsa" ]; then ALG=slh; MD=""; MDOPT=""; MDCNF=default; shift; fi
[ $# -ge 2 ] || { echo "vtls-certs: нужен каталог и хотя бы один узел" >&2; exit 2; }
DIR=$1; shift
OPENSSL=${OPENSSL:-openssl}
mkdir -p "$DIR"; DIR=$(cd "$DIR" && pwd)

if [ "$ALG" = slh ]; then
	"$OPENSSL" list -signature-algorithms 2>/dev/null | grep -qi "SLH-DSA-SHA2-128s" \
		|| { echo "vtls-certs: --slhdsa: нужен openssl 3.5 или новее с SLH-DSA (OPENSSL=путь)" >&2; exit 2; }
fi

key() {
	if [ "$ALG" = slh ]; then "$OPENSSL" genpkey -algorithm SLH-DSA-SHA2-128s -out "$1"
	else "$OPENSSL" ecparam -name "$CURVE" -genkey -noout | "$OPENSSL" pkcs8 -topk8 -nocrypt -out "$1"
	fi
}

root() {	# key pem cn
	key "$1"
	"$OPENSSL" req -x509 -new -key "$1" $MDOPT -days 36500 -subj "/CN=$3" \
		-addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" -out "$2"
}

node() {	# san key pem ca cakey
	ext=$DIR/.ext.$$
	key "$2"
	"$OPENSSL" req -new -key "$2" -subj "/CN=$1" -out "$DIR/.csr.$$"
	printf '%s\n' "basicConstraints=critical,CA:FALSE" "keyUsage=critical,digitalSignature" \
		"extendedKeyUsage=serverAuth,clientAuth" "subjectAltName=DNS:$1" > "$ext"
	"$OPENSSL" x509 -req -in "$DIR/.csr.$$" -CA "$4" -CAkey "$5" -CAcreateserial -days 36500 $MDOPT \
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
# --- сертификаты с несвоевременным сроком и CRL: openssl ca ----------------------------------------
CA=$DIR/.ca.$$; mkdir -p "$CA"
cat > "$CA/ca.cnf" <<EOF
[ca]
default_ca = CA_default
[CA_default]
database = $CA/index
serial = $CA/serial
crlnumber = $CA/crlnumber
new_certs_dir = $CA
default_md = $MDCNF
default_crl_days = 36500
policy = pol
unique_subject = no
[pol]
commonName = supplied
EOF
: > "$CA/index"; echo 01 > "$CA/crlnumber"; "$OPENSSL" rand -hex 16 > "$CA/serial"
dated() {	# san key pem start end
	ext=$DIR/.ext.$$
	key "$2"
	"$OPENSSL" req -new -key "$2" -subj "/CN=$1" -out "$DIR/.csr.$$"
	printf '%s\n' "basicConstraints=critical,CA:FALSE" "keyUsage=critical,digitalSignature" \
		"extendedKeyUsage=serverAuth,clientAuth" "subjectAltName=DNS:$1" > "$ext"
	"$OPENSSL" ca -batch -config "$CA/ca.cnf" -cert "$DIR/ca.pem" -keyfile "$DIR/ca.key" -in "$DIR/.csr.$$" \
		-startdate "$4" -enddate "$5" -extfile "$ext" -notext -out "$3" 2>/dev/null
	rm -f "$ext" "$DIR/.csr.$$"
}
index_of() {	# сертификат -> запись index об отозванном
	ser=$("$OPENSSL" x509 -in "$1" -noout -serial | cut -d= -f2)
	printf 'R\t991231235959Z\t261204000000Z\t%s\tunknown\t/CN=x\n' "$ser"
}
crl() {	# out ca cakey начало конец сертификат...
	out=$1; cacert=$2; cakey=$3; from=$4; to=$5; shift 5
	: > "$CA/index"
	for c in "$@"; do index_of "$c" >> "$CA/index"; done
	"$OPENSSL" ca -config "$CA/ca.cnf" -cert "$cacert" -keyfile "$cakey" -gencrl -crl_lastupdate "$from" \
		-crl_nextupdate "$to" -out "$out" 2>/dev/null
}
for n in "$@"; do
	dated "$n" "$DIR/$n-expired.key" "$DIR/$n-expired.pem" 20200101000000Z 20210101000000Z
	dated "$n" "$DIR/$n-future.key" "$DIR/$n-future.pem" 20990101000000Z 21000101000000Z
done
NOW=$(date -u -d "1 day ago" +%Y%m%d%H%M%SZ)
for n in "$@"; do crl "$DIR/crl-$n.pem" "$DIR/ca.pem" "$DIR/ca.key" "$NOW" 21261101000000Z "$DIR/$n.pem"; done
crl "$DIR/crl-empty.pem" "$DIR/ca.pem" "$DIR/ca.key" "$NOW" 21261101000000Z
crl "$DIR/crl-expired.pem" "$DIR/ca.pem" "$DIR/ca.key" 20200101000000Z 20210101000000Z "$DIR/$1.pem"
crl "$DIR/crl-foreign.pem" "$DIR/foreign-ca.pem" "$DIR/foreign-ca.key" "$NOW" 21261101000000Z "$DIR/$1.pem"
root "$CA/forger.key" "$CA/forger.pem" "ActorV cluster root"
crl "$DIR/crl-forged.pem" "$CA/forger.pem" "$CA/forger.key" "$NOW" 21261101000000Z "$DIR/$1.pem"
rm -rf "${CA:?}"
rm -f "${DIR:?}"/*.srl
echo "vtls-certs: $DIR, узлов $#"
