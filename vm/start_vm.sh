#!/usr/bin/env bash
# Khoi dong may ao Ubuntu 26.04 (x86-64, kernel 7.0) bang QEMU/KVM tren WSL2.
# Lan dau: tao overlay qcow2 tu cloud image va seed cloud-init (NoCloud qua HTTP).
#
#   ./start_vm.sh            # chay QEMU o foreground, console noi tiep -> console.log
#   ssh -p 2223 -i id_vm student@127.0.0.1
#
# Can quyen doc/ghi /dev/kvm (chay bang root hoac user thuoc nhom kvm).
set -euo pipefail

VM_DIR=${VM_DIR:-$HOME/ldd_final/vm}
BASE=${BASE:-$VM_DIR/ubuntu-26.04-server-cloudimg-amd64.img}
DISK=$VM_DIR/sbpipe-vm.qcow2
SEED=$VM_DIR/seed
CPUS=${CPUS:-4}
MEM=${MEM:-4096}
SSH_PORT=${SSH_PORT:-2223}
SEED_PORT=${SEED_PORT:-8008}

cd "$VM_DIR"

if [ ! -f id_vm ]; then
	ssh-keygen -q -t ed25519 -N "" -C "student@uetsys" -f id_vm
fi

if [ ! -f "$DISK" ]; then
	qemu-img create -q -f qcow2 -F qcow2 -b "$BASE" "$DISK" 16G
fi

mkdir -p "$SEED"
cat > "$SEED/meta-data" <<EOF
instance-id: sbpipe-vm-01
local-hostname: uetsys
EOF
cat > "$SEED/user-data" <<EOF
#cloud-config
hostname: uetsys
users:
  - name: student
    gecos: LDD student
    shell: /bin/bash
    sudo: ALL=(ALL) NOPASSWD:ALL
    groups: [adm, sudo]
    ssh_authorized_keys:
      - $(cat id_vm.pub)
ssh_pwauth: false
EOF
: > "$SEED/vendor-data"

# cloud-init lay seed tu http://10.0.2.2:$SEED_PORT/ (10.0.2.2 = host trong QEMU user net)
python3 -m http.server "$SEED_PORT" --bind 127.0.0.1 --directory "$SEED" \
	>/dev/null 2>&1 &
HTTP_PID=$!
trap 'kill $HTTP_PID 2>/dev/null || true' EXIT

# Co quyen /dev/kvm thi dung KVM, neu khong dung TCG da luong (MTTCG):
# moi vCPU la mot thread rieng tren host nen cac luong van chay song song that.
if [ -w /dev/kvm ]; then
	ACCEL=(-accel kvm -cpu host)
else
	ACCEL=(-accel tcg,thread=multi,tb-size=512 -cpu max)
fi

qemu-system-x86_64 \
	-name sbpipe-vm \
	-machine q35 \
	"${ACCEL[@]}" \
	-smp "$CPUS" \
	-m "$MEM" \
	-drive file="$DISK",if=virtio,format=qcow2 \
	-netdev user,id=n0,hostfwd=tcp:127.0.0.1:"$SSH_PORT"-:22 \
	-device virtio-net-pci,netdev=n0 \
	-smbios type=1,serial="ds=nocloud;s=http://10.0.2.2:$SEED_PORT/" \
	-display none \
	-serial file:"$VM_DIR/console.log"
