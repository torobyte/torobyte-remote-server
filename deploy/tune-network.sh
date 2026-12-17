#!/usr/bin/env bash
set -euo pipefail

# Optimización de red UDP + TCP BBR para Torobyte Remote Server (Coturn / WebRTC)
# Reduce drásticamente el descarte de paquetes UDP en ráfagas de video y estabiliza la nitidez.
# Uso:
#   curl -fsSL https://raw.githubusercontent.com/torobyte/torobyte-remote-server/main/deploy/tune-network.sh | sudo bash

if [[ "${EUID}" -ne 0 ]]; then
  echo "Error: ejecuta este script con sudo." >&2
  exit 1
fi

SYSCTL_FILE="/etc/sysctl.d/99-torobyte-network.conf"

echo "[1/3] Aplicando configuración óptima de buffers UDP y TCP BBR en ${SYSCTL_FILE}..."
cat > "${SYSCTL_FILE}" <<'EOF'
# Torobyte Remote Server — Optimización de red para WebRTC / Coturn
# Buffers UDP de 25 MB para evitar descarte de paquetes en ráfagas de video HD
net.core.rmem_max = 26214400
net.core.wmem_max = 26214400
net.core.rmem_default = 2097152
net.core.wmem_default = 2097152
net.ipv4.udp_rmem_min = 16384
net.ipv4.udp_wmem_min = 16384
net.core.netdev_max_backlog = 16384
net.core.somaxconn = 4096

# Control de congestión TCP BBR + Fair Queueing para señalización y WSS ultra-estable
net.core.default_qdisc = fq
net.ipv4.tcp_congestion_control = bbr
net.ipv4.tcp_fastopen = 3
EOF

echo "[2/3] Cargando módulo tcp_bbr y aplicando parámetros al kernel..."
modprobe tcp_bbr 2>/dev/null || true
sysctl --system >/dev/null 2>&1 || sysctl -p "${SYSCTL_FILE}"

echo "[3/3] Verificando valores activos:"
echo "  - tcp_congestion_control: $(sysctl -n net.ipv4.tcp_congestion_control 2>/dev/null || echo 'N/A')"
echo "  - net.core.rmem_max:      $(sysctl -n net.core.rmem_max 2>/dev/null || echo 'N/A')"
echo "  - net.core.wmem_max:      $(sysctl -n net.core.wmem_max 2>/dev/null || echo 'N/A')"
echo "✅ Optimización de red aplicada correctamente."
