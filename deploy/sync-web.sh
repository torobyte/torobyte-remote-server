#!/usr/bin/env bash
# ==============================================================================
# Sincroniza el frontend web de Torobyte Remoto (/, /portal, /call, /sr, /web)
# desde ghcr.io/torobyte/torobyte-remote-web:latest y configura Nginx + actualizador.
# Uso en un VPS instalado con install-torobyte-server.sh:
#   curl -fsSL https://raw.githubusercontent.com/torobyte/torobyte-remote-server/main/deploy/sync-web.sh | sudo bash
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
  err "Ejecuta este script como root o usando: sudo bash"
fi

INSTALL_DIR="/opt/torobyte-server"
WEB_ROOT="/var/www/torobyte-web"
WEB_IMAGE="ghcr.io/torobyte/torobyte-remote-web:latest"
CERT_DIR="/var/lib/crossdesk/certs"
NGINX_CONF="/etc/nginx/sites-available/torobyte-remote.conf"

# Detectar dominio desde .env o desde la config actual de Nginx
DOMAIN=""
if [[ -f "${INSTALL_DIR}/.env" ]]; then
  DOMAIN="$(grep -E '^COTURN_PUBLIC_HOST=' "${INSTALL_DIR}/.env" | head -n1 | cut -d= -f2- | tr -d '[:space:]' || true)"
fi
if [[ -z "${DOMAIN}" && -f "${NGINX_CONF}" ]]; then
  DOMAIN="$(grep -E 'server_name ' "${NGINX_CONF}" | head -n1 | awk '{print $2}' | tr -d ';' || true)"
fi
if [[ -z "${DOMAIN}" ]]; then
  read -r -p "Ingresa el dominio de este servidor (ej: remoto.tudominio.com): " DOMAIN </dev/tty
  DOMAIN="$(echo "${DOMAIN}" | tr '[:upper:]' '[:lower:]' | sed 's#^https\?://##; s#/.*##; s/[[:space:]]//g')"
fi

info "Dominio detectado: ${BOLD}${DOMAIN}${NC}"

# 1. Descargar imagen web y extraer archivos estáticos en /var/www/torobyte-web
info "Descargando interfaz web (${WEB_IMAGE})..."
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
ok "Archivos web sincronizados en ${WEB_ROOT}"

# 2. Actualizar configuración de Nginx (sirve /, /portal, /call, /sr, /web, /version.json, /api y /admin)
info "Actualizando configuración de Nginx en ${NGINX_CONF}..."
cat > "${NGINX_CONF}" <<NGINX_EOF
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

    # Manifiesto de versiones en vivo para auto-actualizador (Desktop, Android, iOS)
    location = /version.json {
        proxy_pass https://127.0.0.1:9099/api/account/version.json;
        proxy_ssl_verify off;
        proxy_http_version 1.1;
        proxy_set_header Host \$host;
        proxy_connect_timeout 10s;
        proxy_read_timeout 15s;
        add_header Cache-Control "no-cache";
    }

    # API completa (cuentas, portal técnico, llamadas HD, admin, migración)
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

    # Panel de Administración (/admin y subrutas)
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

    # Recursos estáticos (logos, iconos)
    location /assets/ {
        alias ${WEB_ROOT}/assets/;
        expires 7d;
        add_header Cache-Control "public, max-age=604800";
    }

    # Portal Técnico (/portal/)
    location = /portal {
        return 301 /portal/;
    }

    location /portal/ {
        alias ${WEB_ROOT}/portal/;
        index index.html;
        add_header Cache-Control "no-cache";
    }

    # Sala de Videollamada HD WebRTC (/call/)
    location = /call {
        return 301 /call/;
    }

    location /call/ {
        alias ${WEB_ROOT}/call/;
        index index.html;
        add_header Cache-Control "no-cache";
        add_header Permissions-Policy "camera=(self), microphone=(self), display-capture=(self)";
    }

    # Enlaces públicos de Soporte Rápido (/sr/<slug> o /soporte/<slug>)
    location ~ ^/(sr|soporte)/ {
        root ${WEB_ROOT};
        try_files /sr/index.html =404;
        add_header Cache-Control "no-cache";
    }

    # Cliente Web privado (solo accesible al abrir popup desde /portal)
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

    # Página principal de descargas (/)
    location / {
        root ${WEB_ROOT}/site;
        index index.html;
        try_files \$uri \$uri/ =404;
        add_header Cache-Control "no-cache";
    }
}
NGINX_EOF

ln -sf "${NGINX_CONF}" /etc/nginx/sites-enabled/torobyte-remote.conf
nginx -t
systemctl reload nginx
ok "Nginx recargado correctamente."

# 3. Crear comando de actualización 1-clic en /opt/torobyte-server/actualizar.sh
mkdir -p "${INSTALL_DIR}"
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

echo ""
ok "¡Todo listo! Ya están activos:"
echo -e "  • Sitio principal:  ${BOLD}https://${DOMAIN}/${NC}"
echo -e "  • Portal Técnico:   ${BOLD}https://${DOMAIN}/portal/${NC}"
echo -e "  • Panel Admin:      ${BOLD}https://${DOMAIN}/admin${NC}"
echo -e "  • Videollamadas HD: ${BOLD}https://${DOMAIN}/call/${NC}"
echo -e "  • Auto-actualizador:${BOLD}https://${DOMAIN}/version.json${NC}"
echo ""
echo -e "Para actualizar TODO (backend + web) en el futuro ejecuta simplemente:"
echo -e "  ${CYAN}sudo /opt/torobyte-server/actualizar.sh${NC}"
