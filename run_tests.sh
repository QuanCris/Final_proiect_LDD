#!/usr/bin/env bash
# run_tests.sh - chay toan bo bo test cho sbpipe.ko, ma thoat 0 khi tat ca dat.
#
#   sudo ./run_tests.sh                  # driver dung (driver/sbpipe.c)
#   sudo ./run_tests.sh --bug 1          # ban co y bo lock
#   sudo ./run_tests.sh --bug 2          # ban co y ngu khi giu lock
#   sudo STRESS_SECONDS=120 ./run_tests.sh
#
# Log ghi vao logs/<bien the>/test_run.log va logs/<bien the>/dmesg.log.
# Moi test case duoc bao boi hai dong danh dau trong kernel log; bat ky dong
# Oops/BUG/WARNING... nao xuat hien giua hai dau danh dau deu lam test do FAIL.

set -u

ROOT=$(cd "$(dirname "$0")" && pwd)
BUG=0
STRESS_SECONDS=${STRESS_SECONDS:-60}
FUNC_TIMEOUT=${FUNC_TIMEOUT:-120}

while [ $# -gt 0 ]; do
	case "$1" in
	--bug) BUG=$2; shift 2 ;;
	-h|--help) sed -n '2,12p' "$0"; exit 0 ;;
	*) echo "unknown option $1"; exit 2 ;;
	esac
done

if [ "$(id -u)" -ne 0 ]; then
	echo "can quyen root (insmod/rmmod): sudo $0 $*"
	exit 2
fi

if [ "$BUG" = 0 ]; then
	VARIANT=correct
	SRC=$ROOT/driver
else
	VARIANT=bug$BUG
	SRC=$ROOT/build/bug$BUG
fi
OUT=$ROOT/logs/$VARIANT
mkdir -p "$OUT"
exec > >(tee "$OUT/test_run.log") 2>&1

KO=$SRC/sbpipe.ko
FUNC=$ROOT/tests/func_test
STRESS=$ROOT/tests/stress_test
BAD='Oops|BUG:|kernel BUG|invalid opcode|WARNING:|Call Trace|general protection|scheduling while atomic|sleeping function called|blocked for more than|soft lockup|hard LOCKUP|self-detected stall|kernel panic|list_(add|del) corruption|usercopy:|UBSAN|KASAN|refcount_t:'

declare -A RESULT NOTE
ORDER=()

# Moi lan chay co ma rieng de dau danh dau khong trung voi lan chay truoc
RUN_ID=$(date +%s)
kmark() { echo "sbpipe-test[$RUN_ID]: $*" > /dev/kmsg; }

# In cac dong kernel log nam giua hai dong danh dau (khong gom dau danh dau)
klog_between() {
	dmesg | awk -v a="sbpipe-test[$RUN_ID]: $1" -v b="sbpipe-test[$RUN_ID]: $2" '
		index($0, a) { on = 1; next }
		index($0, b) { on = 0 }
		on'
}

# In cac dong loi giua hai dau danh dau. Neu khong doc duoc dmesg hoac khong
# tim thay dau danh dau thi cung in ra mot dong loi, de test khong PASS nham.
klog_bad() {
	local log
	if ! log=$(dmesg 2>&1); then
		echo "KHONG DOC DUOC DMESG: $log"
		return
	fi
	if ! grep -qF "sbpipe-test[$RUN_ID]: $1" <<< "$log" ||
	   ! grep -qF "sbpipe-test[$RUN_ID]: $2" <<< "$log"; then
		echo "KHONG TIM THAY DAU DANH DAU '$1' / '$2' TRONG DMESG"
		return
	fi
	klog_between "$1" "$2" | grep -E "$BAD"
}

record() {	# record ID PASS|FAIL "ghi chu"
	RESULT[$1]=$2
	NOTE[$1]=$3
	ORDER+=("$1")
}

# run_tc ID TIMEOUT lenh...   : chay lenh, kiem tra ma thoat va kernel log
run_tc() {
	local id=$1 tmo=$2 rc bad
	shift 2
	kmark "[$id] begin"
	timeout -s KILL "$tmo" "$@"
	rc=$?
	sleep 0.2
	kmark "[$id] end"
	bad=$(klog_bad "[$id] begin" "[$id] end")
	if [ -n "$bad" ]; then
		echo "    dmesg trong luc chay $id co loi:"
		echo "$bad" | sed 's/^/      /'
		record "$id" FAIL "dmesg co loi/khong kiem tra duoc"
	elif [ $rc -eq 124 ] || [ $rc -eq 137 ]; then
		record "$id" FAIL "qua thoi gian ${tmo}s (bi kill)"
	elif [ $rc -ne 0 ]; then
		record "$id" FAIL "ma thoat $rc"
	else
		record "$id" PASS ""
	fi
	echo "  => $id ${RESULT[$id]} ${NOTE[$id]}"
	echo
}

check() {	# check "mo ta" lenh... : in ket qua mot buoc trong test shell
	if "${@:2}"; then
		echo "    [ok]   $1"
		return 0
	fi
	echo "    [FAIL] $1"
	return 1
}

load() {
	insmod "$KO" "$@" && udevadm settle 2>/dev/null
	for _ in $(seq 50); do
		[ -c /dev/sbpipe0 ] && [ -c /dev/sbpipe1 ] && return 0
		sleep 0.1
	done
	return 1
}

no_residue() {
	! lsmod | grep -qw '^sbpipe' &&
	! ls /dev/sbpipe* >/dev/null 2>&1 &&
	[ ! -e /sys/class/sbpipe ] &&
	[ ! -e /sys/module/sbpipe ] &&
	! grep -qw sbpipe /proc/devices
}

# ---------------------------------------------------------------------------
echo "=================================================================="
echo " sbpipe test suite  -  variant: $VARIANT  -  $(date '+%F %T %Z')"
echo "=================================================================="
echo "kernel   : $(uname -r)  ($(uname -m))"
echo "host     : $(hostname), $(. /etc/os-release; echo "$PRETTY_NAME")"
echo "cpus     : $(nproc) ($(lscpu | sed -n 's/^Model name: *//p'))"
echo "compiler : $(gcc --version | head -1)"
echo "stress   : ${STRESS_SECONDS}s"
echo "run id   : $RUN_ID"
echo

lsmod | grep -qw '^sbpipe' && rmmod sbpipe
kmark "===== suite begin ($VARIANT) ====="

# --- Bien dich ---------------------------------------------------------------
echo "---- build ----"
if [ "$BUG" != 0 ]; then
	rm -rf "$SRC" && mkdir -p "$SRC"
	cp "$ROOT/driver/sbpipe.c" "$ROOT/driver/Kbuild" "$ROOT/driver/Makefile" "$SRC/"
fi
make -C "$SRC" clean >/dev/null 2>&1
make -C "$SRC" SBPIPE_BUG="$BUG" 2>&1 | tee "$OUT/build_driver.log"
make -C "$SRC" SBPIPE_BUG="$BUG" clean >/dev/null 2>&1
make -C "$SRC" SBPIPE_BUG="$BUG" W=1 > "$OUT/build_driver_W1.log" 2>&1
make -C "$ROOT/tests" clean >/dev/null
make -C "$ROOT/tests" 2>&1 | tee "$OUT/build_tests.log"
WARN=$(cat "$OUT/build_driver.log" "$OUT/build_driver_W1.log" "$OUT/build_tests.log" |
	grep -ciE 'warning:|error:')
echo "warnings/errors (driver, driver W=1, tests): $WARN"
echo

# --- TC01: bien dich, nap, tao node tu dong ----------------------------------
echo "[TC01] build khong canh bao, nap module, /dev/sbpipe0..1 tu dong"
kmark "[TC01] begin"
ok=1
check "0 warning khi bien dich (make, make W=1, tests)" [ "$WARN" -eq 0 ] || ok=0
check "vermagic = $(modinfo -F vermagic "$KO" | cut -d' ' -f1) khop uname -r" \
	[ "$(modinfo -F vermagic "$KO" | cut -d' ' -f1)" = "$(uname -r)" ] || ok=0
check "insmod sbpipe.ko" load || ok=0
ls -l /dev/sbpipe0 /dev/sbpipe1 2>&1 | sed 's/^/      /'
MAJ=$(awk '$2 == "sbpipe" { print $1 }' /proc/devices)
echo "      /proc/devices: $MAJ sbpipe"
for i in 0 1; do
	echo "      /sys/class/sbpipe/sbpipe$i/dev = $(cat /sys/class/sbpipe/sbpipe$i/dev 2>/dev/null)"
	check "sbpipe$i la char device $MAJ:$i" \
		[ "$(stat -c '%F %t:%T' /dev/sbpipe$i 2>/dev/null)" = \
		  "character special file $(printf '%x' "$MAJ"):$i" ] || ok=0
	check "sysfs dev cua sbpipe$i = $MAJ:$i" \
		[ "$(cat /sys/class/sbpipe/sbpipe$i/dev 2>/dev/null)" = "$MAJ:$i" ] || ok=0
done
check "capacity mac dinh = 4096" \
	[ "$(cat /sys/module/sbpipe/parameters/capacity 2>/dev/null)" = 4096 ] || ok=0
dmesg | grep 'sbpipe: registered' | tail -2 | sed 's/^/      /'
chmod 666 /dev/sbpipe0 /dev/sbpipe1
kmark "[TC01] end"
bad=$(klog_bad "[TC01] begin" "[TC01] end")
[ -n "$bad" ] && { echo "$bad"; ok=0; }
[ $ok = 1 ] && record TC01 PASS "" || record TC01 FAIL "xem log"
echo "  => TC01 ${RESULT[TC01]}"
echo

# --- TC02..TC13, TC15: test chuc nang ---------------------------------------
for id in TC02 TC03 TC04 TC05 TC06 TC07 TC08 TC09 TC10 TC11 TC12 TC13; do
	run_tc "$id" "$FUNC_TIMEOUT" "$FUNC" "$id"
done

# TC11 phu: strace phai thay ERESTARTSYS tu driver
if command -v strace >/dev/null; then
	echo "[TC11b] strace: driver tra ve ERESTARTSYS khi dang ngu nhan signal"
	kmark "[TC11b] begin"
	timeout -s KILL "$FUNC_TIMEOUT" strace -f -qq -e trace=read,write \
		-e signal=SIGUSR1 -o "$OUT/tc11.strace" "$FUNC" TC11 >/dev/null
	rc=$?
	sleep 0.2
	kmark "[TC11b] end"
	grep -E 'ERESTARTSYS' "$OUT/tc11.strace" | head -4 | sed 's/^/      /'
	n=$(grep -c 'ERESTARTSYS' "$OUT/tc11.strace")
	echo "      so lan ERESTARTSYS trong strace: $n"
	bad=$(klog_bad "[TC11b] begin" "[TC11b] end")
	if [ -n "$bad" ]; then
		echo "    dmesg trong luc chay TC11b co loi:"
		echo "$bad" | sed 's/^/      /'
		record TC11b FAIL "dmesg co loi/khong kiem tra duoc"
	elif [ $rc -eq 0 ] && [ "$n" -ge 4 ]; then
		record TC11b PASS ""
	else
		record TC11b FAIL "rc=$rc, ERESTARTSYS=$n"
	fi
	echo "  => TC11b ${RESULT[TC11b]}"
	echo
fi

# --- TC15: hai thiet bi doc lap, tham so capacity ----------------------------
echo "[TC15] capacity mac dinh, capacity=128, capacity=10 bi tu choi"
kmark "[TC15] begin"
ok=1
"$FUNC" TC15 || ok=0
rmmod sbpipe
check "insmod capacity=128" load capacity=128 || ok=0
chmod 666 /dev/sbpipe0 /dev/sbpipe1
"$FUNC" TC15 || ok=0
rmmod sbpipe
out=$(insmod "$KO" capacity=10 2>&1)
rc=$?
echo "      insmod capacity=10 -> rc=$rc: $out"
check "capacity=10 bi tu choi" [ $rc -ne 0 ] || ok=0
check "khong de lai node/class/major sau lan nap loi" no_residue || ok=0
check "nap lai capacity mac dinh" load || ok=0
chmod 666 /dev/sbpipe0 /dev/sbpipe1
kmark "[TC15] end"
bad=$(klog_bad "[TC15] begin" "[TC15] end")
[ -n "$bad" ] && { echo "$bad"; ok=0; }
[ $ok = 1 ] && record TC15 PASS "" || record TC15 FAIL "xem log"
echo "  => TC15 ${RESULT[TC15]}"
echo

# --- TC16: stress test hai thiet bi song song --------------------------------
echo "[TC16] stress ${STRESS_SECONDS}s: sbpipe0 (4W/4R, 48 B) va sbpipe1 (4W/4R, 64 B) cung luc"
kmark "[TC16] begin"
timeout -s KILL $((STRESS_SECONDS + 90)) "$STRESS" -d /dev/sbpipe0 -w 4 -r 4 \
	-t "$STRESS_SECONDS" -s 48 -n TC16a > "$OUT/stress0.log" 2>&1 &
p0=$!
timeout -s KILL $((STRESS_SECONDS + 90)) "$STRESS" -d /dev/sbpipe1 -w 4 -r 4 \
	-t "$STRESS_SECONDS" -s 64 -n TC16b > "$OUT/stress1.log" 2>&1 &
p1=$!
wait $p0; rc0=$?
wait $p1; rc1=$?
cat "$OUT/stress0.log" "$OUT/stress1.log"
sleep 0.2
kmark "[TC16] end"
bad=$(klog_bad "[TC16] begin" "[TC16] end")
if [ -n "$bad" ]; then
	echo "$bad"
	record TC16 FAIL "dmesg co loi"
elif [ $rc0 -ne 0 ] || [ $rc1 -ne 0 ]; then
	record TC16 FAIL "sbpipe0 rc=$rc0, sbpipe1 rc=$rc1"
else
	record TC16 PASS ""
fi
echo "  => TC16 ${RESULT[TC16]} ${NOTE[TC16]}"
echo

run_tc TC17 "$FUNC_TIMEOUT" "$FUNC" TC17

# --- TC14: rmmod khi con file mo ---------------------------------------------
echo "[TC14] rmmod bi tu choi khi con file mo; dong het thi go sach"
kmark "[TC14] begin"
ok=1
exec 3</dev/sbpipe0
echo "      fd 3 dang mo /dev/sbpipe0; lsmod: $(lsmod | grep -w '^sbpipe')"
out=$(rmmod sbpipe 2>&1)
rc=$?
echo "      rmmod -> rc=$rc: $out"
check "rmmod bi tu choi khi con fd mo" [ $rc -ne 0 ] || ok=0
check "module van con nap" [ -d /sys/module/sbpipe ] || ok=0
exec 3<&-
# Tien trinh phu giu fd ghi; script khong tu giu fd nen khong the bi ket
# trong close() neu driver loi (vd. reader ngu ma van giu mutex).
sleep 600 4>/dev/sbpipe1 &
holder=$!
sleep 0.3
cat /dev/sbpipe1 > /dev/null &
catpid=$!
sleep 0.5
echo "      pid $holder giu fd ghi /dev/sbpipe1; cat (pid $catpid) dang ngu trong read():" \
	"state=$(awk '{print $3}' /proc/$catpid/stat 2>/dev/null)" \
	"wchan=$(cat /proc/$catpid/wchan 2>/dev/null)"
out=$(rmmod sbpipe 2>&1)
rc=$?
echo "      rmmod -> rc=$rc: $out"
check "rmmod bi tu choi khi reader dang ngu" [ $rc -ne 0 ] || ok=0
kill $holder
for _ in $(seq 50); do
	kill -0 $catpid 2>/dev/null || break
	sleep 0.1
done
if kill -0 $catpid 2>/dev/null; then
	echo "      cat khong nhan EOF sau 5 s khi writer cuoi dong"
	kill -9 $catpid
fi
wait $catpid 2>/dev/null
catrc=$?
echo "      writer cuoi dong: cat thoat voi ma $catrc"
check "cat nhan EOF va thoat binh thuong (ma 0)" [ $catrc -eq 0 ] || ok=0
wait $holder 2>/dev/null
check "rmmod thanh cong sau khi dong het file" rmmod sbpipe || ok=0
check "khong con /dev/sbpipe*, /sys/class/sbpipe, /sys/module/sbpipe, major" no_residue || ok=0
check "nap/go lai lan nua van sach" bash -c "insmod '$KO' && rmmod sbpipe" || ok=0
check "khong de lai gi" no_residue || ok=0
kmark "[TC14] end"
bad=$(klog_bad "[TC14] begin" "[TC14] end")
[ -n "$bad" ] && { echo "$bad"; ok=0; }
[ $ok = 1 ] && record TC14 PASS "" || record TC14 FAIL "xem log"
echo "  => TC14 ${RESULT[TC14]}"
echo

# --- TC18: toan bo kernel log cua lan chay ----------------------------------
kmark "===== suite end ($VARIANT) ====="
echo "[TC18] dmesg toan bo lan chay khong co Oops/BUG/WARNING"
klog_between "===== suite begin ($VARIANT) =====" "===== suite end ($VARIANT) =====" \
	> "$OUT/dmesg_suite.log"
dmesg > "$OUT/dmesg.log"
# klog_bad con bao loi neu khong doc duoc dmesg hoac mat dau danh dau
bad=$(klog_bad "===== suite begin ($VARIANT) =====" "===== suite end ($VARIANT) =====")
nbad=$(grep -c . <<< "$bad")
echo "      so dong kernel log trong lan chay: $(wc -l < "$OUT/dmesg_suite.log"), dong loi: $nbad"
[ -n "$bad" ] && echo "$bad" | head -20 | sed 's/^/      /'
echo "      tainted=$(cat /proc/sys/kernel/tainted) (4096 = module ngoai cay, 8192 = module chua ky)"
[ "$nbad" -eq 0 ] && record TC18 PASS "" || record TC18 FAIL "$nbad dong loi"
echo "  => TC18 ${RESULT[TC18]}"
echo

# --- Tong ket ----------------------------------------------------------------
echo "=================================================================="
echo " KET QUA ($VARIANT)"
echo "=================================================================="
pass=0
fail=0
for id in $(printf '%s\n' "${ORDER[@]}" | sort -u); do
	printf "  %-6s %-4s %s\n" "$id" "${RESULT[$id]}" "${NOTE[$id]}"
	if [ "${RESULT[$id]}" = PASS ]; then
		pass=$((pass + 1))
	else
		fail=$((fail + 1))
	fi
done
echo "------------------------------------------------------------------"
echo "  $pass dat, $fail khong dat"
lsmod | grep -qw '^sbpipe' && rmmod sbpipe 2>/dev/null
[ $fail -eq 0 ] && exit 0 || exit 1
