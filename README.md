<div align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/branding/torobyte-banner-dark.png" />
    <source media="(prefers-color-scheme: light)" srcset="docs/branding/torobyte-banner-light.png" />
    <img src="docs/branding/torobyte-banner-light.png" width="460" alt="Torobyte — Servicios Informáticos" />
  </picture>

  <h1>Torobyte Remote Server</h1>
  <p><strong>Servidor propio de señalización WSS, Portal de Técnicos, Panel de Administración, Marca Blanca y relay TURN (Coturn) para <a href="https://github.com/torobyte/torobyte-remote">Torobyte Remote</a>.</strong></p>

  <p>
    <a href="#características-principales">Características</a> ·
    <a href="#instalación-automática-en-1-comando">Instalación</a> ·
    <a href="#actualización-del-servidor">Actualización</a> ·
    <a href="#respaldos-y-restauración-migración-de-servidor">Respaldos y Migración</a> ·
    <a href="#puertos-y-firewall">Puertos</a> ·
    <a href="#comandos-útiles-y-solución-de-problemas">Comandos útiles</a> ·
    <a href="https://github.com/torobyte/torobyte-remote">Cliente Torobyte Remote</a>
  </p>

  <p>
    <img src="https://img.shields.io/badge/Docker-Compose-2496ED?style=flat-square&logo=docker&logoColor=white" alt="Docker Compose" />
    <img src="https://img.shields.io/badge/arquitecturas-amd64%20%7C%20arm64-0078D4?style=flat-square" alt="Arquitecturas amd64 y arm64" />
    <img src="https://img.shields.io/badge/SO-Ubuntu%20%7C%20Debian-E95420?style=flat-square&logo=ubuntu&logoColor=white" alt="Ubuntu y Debian" />
    <a href="LICENSE"><img src="https://img.shields.io/badge/licencia-LGPL--3.0-blue?style=flat-square" alt="Licencia LGPL-3.0" /></a>
  </p>
</div>

---

<a id="características-principales"></a>

## Descripción general y características

**Torobyte Remote Server** provee la infraestructura completa y autohospedada para **[Torobyte Remote](https://github.com/torobyte/torobyte-remote)**, basado en [CrossDesk Server](https://github.com/kunkundi/crossdesk-server).

### ¿Qué incluye?
- **Señalización WebSocket segura (`WSS / TLS`):** asignación de IDs de 9 dígitos, estado en línea en tiempo real, chat persistente, llamadas de voz/video y negociación P2P.
- **Relay STUN/TURN (Coturn):** integrado en Docker Compose con credenciales temporales firmadas para conectar equipos incluso detrás de NAT estrictos o firewalls corporativos.
- **Portal de Técnicos (`/portal`):** libreta de equipos en vista lista/cuadrícula con arrastrar y soltar (*Drag & Drop*), carpetas por empresa, carpetas compartidas entre técnicos, favoritos sincronizados, bóveda de contraseñas cifrada (`AES-256-GCM`), **Centro de Diagnóstico y Mantención remota** (Windows, macOS y Linux), inspector de programas congelados, reportes de sesiones y sincronización en la nube de toda la configuración de la app.
- **Panel de Administración (`/admin`):** gestión de técnicos, dispositivos, **Marca Blanca** (logos, mascota animada/video con alfa, colores, pantallas de login personalizables), autenticación **2FA (TOTP)**, protección **Cloudflare Turnstile**, respaldos manuales/FTP y actualización en línea del servidor.
- **Soporte Rápido / QuickSupport (`/sr`):** enlaces personalizados por técnico con detección automática de sistema operativo y vinculación rápida de 6 caracteres.
- **Landing de descargas (`/`):** página principal conectada automáticamente a los últimos lanzamientos de GitHub Releases.

---

## Requisitos previos

- **Servidor VPS** con **Ubuntu 22.04 / 24.04** o **Debian 11 / 12** (arquitectura `amd64` o `arm64`).
- **Mínimo recomendado:** 1 vCPU, 1–2 GB RAM, 20 GB SSD.
- **Dominio o subdominio** con un registro **DNS tipo `A`** apuntando a la IP pública del VPS (por ejemplo: `remoto.tudominio.com → 203.0.113.10`).
- Acceso `root` o usuario con permisos `sudo`.

---

<a id="instalación-automática-en-1-comando"></a>

## Instalación automática en 1 comando (Recomendado)

Para desplegar un servidor nuevo desde cero, asegúrate de que el DNS de tu dominio ya resuelva a la IP pública del VPS y ejecuta:

```bash
curl -fsSL https://raw.githubusercontent.com/torobyte/torobyte-remote-server/main/deploy/install-torobyte-server.sh | sudo bash
```

### ¿Qué hace automáticamente el instalador?
1. Detecta la IP pública (`EXTERNAL_IP`) y privada (`INTERNAL_IP`) del servidor.
2. Solicita tu dominio o subdominio y valida la resolución DNS.
3. Instala **Docker Engine**, **Docker Compose**, **Nginx**, **Certbot** y configura el firewall **UFW**.
4. Emite el certificado **SSL de Let's Encrypt** y crea un *hook* automático en `/etc/letsencrypt/renewal-hooks/deploy/torobyte-remote.sh` para renovar y recargar certificados sin intervención.
5. Configura **Nginx** como proxy inverso HTTPS (`443 → 9099` con soporte WebSocket) y sirve los archivos web desde `/var/www/torobyte-web`.
6. Genera secretos aleatorios seguros para Coturn y una contraseña segura para `admin`, guardando el resumen en `/opt/torobyte-server/CREDENCIALES.txt` (permisos `600`).
7. Crea el script de actualización rápida `/opt/torobyte-server/actualizar.sh` y activa el servicio **`torobyte-host-ops.service`** para permitir actualizaciones y gestión de SSL directamente desde `/admin`.

### URLs disponibles al finalizar
| Ruta | Descripción |
| --- | --- |
| `https://tu-dominio/` | Página principal y descargas automáticas por SO |
| `https://tu-dominio/portal` | Portal de Técnicos (equipos, diagnóstico, mantención, reportes y ajustes) |
| `https://tu-dominio/admin` | Panel de Administración (técnicos, marca blanca, 2FA, respaldos, estado) |
| `https://tu-dominio/sr` | Portal de descarga de Soporte Rápido (QuickSupport) |

---

<a id="actualización-del-servidor"></a>

## Actualización del servidor

El servidor se compone de **dos piezas** publicadas en GitHub Container Registry (`GHCR`):
1. **Backend (`ghcr.io/torobyte/torobyte-remote-server:latest`)**: servicio `crossdesk-server` (señalización, API, cuentas, diagnóstico, llamadas).
2. **Interfaz Web (`ghcr.io/torobyte/torobyte-remote-web:latest`)**: archivos estáticos servidos por Nginx (`/`, `/portal`, `/admin`, `/sr`, `/call`).

> **Importante:** Las actualizaciones **no borran** tus bases de datos, usuarios, equipos, marca blanca ni certificados SSL.

### Opción 1 — Actualización en 1 clic desde `/admin` (Más rápida)
1. Ingresa a `https://tu-dominio/admin`.
2. Cuando exista una nueva versión, haz clic en el botón **Actualizar servidor** en la barra superior.
3. El servicio `torobyte-host-ops.service` descargará automáticamente las nuevas imágenes de backend y web y recargará Nginx.

> Si el botón indica que el agente de actualización no está activo en el host, actívalo una sola vez ejecutando por SSH:
> ```bash
> curl -fsSL https://raw.githubusercontent.com/torobyte/torobyte-remote-server/main/deploy/sync-web.sh | sudo bash
> ```

---

### Opción 2 — Actualización completa por SSH con el script oficial (Recomendado)
Si instalaste el servidor con el instalador automático, ejecuta este único comando:

```bash
sudo /opt/torobyte-server/actualizar.sh
```

Esto realiza automáticamente los 3 pasos:
1. Descarga y reinicia el contenedor `crossdesk-server` (`docker compose pull` + `up -d`).
2. Descarga la última imagen `torobyte-remote-web`, actualiza `/var/www/torobyte-web` y ajusta permisos.
3. Verifica la configuración de Nginx (`nginx -t`), recarga Nginx y muestra `docker compose ps`.

---

### Opción 3 — Actualización manual paso a paso (SSH)

#### A) Actualizar solo el Backend (`crossdesk-server`)
```bash
cd /opt/torobyte-server
sudo docker compose pull crossdesk-server
sudo docker compose up -d --no-build crossdesk-server
sudo docker compose ps
```

#### B) Actualizar solo la Interfaz Web (`/`, `/portal`, `/admin`, `/sr`)
```bash
curl -fsSL https://raw.githubusercontent.com/torobyte/torobyte-remote-server/main/deploy/sync-web.sh | sudo bash
```

#### C) Actualizar TODO manualmente (si clonaste el repositorio con `git`)
> Usa siempre `--no-build` para descargar la imagen precompilada de GHCR en segundos y evitar compilar C++ dentro del VPS.

```bash
cd /opt/torobyte-server
git pull origin main
sudo docker compose pull
sudo docker compose up -d --no-build
curl -fsSL https://raw.githubusercontent.com/torobyte/torobyte-remote-server/main/deploy/sync-web.sh | sudo bash
sudo docker compose ps
```

#### D) Limpiar imágenes Docker antiguas (opcional para liberar disco)
```bash
sudo docker image prune -f
```

---

<a id="respaldos-y-restauración-migración-de-servidor"></a>

## Respaldos y restauración (Migración de servidor)

### ¿Qué contiene un respaldo `.tar.gz`?
- `db/crossdesk-server.db` — IDs de equipos, estado, registros de conexión y comandos remotos.
- `db/torobyte_accounts.db` — Técnicos, 2FA, carpetas, empresas compartidas, favoritos, historial de sesiones, configuración en la nube y marca blanca.
- `db/torobyte_vault.key` — Clave maestra local (`AES-256-GCM`) para descifrar las contraseñas guardadas de equipos.
- `db/admin_password.json` — Credenciales del administrador.
- `manifest.json` — Metadatos y fecha del respaldo.

### 1. Generar respaldo
- **Desde `/admin` → Respaldos:** puedes descargar el archivo `.tar.gz` directamente a tu PC o configurar respaldos automáticos hacia un servidor **FTP / FTPS**.

### 2. Restaurar respaldo en un servidor nuevo o existente

#### Desde la interfaz web (`/admin`)
1. Instala el servidor nuevo con el instalador en 1 comando.
2. Ingresa a `https://tu-dominio/admin` → **Respaldos** → **Restaurar respaldo** y sube el archivo `.tar.gz`.

#### Desde la terminal SSH (Recomendado para migraciones grandes)
El repositorio incluye el script [`deploy/restore-torobyte.sh`](deploy/restore-torobyte.sh), que detiene los contenedores, hace una copia preventiva automática (`db-pre-restore-YYYYMMDD-HHMMSS`), limpia archivos `-wal`/`-shm` de SQLite, restaura las bases de datos y permisos `600`, y vuelve a levantar el stack:

**Restaurar desde archivo local `.tar.gz`:**
```bash
sudo bash /opt/torobyte-server/deploy/restore-torobyte.sh /ruta/torobyte-backup-YYYYMMDD-HHMMSS.tar.gz
```

*(Si no tienes el script descargado en el servidor nuevo, puedes bajarlo y ejecutarlo así:)*
```bash
curl -fsSL https://raw.githubusercontent.com/torobyte/torobyte-remote-server/main/deploy/restore-torobyte.sh -o /tmp/restore-torobyte.sh
sudo bash /tmp/restore-torobyte.sh /ruta/torobyte-backup-YYYYMMDD-HHMMSS.tar.gz
```

**Restaurar directamente desde FTP / FTPS:**
```bash
sudo bash /tmp/restore-torobyte.sh \
  --ftp "ftp://servidor-ftp:21/torobyte-backups/torobyte-backup-YYYYMMDD-HHMMSS.tar.gz" \
  --user "usuario:contraseña" \
  --ftps
```

> **Nota sobre `--restore-config`:** Por defecto el script **conserva** el `.env` y `compose.yaml` del servidor nuevo (para no sobrescribir la IP nueva del VPS). Agrega `--restore-config` solo si estás restaurando en el **mismo servidor** con la misma IP.

---

<a id="puertos-y-firewall"></a>

## Puertos y Firewall

El instalador automático configura **UFW** automáticamente. Si tu proveedor de nube (AWS, Azure, GCP, Oracle Cloud, Hetzner, DigitalOcean, etc.) tiene un firewall externo / Security Group, asegúrate de abrir estos puertos:

| Puerto | Protocolo | Servicio |
| --- | --- | --- |
| `80` | TCP | HTTP (redirección a HTTPS y renovación automática Let's Encrypt) |
| `443` | TCP | Nginx HTTPS (`/`, `/portal`, `/admin`, `/sr`, proxy WSS) |
| `9099` | TCP | Señalización directa WSS (TLS) para clientes de escritorio y móviles |
| `3478` | TCP y UDP | Coturn STUN / TURN |
| `50000–60000` | UDP | Rango de puertos de media WebRTC / TURN |

---

## Estructura de carpetas en el servidor

| Ruta | Contenido |
| --- | --- |
| `/opt/torobyte-server/` | `compose.yaml`, `.env`, `actualizar.sh`, `CREDENCIALES.txt` |
| `/var/lib/crossdesk/db/` | Bases de datos SQLite y llaves (`torobyte_vault.key`, `admin_password.json`) |
| `/var/lib/crossdesk/certs/` | Certificados TLS usados por `crossdesk-server` y `coturn` |
| `/var/log/crossdesk/` | Logs del servidor de señalización y de Coturn (`coturn/turn.log`) |
| `/var/www/torobyte-web/` | Archivos estáticos del portal web servidos por Nginx |
| `/etc/nginx/sites-available/torobyte-remote.conf` | Configuración del proxy inverso Nginx |

---

## Despliegue manual con Docker (Sin instalador automático)

Si prefieres configurar todo manualmente:

```bash
git clone https://github.com/torobyte/torobyte-remote-server.git /opt/torobyte-server
cd /opt/torobyte-server
cp .env.example .env

# Genera dos secretos aleatorios distintos de 64 caracteres hex:
openssl rand -hex 32
openssl rand -hex 32
```

Edita `.env` completando al menos:
- `EXTERNAL_IP` (IP pública del VPS)
- `INTERNAL_IP` (IP privada/interfaz local del VPS)
- `COTURN_PUBLIC_HOST` (tu dominio, ej. `remoto.tudominio.com`)
- `COTURN_AUTH_SECRET` y `COTURN_STATELESS_NONCE_SECRET`
- `ADMIN_USERNAME` y `ADMIN_PASSWORD`

Luego valida y levanta los servicios:

```bash
sudo docker compose config -q
sudo docker compose pull
sudo docker compose up -d --no-build
sudo docker compose ps
```

---

<a id="comandos-útiles-y-solución-de-problemas"></a>

## Comandos útiles y solución de problemas

### Ver estado de contenedores y servicios
```bash
cd /opt/torobyte-server && sudo docker compose ps
sudo systemctl status nginx --no-pager
sudo systemctl status torobyte-host-ops.service --no-pager
```

### Ver logs en tiempo real
```bash
# Logs del servidor de señalización / API
sudo tail -f /var/log/crossdesk/*.log

# Logs de Coturn (STUN/TURN)
sudo tail -f /var/log/crossdesk/coturn/turn.log

# Logs de Nginx (accesos y errores web)
sudo tail -f /var/log/nginx/error.log

# Logs del agente de actualización en línea
sudo journalctl -u torobyte-host-ops.service -n 50 --no-pager
```

### Reiniciar servicios
```bash
# Reiniciar solo el backend
cd /opt/torobyte-server && sudo docker compose restart crossdesk-server

# Reiniciar todo el stack (backend + Coturn)
cd /opt/torobyte-server && sudo docker compose restart

# Recargar Nginx
sudo nginx -t && sudo systemctl reload nginx
```

### Verificar y renovar certificado SSL (Let's Encrypt)
```bash
sudo certbot certificates
sudo certbot renew --dry-run
```

### Ver credenciales iniciales generadas por el instalador
```bash
sudo cat /opt/torobyte-server/CREDENCIALES.txt
```

### Optimizar red del VPS para máxima estabilidad de video (UDP 25 MB + TCP BBR)
Aplica buffers UDP de 25 MB para Coturn y control de congestión **TCP BBR** (reduce el pixelado y pérdida de paquetes en conexiones por relay):
```bash
curl -fsSL https://raw.githubusercontent.com/torobyte/torobyte-remote-server/main/deploy/tune-network.sh | sudo bash
```

### Problemas frecuentes
- **Los clientes no conectan tras migrar de servidor:** verifica que `EXTERNAL_IP`, `INTERNAL_IP` y `COTURN_PUBLIC_HOST` en `/opt/torobyte-server/.env` correspondan a la IP del **nuevo** VPS, que el puerto `9099/tcp` esté abierto y que el certificado SSL en `/var/lib/crossdesk/certs/` coincida con tu dominio.
- **Error `git pull` con cambios locales en `/opt/torobyte-server`:** si solo usas imágenes de GHCR, ejecuta directamente `sudo /opt/torobyte-server/actualizar.sh` (no requiere `git pull`). Si necesitas sincronizar el repo git descartando cambios locales: `cd /opt/torobyte-server && git fetch origin && git reset --hard origin/main` (tu archivo `.env` no se borra porque está en `.gitignore`).
- **El portal web no refleja los últimos cambios visuales:** ejecuta `curl -fsSL https://raw.githubusercontent.com/torobyte/torobyte-remote-server/main/deploy/sync-web.sh | sudo bash` y recarga el navegador con `Ctrl+Shift+R` (`Cmd+Shift+R` en macOS).

---

## Seguridad y cifrado

- **Cifrado de extremo a extremo (E2EE):** video, audio, control de teclado/mouse, transferencia de archivos, chat y llamadas usan **DTLS-SRTP (AES)** negociado entre los extremos; el servidor relay TURN nunca puede descifrar el tráfico.
- **Comunicaciones sobre TLS 1.2/1.3 (`WSS / HTTPS`)** con renovación automática Let's Encrypt.
- **Bóveda cifrada (`AES-256-GCM`):** las contraseñas de equipos en `/portal` se almacenan cifradas en disco con llave local del servidor.
- **Protección de accesos:** soporte nativo para **2FA (TOTP)** en `/admin`, `/portal` y aplicación de escritorio, más verificación **Cloudflare Turnstile** configurable desde `/admin`.
- **Aislamiento de red TURN:** Coturn bloquea destinos privados RFC 1918 y metadatos cloud (`--denied-peer-ip`).

---

## Licencia y créditos

Basado en **[CrossDesk Server](https://github.com/kunkundi/crossdesk-server)** y distribuido bajo la licencia **GNU Lesser General Public License v3.0 (`LGPL-3.0`)**. Consulta [LICENSE](LICENSE) para más información.
