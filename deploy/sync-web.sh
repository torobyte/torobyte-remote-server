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
mkdir -p "${INSTALL_DIR}" /var/www/certbot /var/lib/crossdesk-updater/control/requests
chmod 0755 /var/lib/crossdesk-updater /var/lib/crossdesk-updater/control
chmod 0777 /var/lib/crossdesk-updater/control/requests
# Asegurar que docker-compose monte el directorio de control del agente en línea
for CF in "${INSTALL_DIR}/compose.yaml" "${INSTALL_DIR}/docker-compose.yml"; do
  if [[ -f "${CF}" ]] && ! grep -q "/run/crossdesk-update" "${CF}"; then
    python3 - "${CF}" <<'PYEOF' || true
import sys
p = sys.argv[1]
txt = open(p, "r", encoding="utf-8").read()
if "/run/crossdesk-update" not in txt and "volumes:" in txt:
    txt = txt.replace(
        "volumes:\n",
        "volumes:\n      - /var/lib/crossdesk-updater/control:/run/crossdesk-update:ro\n      - /var/lib/crossdesk-updater/control/requests:/run/crossdesk-update/requests:rw\n",
        1,
    )
    open(p, "w", encoding="utf-8").write(txt)
PYEOF
    (cd "${INSTALL_DIR}" && docker compose up -d crossdesk-server) || true
  fi
done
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

# 4. Instalar agente systemd seguro para actualización en línea y Let's Encrypt desde /admin
cat > /usr/local/bin/torobyte-host-ops.sh <<'OPS_EOF'
#!/usr/bin/env bash
set -uo pipefail
CTRL_DIR="/var/lib/crossdesk-updater/control"
REQ_FILE="${CTRL_DIR}/requests/ops-request.json"
STATUS_FILE="${CTRL_DIR}/ops-status.json"
HB_FILE="${CTRL_DIR}/ops-heartbeat"
CERT_DIR="/var/lib/crossdesk/certs"
INSTALL_DIR="/opt/torobyte-server"

mkdir -p "${CTRL_DIR}/requests" /var/www/certbot "${CERT_DIR}"

write_status() {
  local phase="$1" action="$2" msg="$3" log_file="${4:-}"
  python3 - "$STATUS_FILE" "$phase" "$action" "$msg" "$log_file" <<'PY'
import json, sys, time
out, phase, action, msg, log_path = sys.argv[1:6]
log_txt = ""
if log_path:
    try:
        with open(log_path, "r", encoding="utf-8", errors="replace") as f:
            log_txt = f.read()[-12000:]
    except Exception:
        pass
data = {"phase": phase, "action": action, "message": msg, "updated_at": int(time.time()), "log": log_txt}
tmp = out + ".tmp"
with open(tmp, "w", encoding="utf-8") as f:
    json.dump(data, f, ensure_ascii=False)
import os
os.replace(tmp, out)
PY
}

write_status "idle" "" "Agente listo para actualizar servidor o renovar SSL." ""

while true; do
  touch "${HB_FILE}"
  if [[ -f "${REQ_FILE}" ]]; then
    RAW_JSON="$(cat "${REQ_FILE}" 2>/dev/null || true)"
    rm -f "${REQ_FILE}"
    ACTION="$(python3 -c 'import json,sys; print(json.loads(sys.argv[1]).get("action",""))' "${RAW_JSON}" 2>/dev/null || true)"
    LOG_TMP="$(mktemp)"

    if [[ "${ACTION}" == "update_server" ]]; then
      write_status "running" "update_server" "Actualizando servidor backend y portal web..." "${LOG_TMP}"
      if "${INSTALL_DIR}/actualizar.sh" >"${LOG_TMP}" 2>&1; then
        write_status "success" "update_server" "✓ Servidor y portal web actualizados correctamente." "${LOG_TMP}"
      else
        write_status "failed" "update_server" "Error al actualizar el servidor. Revisa el registro." "${LOG_TMP}"
      fi
    elif [[ "${ACTION}" == "renew_ssl" ]]; then
      DOMAIN="$(python3 -c 'import json,sys; print(json.loads(sys.argv[1]).get("domain",""))' "${RAW_JSON}" 2>/dev/null || true)"
      EMAIL="$(python3 -c 'import json,sys; print(json.loads(sys.argv[1]).get("email",""))' "${RAW_JSON}" 2>/dev/null || true)"
      if [[ ! "${DOMAIN}" =~ ^[a-z0-9.-]+\.[a-z]{2,}$ ]]; then
        write_status "failed" "renew_ssl" "Dominio inválido para Let's Encrypt." ""
      else
        EMAIL="${EMAIL:-admin@${DOMAIN}}"
        write_status "running" "renew_ssl" "Emitiendo / renovando certificado Let's Encrypt para ${DOMAIN}..." "${LOG_TMP}"
        {
          echo "=== Emisión Let's Encrypt para ${DOMAIN} (${EMAIL}) ==="
          mkdir -p /var/www/certbot
          if certbot certonly --webroot -w /var/www/certbot --non-interactive --agree-tos --force-renewal --email "${EMAIL}" -d "${DOMAIN}"; then
            echo "Certificado emitido con webroot."
          else
            echo "Webroot falló, intentando modo standalone temporal..."
            systemctl stop nginx || true
            certbot certonly --standalone --non-interactive --agree-tos --force-renewal --email "${EMAIL}" -d "${DOMAIN}"
            RC=$?
            systemctl start nginx || true
            exit $RC
          fi
          cp "/etc/letsencrypt/live/${DOMAIN}/fullchain.pem" "${CERT_DIR}/api.crossdesk.cn_bundle.crt"
          cp "/etc/letsencrypt/live/${DOMAIN}/privkey.pem" "${CERT_DIR}/api.crossdesk.cn.key"
          chmod 644 "${CERT_DIR}/api.crossdesk.cn_bundle.crt"
          chmod 600 "${CERT_DIR}/api.crossdesk.cn.key"
          mkdir -p /etc/letsencrypt/renewal-hooks/deploy
          cat > /etc/letsencrypt/renewal-hooks/deploy/torobyte-remote.sh <<HOOK
#!/usr/bin/env bash
set -euo pipefail
cp "/etc/letsencrypt/live/${DOMAIN}/fullchain.pem" "${CERT_DIR}/api.crossdesk.cn_bundle.crt"
cp "/etc/letsencrypt/live/${DOMAIN}/privkey.pem" "${CERT_DIR}/api.crossdesk.cn.key"
chmod 644 "${CERT_DIR}/api.crossdesk.cn_bundle.crt"
chmod 600 "${CERT_DIR}/api.crossdesk.cn.key"
cd "${INSTALL_DIR}" && docker compose restart crossdesk-server coturn || true
systemctl reload nginx || true
HOOK
          chmod +x /etc/letsencrypt/renewal-hooks/deploy/torobyte-remote.sh
          nginx -t && systemctl reload nginx
          cd "${INSTALL_DIR}" && docker compose restart crossdesk-server coturn
          echo "✓ Certificado SSL instalado y servicios recargados."
        } >"${LOG_TMP}" 2>&1
        if [[ $? -eq 0 ]]; then
          write_status "success" "renew_ssl" "✓ Certificado Let's Encrypt instalado y activo para ${DOMAIN}." "${LOG_TMP}"
        else
          write_status "failed" "renew_ssl" "No se pudo emitir el certificado Let's Encrypt para ${DOMAIN}. Revisa el registro." "${LOG_TMP}"
        fi
      fi
    elif [[ "${ACTION}" == "update_network" ]]; then
      DOMAIN="$(python3 -c 'import json,sys; print(json.loads(sys.argv[1]).get("domain",""))' "${RAW_JSON}" 2>/dev/null || true)"
      PORT="$(python3 -c 'import json,sys; print(int(json.loads(sys.argv[1]).get("port",9099)))' "${RAW_JSON}" 2>/dev/null || echo 9099)"
      RENEW_SSL="$(python3 -c 'import json,sys; print("1" if json.loads(sys.argv[1]).get("renew_ssl") else "0")' "${RAW_JSON}" 2>/dev/null || echo 0)"
      EMAIL="$(python3 -c 'import json,sys; print(json.loads(sys.argv[1]).get("email",""))' "${RAW_JSON}" 2>/dev/null || true)"
      if [[ ! "${DOMAIN}" =~ ^[a-z0-9.-]+\.[a-z]{2,}$ ]] || (( PORT < 1024 || PORT > 65535 )); then
        write_status "failed" "update_network" "Dominio o puerto inválido." ""
      else
        write_status "running" "update_network" "Configurando ${DOMAIN}:${PORT} y abriendo puerto en firewall UFW..." "${LOG_TMP}"
        {
          echo "=== Configurando dominio=${DOMAIN} puerto=${PORT} ==="
          ENV_FILE="${INSTALL_DIR}/.env"
          if [[ -f "${ENV_FILE}" ]]; then
            if grep -q '^COTURN_PUBLIC_HOST=' "${ENV_FILE}"; then
              sed -i "s|^COTURN_PUBLIC_HOST=.*|COTURN_PUBLIC_HOST=${DOMAIN}|" "${ENV_FILE}"
            else
              echo "COTURN_PUBLIC_HOST=${DOMAIN}" >> "${ENV_FILE}"
            fi
            if grep -q '^CROSSDESK_SERVER_PORT=' "${ENV_FILE}"; then
              sed -i "s|^CROSSDESK_SERVER_PORT=.*|CROSSDESK_SERVER_PORT=${PORT}|" "${ENV_FILE}"
            else
              echo "CROSSDESK_SERVER_PORT=${PORT}" >> "${ENV_FILE}"
            fi
          fi
          echo "Abriendo puertos en UFW (${PORT}/tcp, 80, 443, 3478, 50000-60000/udp)..."
          if command -v ufw >/dev/null 2>&1; then
            ufw allow 80/tcp || true
            ufw allow 443/tcp || true
            ufw allow "${PORT}/tcp" || true
            ufw allow 3478/tcp || true
            ufw allow 3478/udp || true
            ufw allow 50000:60000/udp || true
          fi
          NGINX_CONF="/etc/nginx/sites-available/torobyte-remote.conf"
          if [[ -f "${NGINX_CONF}" ]]; then
            sed -i -E "s|server_name [^;]+;|server_name ${DOMAIN};|g" "${NGINX_CONF}"
            sed -i -E "s|https://127\.0\.0\.1:[0-9]+|https://127.0.0.1:${PORT}|g" "${NGINX_CONF}"
            nginx -t && systemctl reload nginx
          fi
          if [[ "${RENEW_SSL}" == "1" ]]; then
            EMAIL="${EMAIL:-admin@${DOMAIN}}"
            echo "Emitiendo certificado Let's Encrypt para ${DOMAIN}..."
            mkdir -p /var/www/certbot
            if ! certbot certonly --webroot -w /var/www/certbot --non-interactive --agree-tos --email "${EMAIL}" -d "${DOMAIN}"; then
              systemctl stop nginx || true
              certbot certonly --standalone --non-interactive --agree-tos --email "${EMAIL}" -d "${DOMAIN}" || true
              systemctl start nginx || true
            fi
            if [[ -f "/etc/letsencrypt/live/${DOMAIN}/fullchain.pem" ]]; then
              cp "/etc/letsencrypt/live/${DOMAIN}/fullchain.pem" "${CERT_DIR}/api.crossdesk.cn_bundle.crt"
              cp "/etc/letsencrypt/live/${DOMAIN}/privkey.pem" "${CERT_DIR}/api.crossdesk.cn.key"
              chmod 644 "${CERT_DIR}/api.crossdesk.cn_bundle.crt"
              chmod 600 "${CERT_DIR}/api.crossdesk.cn.key"
              nginx -t && systemctl reload nginx
            fi
          fi
          cd "${INSTALL_DIR}" && docker compose up -d --force-recreate crossdesk-server coturn
          echo "✓ Dominio ${DOMAIN}, puerto ${PORT}/tcp (UFW abierto) y contenedores actualizados."
        } >"${LOG_TMP}" 2>&1
        if [[ $? -eq 0 ]]; then
          write_status "success" "update_network" "✓ Dominio ${DOMAIN} y puerto ${PORT}/tcp activos y abiertos en UFW." "${LOG_TMP}"
        else
          write_status "failed" "update_network" "Error al aplicar dominio/puerto. Revisa el registro." "${LOG_TMP}"
        fi
      fi
    fi
    rm -f "${LOG_TMP}"
  fi
  sleep 2
done
OPS_EOF
chmod +x /usr/local/bin/torobyte-host-ops.sh

cat > /etc/systemd/system/torobyte-host-ops.service <<'SVC_EOF'
[Unit]
Description=Torobyte Remote Host Operations Agent (Online Updates & Let's Encrypt SSL)
After=network.target docker.service nginx.service

[Service]
Type=simple
ExecStart=/usr/local/bin/torobyte-host-ops.sh
Restart=always
RestartSec=3

[Install]
WantedBy=multi-user.target
SVC_EOF

systemctl daemon-reload
systemctl enable --now torobyte-host-ops.service
ok "Agente de actualización en línea y Let's Encrypt (torobyte-host-ops) activo."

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
