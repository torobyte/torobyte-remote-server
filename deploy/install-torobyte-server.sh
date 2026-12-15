#!/usr/bin/env bash
# ==============================================================================
# Instalador automático todo-en-uno de Torobyte Remote Server (VPS Ubuntu/Debian)
# Uso:
#   curl -fsSL https://raw.githubusercontent.com/torobyte/torobyte-remote-server/main/deploy/install-torobyte-server.sh | sudo bash
# ==============================================================================
set -euo pipefail

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
CYAN='\033[0;36m'
BOLD='\033[1m'
NC='\033[0m'

info()  { echo -e "${CYAN}[INFO]${NC} $*"; }
ok()    { echo -e "${GREEN}[OK]${NC}   $*"; }
warn()  { echo -e "${YELLOW}[AVISO]${NC} $*"; }
err()   { echo -e "${RED}[ERROR]${NC} $*" >&2; exit 1; }

if [[ "${EUID}" -ne 0 ]]; then
  err "Ejecuta este instalador como root o usando: sudo bash"
fi

if ! command -v apt-get >/dev/null 2>&1; then
  err "Este instalador está diseñado para servidores Ubuntu o Debian (apt-get)."
fi

clear || true
echo -e "${BOLD}${CYAN}"
echo "=================================================================="
echo "       INSTALADOR AUTOMÁTICO — TOROBYTE REMOTE SERVER"
echo "=================================================================="
echo -e "${NC}"

# ------------------------------------------------------------------------------
# 1. Detectar IP pública e IP privada automáticamente
# ------------------------------------------------------------------------------
info "Detectando dirección IP pública y privada del servidor..."

detect_public_ip() {
  local ip=""
  for url in "https://api.ipify.org" "https://ifconfig.me/ip" "https://icanhazip.com"; do
    ip="$(curl -4 -fsS --max-time 6 "$url" 2>/dev/null | tr -d '[:space:]' || true)"
    if [[ "$ip" =~ ^[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
      echo "$ip"
      return 0
    fi
  done
  return 1
}

EXTERNAL_IP="$(detect_public_ip || true)"
INTERNAL_IP="$(ip -4 route get 1.1.1.1 2>/dev/null | awk '{for(i=1;i<=NF;i++) if($i=="src"){print $(i+1); exit}}' || true)"
if [[ -z "${INTERNAL_IP}" ]]; then
  INTERNAL_IP="$(hostname -I 2>/dev/null | awk '{print $1}' || true)"
fi

if [[ -z "${EXTERNAL_IP}" ]]; then
  warn "No se pudo detectar la IP pública automáticamente."
  read -r -p "Ingresa la IP pública de este servidor: " EXTERNAL_IP </dev/tty
fi
if [[ -z "${INTERNAL_IP}" ]]; then
  INTERNAL_IP="${EXTERNAL_IP}"
fi

ok "IP pública detectada:  ${BOLD}${EXTERNAL_IP}${NC}"
ok "IP privada detectada:  ${BOLD}${INTERNAL_IP}${NC}"
echo ""

# ------------------------------------------------------------------------------
# 2. Solicitar dominio / subdominio y correo para SSL Let's Encrypt
# ------------------------------------------------------------------------------
DOMAIN=""
while [[ -z "${DOMAIN}" ]]; do
  read -r -p "Ingresa el dominio o subdominio (ej: remoto.tudominio.com): " DOMAIN </dev/tty
  DOMAIN="$(echo "${DOMAIN}" | tr '[:upper:]' '[:lower:]' | sed 's#^https\?://##; s#/.*##; s/[[:space:]]//g')"
  if [[ ! "${DOMAIN}" =~ ^[a-z0-9.-]+\.[a-z]{2,}$ ]]; then
    warn "Dominio inválido. Ejemplo válido: remoto.midominio.com"
    DOMAIN=""
  fi
done

read -r -p "Correo para avisos SSL Let's Encrypt [admin@${DOMAIN}]: " CERT_EMAIL </dev/tty
CERT_EMAIL="${CERT_EMAIL:-admin@${DOMAIN}}"

# Verificar si el dominio ya apunta a la IP pública
DNS_IP="$(getent ahostsv4 "${DOMAIN}" 2>/dev/null | awk '{print $1; exit}' || true)"
if [[ -n "${DNS_IP}" && "${DNS_IP}" != "${EXTERNAL_IP}" ]]; then
  warn "El dominio ${DOMAIN} resuelve actualmente a ${DNS_IP}, pero este servidor es ${EXTERNAL_IP}."
  warn "Asegúrate de apuntar el registro DNS A de ${DOMAIN} hacia ${EXTERNAL_IP} para emitir el certificado SSL."
  read -r -p "¿Deseas continuar de todas formas? [s/N]: " CONT </dev/tty
  [[ "${CONT,,}" == "s" || "${CONT,,}" == "si" || "${CONT,,}" == "y" ]] || exit 1
elif [[ -z "${DNS_IP}" ]]; then
  warn "No se pudo resolver DNS para ${DOMAIN}. Asegúrate de que el registro A apunte a ${EXTERNAL_IP}."
fi

echo ""
info "Iniciando instalación automatizada para ${BOLD}${DOMAIN}${NC}..."

# ------------------------------------------------------------------------------
# 3. Instalar dependencias base + Docker + Nginx + Certbot + UFW
# ------------------------------------------------------------------------------
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq curl ca-certificates gnupg openssl ufw nginx certbot python3-certbot-nginx python3

if ! command -v docker >/dev/null 2>&1; then
  info "Instalando Docker Engine..."
  curl -fsSL https://get.docker.com | sh
fi
systemctl enable --now docker
ok "Docker listo: $(docker --version)"

# ------------------------------------------------------------------------------
# 4. Generar secretos y credenciales automáticas
# ------------------------------------------------------------------------------
ADMIN_USERNAME="admin"
ADMIN_PASSWORD="$(openssl rand -base64 24 | tr -dc 'A-Za-z0-9' | head -c 16)"
COTURN_AUTH_SECRET="$(openssl rand -hex 32)"
COTURN_STATELESS_NONCE_SECRET="$(openssl rand -hex 32)"

INSTALL_DIR="/opt/torobyte-server"
DATA_DIR="/var/lib/crossdesk"
LOG_DIR="/var/log/crossdesk"
CERT_DIR="${DATA_DIR}/certs"

mkdir -p "${INSTALL_DIR}" "${DATA_DIR}" "${CERT_DIR}" "${LOG_DIR}/coturn" \
         "/var/www/certbot" "/var/lib/crossdesk-updater/control/requests"
chmod 0755 /var/lib/crossdesk-updater /var/lib/crossdesk-updater/control
chmod 0777 /var/lib/crossdesk-updater/control/requests

# ------------------------------------------------------------------------------
# 5. Configurar Firewall (UFW)
# ------------------------------------------------------------------------------
info "Configurando firewall UFW (SSH, HTTP/HTTPS, 9099, TURN 3478, Relay 50000-60000/udp)..."
ufw allow 22/tcp >/dev/null 2>&1 || true
ufw allow 80/tcp >/dev/null 2>&1 || true
ufw allow 443/tcp >/dev/null 2>&1 || true
ufw allow 9099/tcp >/dev/null 2>&1 || true
ufw allow 3478/tcp >/dev/null 2>&1 || true
ufw allow 3478/udp >/dev/null 2>&1 || true
ufw allow 50000:60000/udp >/dev/null 2>&1 || true
ufw --force enable >/dev/null 2>&1 || true
ok "Firewall UFW activo."

# ------------------------------------------------------------------------------
# 6. Emitir certificado TLS con Let's Encrypt (y hook de renovación automática)
# ------------------------------------------------------------------------------
info "Emitiendo certificado SSL/TLS para ${DOMAIN}..."
systemctl stop nginx >/dev/null 2>&1 || true

if certbot certonly --standalone --non-interactive --agree-tos \
     --email "${CERT_EMAIL}" -d "${DOMAIN}"; then
  cp "/etc/letsencrypt/live/${DOMAIN}/fullchain.pem" "${CERT_DIR}/api.crossdesk.cn_bundle.crt"
  cp "/etc/letsencrypt/live/${DOMAIN}/privkey.pem" "${CERT_DIR}/api.crossdesk.cn.key"
  chmod 644 "${CERT_DIR}/api.crossdesk.cn_bundle.crt"
  chmod 600 "${CERT_DIR}/api.crossdesk.cn.key"
  ok "Certificado SSL Let's Encrypt instalado correctamente."

  # Hook de renovación automática cada 60 días
  mkdir -p /etc/letsencrypt/renewal-hooks/deploy
  cat > /etc/letsencrypt/renewal-hooks/deploy/torobyte-remote.sh <<HOOK_EOF
#!/usr/bin/env bash
set -euo pipefail
cp "/etc/letsencrypt/live/${DOMAIN}/fullchain.pem" "${CERT_DIR}/api.crossdesk.cn_bundle.crt"
cp "/etc/letsencrypt/live/${DOMAIN}/privkey.pem" "${CERT_DIR}/api.crossdesk.cn.key"
chmod 644 "${CERT_DIR}/api.crossdesk.cn_bundle.crt"
chmod 600 "${CERT_DIR}/api.crossdesk.cn.key"
cd "${INSTALL_DIR}" && docker compose restart crossdesk-server coturn || true
systemctl reload nginx || true
HOOK_EOF
  chmod +x /etc/letsencrypt/renewal-hooks/deploy/torobyte-remote.sh
else
  warn "Let's Encrypt falló (verifica que el DNS A de ${DOMAIN} apunte a ${EXTERNAL_IP} y el puerto 80 esté accesible)."
  warn "Generando certificado autofirmado temporal para que el servidor arranque; luego ejecuta: certbot certonly --nginx -d ${DOMAIN}"
  openssl req -x509 -nodes -newkey rsa:2048 -days 365 \
    -subj "/CN=${DOMAIN}" \
    -keyout "${CERT_DIR}/api.crossdesk.cn.key" \
    -out "${CERT_DIR}/api.crossdesk.cn_bundle.crt" >/dev/null 2>&1
  chmod 644 "${CERT_DIR}/api.crossdesk.cn_bundle.crt"
  chmod 600 "${CERT_DIR}/api.crossdesk.cn.key"
fi

# ------------------------------------------------------------------------------
# 7. Descargar interfaz web (/, /portal, /call, /sr, /web) y configurar Nginx
# ------------------------------------------------------------------------------
info "Descargando interfaz web desde ghcr.io/torobyte/torobyte-remote-web:latest..."
WEB_ROOT="/var/www/torobyte-web"
WEB_IMAGE="ghcr.io/torobyte/torobyte-remote-web:latest"
docker pull "${WEB_IMAGE}"
TMP_WEB_DIR="$(mktemp -d)"
WEB_CID="$(docker create "${WEB_IMAGE}")"
docker cp "${WEB_CID}:/usr/share/nginx/html/." "${TMP_WEB_DIR}/"
docker rm -f "${WEB_CID}" >/dev/null
mkdir -p "${WEB_ROOT}"
rm -rf "${WEB_ROOT:?}"/*
cp -a "${TMP_WEB_DIR}/." "${WEB_ROOT}/"
rm -rf "${TMP_WEB_DIR}"
chown -R www-data:www-data "${WEB_ROOT}" 2>/dev/null || chmod -R a+rX "${WEB_ROOT}"
ok "Interfaz web instalada en ${WEB_ROOT}"

info "Configurando Nginx para ${DOMAIN}..."
rm -f /etc/nginx/sites-enabled/default

cat > "/etc/nginx/sites-available/torobyte-remote.conf" <<NGINX_EOF
server {
    listen 80;
    listen [::]:80;
    server_name ${DOMAIN};

    location /.well-known/acme-challenge/ {
        root /var/www/certbot;
    }

    location / {
        return 301 https://\$host\$request_uri;
    }
}

server {
    listen 443 ssl http2;
    listen [::]:443 ssl http2;
    server_name ${DOMAIN};

    ssl_certificate     ${CERT_DIR}/api.crossdesk.cn_bundle.crt;
    ssl_certificate_key ${CERT_DIR}/api.crossdesk.cn.key;
    ssl_protocols       TLSv1.2 TLSv1.3;
    ssl_ciphers         HIGH:!aNULL:!MD5;
    ssl_session_cache   shared:SSL:10m;
    ssl_session_timeout 1d;

    client_max_body_size 100m;

    add_header X-Content-Type-Options "nosniff" always;
    add_header X-Frame-Options "SAMEORIGIN" always;
    add_header Referrer-Policy "strict-origin-when-cross-origin" always;

    location = /version.json {
        proxy_pass https://127.0.0.1:9099/api/account/version.json;
        proxy_ssl_verify off;
        proxy_http_version 1.1;
        proxy_set_header Host \$host;
        proxy_connect_timeout 10s;
        proxy_read_timeout 15s;
        add_header Cache-Control "no-cache";
    }

    location /api/ {
        client_max_body_size 100m;
        proxy_pass https://127.0.0.1:9099/api/;
        proxy_ssl_verify off;
        proxy_http_version 1.1;
        proxy_set_header Host \$host;
        proxy_set_header X-Real-IP \$remote_addr;
        proxy_set_header X-Forwarded-For \$proxy_add_x_forwarded_for;
        proxy_set_header X-Forwarded-Proto https;
        proxy_set_header Upgrade \$http_upgrade;
        proxy_set_header Connection "upgrade";
        proxy_read_timeout 3600s;
        proxy_send_timeout 3600s;
    }

    location /admin {
        proxy_pass https://127.0.0.1:9099;
        proxy_ssl_verify off;
        proxy_http_version 1.1;
        proxy_set_header Host \$host;
        proxy_set_header X-Real-IP \$remote_addr;
        proxy_set_header X-Forwarded-For \$proxy_add_x_forwarded_for;
        proxy_set_header X-Forwarded-Proto https;
        proxy_set_header Upgrade \$http_upgrade;
        proxy_set_header Connection "upgrade";
        proxy_read_timeout 3600s;
        proxy_send_timeout 3600s;
    }

    location /assets/ {
        alias ${WEB_ROOT}/assets/;
        expires 7d;
        add_header Cache-Control "public, max-age=604800";
    }

    location = /portal {
        return 301 /portal/;
    }

    location /portal/ {
        alias ${WEB_ROOT}/portal/;
        index index.html;
        add_header Cache-Control "no-cache";
    }

    location = /call {
        return 301 /call/;
    }

    location /call/ {
        alias ${WEB_ROOT}/call/;
        index index.html;
        add_header Cache-Control "no-cache";
        add_header Permissions-Policy "camera=(self), microphone=(self), display-capture=(self)";
    }

    location ~ ^/(sr|soporte)/ {
        root ${WEB_ROOT};
        try_files /sr/index.html =404;
        add_header Cache-Control "no-cache";
    }

    location = /web {
        return 302 /portal/;
    }

    location = /web/ {
        if (\$cookie_torobyte_web_launch != "1") {
            return 302 /portal/;
        }
        alias ${WEB_ROOT}/client/;
        index index.html;
        add_header Cache-Control "no-store, no-cache, must-revalidate";
    }

    location = /web/index.html {
        if (\$cookie_torobyte_web_launch != "1") {
            return 302 /portal/;
        }
        alias ${WEB_ROOT}/client/index.html;
        add_header Cache-Control "no-store, no-cache, must-revalidate";
    }

    location /web/ {
        if (\$cookie_torobyte_tech_auth != "1") {
            return 302 /portal/;
        }
        alias ${WEB_ROOT}/client/;
        index index.html;
        add_header Cache-Control "no-cache";
    }

    location / {
        root ${WEB_ROOT}/site;
        index index.html;
        try_files \$uri \$uri/ =404;
        add_header Cache-Control "no-cache";
    }
}
NGINX_EOF

ln -sf /etc/nginx/sites-available/torobyte-remote.conf /etc/nginx/sites-enabled/torobyte-remote.conf
nginx -t >/dev/null
systemctl enable --now nginx
systemctl reload nginx
ok "Nginx configurado en https://${DOMAIN}"

# ------------------------------------------------------------------------------
# 8. Descargar compose.yaml, crear .env y levantar los contenedores
# ------------------------------------------------------------------------------
info "Descargando configuración de Docker Compose y levantando servicios..."
curl -fsSL "https://raw.githubusercontent.com/torobyte/torobyte-remote-server/main/compose.yaml" \
  -o "${INSTALL_DIR}/compose.yaml"

cat > "${INSTALL_DIR}/.env" <<ENV_EOF
# Torobyte Remote Server — generado automáticamente el $(date -u '+%Y-%m-%d %H:%M:%S UTC')
EXTERNAL_IP=${EXTERNAL_IP}
INTERNAL_IP=${INTERNAL_IP}
CROSSDESK_SERVER_PORT=9099
CROSSDESK_IMAGE=ghcr.io/torobyte/torobyte-remote-server:latest
CROSSDESK_DATA_DIR=${DATA_DIR}
CROSSDESK_LOG_DIR=${LOG_DIR}

COTURN_PORT=3478
MIN_PORT=50000
MAX_PORT=60000
COTURN_REALM=torobyte
COTURN_PUBLIC_HOST=${DOMAIN}
COTURN_AUTH_SECRET=${COTURN_AUTH_SECRET}
COTURN_STATELESS_NONCE_SECRET=${COTURN_STATELESS_NONCE_SECRET}
COTURN_CREDENTIAL_TTL_SECONDS=3600
COTURN_LOG_LEVEL=warning
COTURN_MEMORY_LIMIT=512m

ADMIN_USERNAME=${ADMIN_USERNAME}
ADMIN_PASSWORD=${ADMIN_PASSWORD}
CROSSDESK_ADMIN_SESSION_HOURS=8
ENV_EOF
chmod 600 "${INSTALL_DIR}/.env"

cd "${INSTALL_DIR}"
docker compose pull
docker compose up -d

info "Esperando que los contenedores estén saludables..."
sleep 5
docker compose ps

# ------------------------------------------------------------------------------
# 9. Guardar credenciales en archivo protegido y mostrar resumen final
# ------------------------------------------------------------------------------
CRED_FILE="${INSTALL_DIR}/CREDENCIALES.txt"
cat > "${CRED_FILE}" <<CRED_EOF
==================================================================
        TOROBYTE REMOTE SERVER — INSTALACIÓN COMPLETADA
==================================================================
Dominio:            https://${DOMAIN}
IP Pública:         ${EXTERNAL_IP}
IP Privada:         ${INTERNAL_IP}
Puerto Señalización: 9099 (TLS)
Puerto STUN/TURN:    3478 (UDP/TCP) + 50000-60000/udp

Panel de Administración: https://${DOMAIN}/admin
Portal de Equipos:       https://${DOMAIN}/portal

Usuario Admin:      ${ADMIN_USERNAME}
Contraseña Admin:   ${ADMIN_PASSWORD}

Carpeta instalación: ${INSTALL_DIR}
Archivo .env:        ${INSTALL_DIR}/.env
==================================================================
CRED_EOF
chmod 600 "${CRED_FILE}"

# Crear script de actualización 1-clic (backend + interfaz web)
cat > "${INSTALL_DIR}/actualizar.sh" <<'UPD_EOF'
#!/usr/bin/env bash
set -euo pipefail
INSTALL_DIR="/opt/torobyte-server"
WEB_ROOT="/var/www/torobyte-web"
WEB_IMAGE="ghcr.io/torobyte/torobyte-remote-web:latest"

echo "[1/3] Actualizando servidor backend (crossdesk-server)..."
cd "${INSTALL_DIR}"
docker compose pull crossdesk-server
docker compose up -d crossdesk-server

echo "[2/3] Actualizando interfaz web (/, /portal, /call, /sr, /web)..."
docker pull "${WEB_IMAGE}"
TMP_DIR="$(mktemp -d)"
CID="$(docker create "${WEB_IMAGE}")"
docker cp "${CID}:/usr/share/nginx/html/." "${TMP_DIR}/"
docker rm -f "${CID}" >/dev/null
mkdir -p "${WEB_ROOT}"
rm -rf "${WEB_ROOT:?}"/*
cp -a "${TMP_DIR}/." "${WEB_ROOT}/"
rm -rf "${TMP_DIR}"
chown -R www-data:www-data "${WEB_ROOT}" 2>/dev/null || chmod -R a+rX "${WEB_ROOT}"

echo "[3/3] Verificando estado..."
nginx -t && systemctl reload nginx
docker compose ps
echo "✅ Torobyte Remote Server y Portal Web actualizados correctamente."
UPD_EOF
chmod +x "${INSTALL_DIR}/actualizar.sh"

# 10. Instalar y activar el agente de mantenimiento en línea (torobyte-host-ops.service)
info "Activando agente de actualización en línea, SSL Let's Encrypt y gestión de dominio/puerto desde /admin..."
if curl -fsSL "https://raw.githubusercontent.com/torobyte/torobyte-remote-server/main/deploy/sync-web.sh" | bash; then
  ok "Agente en línea (torobyte-host-ops.service) activo y sincronizado."
else
  warn "No se pudo activar automáticamente el agente en línea; puedes activarlo luego con:"
  warn "  curl -fsSL https://raw.githubusercontent.com/torobyte/torobyte-remote-server/main/deploy/sync-web.sh | sudo bash"
fi

echo ""
echo -e "${GREEN}${BOLD}"
cat "${CRED_FILE}"
echo -e "${NC}"
echo -e "También se guardó una copia protegida (solo root) en: ${BOLD}${CRED_FILE}${NC}"
echo -e "Para actualizar TODO (servidor + portal web) en el futuro puedes usar el botón del header en /admin o ejecutar:"
echo -e "  ${CYAN}sudo ${INSTALL_DIR}/actualizar.sh${NC}"
echo ""
