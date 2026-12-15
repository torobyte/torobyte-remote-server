#!/usr/bin/env bash
set -euo pipefail

# Restaura un respaldo completo de Torobyte Remote Server (.tar.gz)
# Uso:
#   sudo bash restore-torobyte.sh /ruta/torobyte-backup-YYYYMMDD-HHMMSS.tar.gz [--restore-config]
#   sudo bash restore-torobyte.sh --ftp "ftp://host:21/torobyte-backups/archivo.tar.gz" --user "usuario:clave" [--ftps] [--restore-config]

INSTALL_DIR="${TOROBYTE_INSTALL_DIR:-/opt/torobyte-server}"
DB_DIR="${TOROBYTE_DB_DIR:-/var/lib/crossdesk/db}"
ARCHIVE_PATH=""
FTP_URL=""
FTP_USER=""
USE_FTPS="false"
RESTORE_CONFIG="false"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --ftp)
      FTP_URL="$2"; shift 2 ;;
    --user)
      FTP_USER="$2"; shift 2 ;;
    --ftps)
      USE_FTPS="true"; shift ;;
    --restore-config)
      RESTORE_CONFIG="true"; shift ;;
    --install-dir)
      INSTALL_DIR="$2"; DB_DIR="${INSTALL_DIR}/db"; shift 2 ;;
    -h|--help)
      echo "Uso:"
      echo "  sudo bash $0 /ruta/torobyte-backup-YYYYMMDD-HHMMSS.tar.gz [--restore-config]"
      echo "  sudo bash $0 --ftp ftp://host:21/carpeta/archivo.tar.gz --user usuario:clave [--ftps] [--restore-config]"
      exit 0 ;;
    *)
      ARCHIVE_PATH="$1"; shift ;;
  esac
done

if [[ "${EUID}" -ne 0 ]]; then
  echo "Error: ejecuta este script con sudo." >&2
  exit 1
fi

TMP_DIR="$(mktemp -d /tmp/torobyte-restore-XXXXXX)"
trap 'rm -rf "${TMP_DIR}"' EXIT

if [[ -n "${FTP_URL}" ]]; then
  echo "Descargando respaldo desde FTP..."
  ARCHIVE_PATH="${TMP_DIR}/downloaded-backup.tar.gz"
  CURL_CFG="${TMP_DIR}/curl.cfg"
  {
    printf 'url = "%s"\n' "${FTP_URL}"
    if [[ -n "${FTP_USER}" ]]; then
      printf 'user = "%s"\n' "${FTP_USER}"
    fi
  } > "${CURL_CFG}"
  chmod 600 "${CURL_CFG}"
  CURL_ARGS=(--silent --show-error --fail -K "${CURL_CFG}" -o "${ARCHIVE_PATH}")
  if [[ "${USE_FTPS}" == "true" ]]; then
    CURL_ARGS+=(--ssl-reqd)
  fi
  curl "${CURL_ARGS[@]}"
  rm -f "${CURL_CFG}"
fi

if [[ -z "${ARCHIVE_PATH}" || ! -f "${ARCHIVE_PATH}" ]]; then
  echo "Error: debes indicar un archivo .tar.gz válido." >&2
  exit 1
fi

echo "Extrayendo y verificando respaldo: ${ARCHIVE_PATH}"
EXTRACT_DIR="${TMP_DIR}/extracted"
mkdir -p "${EXTRACT_DIR}"
tar -xzf "${ARCHIVE_PATH}" -C "${EXTRACT_DIR}"

if [[ ! -f "${EXTRACT_DIR}/manifest.json" || ! -d "${EXTRACT_DIR}/db" ]]; then
  echo "Error: el archivo no parece ser un respaldo válido de Torobyte Remote." >&2
  exit 1
fi

echo "Manifiesto encontrado:"
cat "${EXTRACT_DIR}/manifest.json"

if [[ -f "${INSTALL_DIR}/docker-compose.yml" || -f "${INSTALL_DIR}/compose.yaml" ]]; then
  echo "Deteniendo contenedores en ${INSTALL_DIR}..."
  (cd "${INSTALL_DIR}" && docker compose down) || true
fi

mkdir -p "${INSTALL_DIR}" "${DB_DIR}"

if [[ -f "${DB_DIR}/crossdesk-server.db" || -f "${DB_DIR}/torobyte_accounts.db" ]]; then
  SAFETY="${INSTALL_DIR}/db-pre-restore-$(date +%Y%m%d-%H%M%S)"
  echo "Guardando copia de seguridad previa en ${SAFETY}..."
  cp -a "${DB_DIR}" "${SAFETY}"
fi

# Limpiar archivos WAL/SHM antiguos para evitar inconsistencias al restaurar SQLite
rm -f "${DB_DIR}"/*.db-wal "${DB_DIR}"/*.db-shm

echo "Restaurando bases de datos y llaves de cifrado en ${DB_DIR}..."
for f in crossdesk-server.db torobyte_accounts.db torobyte_vault.key admin_password.json; do
  if [[ -f "${EXTRACT_DIR}/db/${f}" ]]; then
    cp -f "${EXTRACT_DIR}/db/${f}" "${DB_DIR}/${f}"
    echo "  - Restaurado: db/${f}"
  fi
done

if [[ -f "${DB_DIR}/torobyte_vault.key" ]]; then
  chmod 600 "${DB_DIR}/torobyte_vault.key"
fi
if [[ -f "${DB_DIR}/admin_password.json" ]]; then
  chmod 600 "${DB_DIR}/admin_password.json"
fi

if [[ -d "${EXTRACT_DIR}/config" ]]; then
  for cfg in .env docker-compose.yml compose.yaml; do
    if [[ -f "${EXTRACT_DIR}/config/${cfg}" ]]; then
      if [[ "${RESTORE_CONFIG}" == "true" || ! -f "${INSTALL_DIR}/${cfg}" ]]; then
        cp -f "${EXTRACT_DIR}/config/${cfg}" "${INSTALL_DIR}/${cfg}"
        echo "  - Restaurado: ${cfg}"
      else
        echo "  - Conservado ${cfg} existente (usa --restore-config para sobrescribir)"
      fi
    fi
  done
fi

if [[ -f "${INSTALL_DIR}/docker-compose.yml" || -f "${INSTALL_DIR}/compose.yaml" ]]; then
  echo "Iniciando servicios en ${INSTALL_DIR}..."
  (cd "${INSTALL_DIR}" && docker compose up -d)
fi

echo "Restauración completada correctamente."
