<div align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/branding/torobyte-banner-dark.png" />
    <source media="(prefers-color-scheme: light)" srcset="docs/branding/torobyte-banner-light.png" />
    <img src="docs/branding/torobyte-banner-light.png" width="460" alt="Torobyte — Servicios Informáticos" />
  </picture>

  <h1>Torobyte Remote Server</h1>
  <p><strong>Servidor propio de señalización WSS, Portal de Equipos, Panel de Administración y relay TURN (Coturn) para <a href="https://github.com/torobyte/torobyte-remote">Torobyte Remote</a>.</strong></p>

  <p>
    <a href="#instalación-automática-en-1-comando">Instalación automática</a> ·
    <a href="#actualización-rápida">Actualización</a> ·
    <a href="#puertos-necesarios">Puertos</a> ·
    <a href="#despliegue-manual-con-docker">Despliegue manual</a> ·
    <a href="#seguridad-y-cifrado">Seguridad</a> ·
    <a href="https://github.com/torobyte/torobyte-remote">Cliente Torobyte Remote</a>
  </p>

  <p>
    <img src="https://img.shields.io/badge/Docker-Compose-2496ED?style=flat-square&logo=docker&logoColor=white" alt="Docker Compose" />
    <img src="https://img.shields.io/badge/arquitecturas-amd64%20%7C%20arm64-0078D4?style=flat-square" alt="Arquitecturas amd64 y arm64" />
    <a href="LICENSE"><img src="https://img.shields.io/badge/licencia-LGPL--3.0-blue?style=flat-square" alt="Licencia LGPL-3.0" /></a>
  </p>
</div>

---

## Descripción general

**Torobyte Remote Server** provee la infraestructura propia de señalización, cuentas de técnicos y relay TURN para **[Torobyte Remote](https://github.com/torobyte/torobyte-remote)**, basado en [CrossDesk Server](https://github.com/kunkundi/crossdesk-server).

Incluye:
- **Servidor de señalización WebSocket seguro (WSS / TLS)** para asignación de IDs de 9 dígitos, estado en línea y negociación P2P.
- **Servidor Coturn (STUN/TURN)** integrado en Docker Compose con credenciales temporales firmadas para garantizar conexión incluso detrás de NAT estrictos o firewalls corporativos.
- **Portal de Equipos (`/portal`)** con carpetas por empresa, carpetas compartidas entre técnicos, **★ Favoritos** sincronizados y bóveda cifrada (`AES-256-GCM`).
- **Panel de Administración (`/admin`)** para gestionar técnicos, dispositivos, respaldos FTP/FTPS y anuncios.
- **Landing de descargas (`/`)** con detección automática de sistema operativo conectada a GitHub Releases.

---

<a id="instalación-automática-en-1-comando"></a>

## Instalación automática en 1 comando (VPS Ubuntu / Debian)

Ideal para desplegar un servidor nuevo desde cero. Antes de ejecutarlo, apunta el registro **DNS `A`** de tu dominio o subdominio (por ejemplo `remoto.tudominio.com`) hacia la IP pública de tu VPS.

Ejecuta este único comando en el terminal del servidor:

```bash
curl -fsSL https://raw.githubusercontent.com/torobyte/torobyte-remote-server/main/deploy/install-torobyte-server.sh | sudo bash
```

### ¿Qué automatiza el instalador?
1. **Detecta automáticamente** la IP pública (`EXTERNAL_IP`) y la IP privada (`INTERNAL_IP`) del VPS.
2. **Solicita tu dominio o subdominio** y verifica si el DNS ya resuelve a la IP del servidor.
3. **Instala todas las dependencias:** Docker Engine + Docker Compose, Nginx, Certbot y Firewall UFW.
4. **Emite e instala el certificado SSL Let's Encrypt** y crea un *hook* de renovación automática en `/etc/letsencrypt/renewal-hooks/deploy/torobyte-remote.sh` para recargar certificados y contenedores sin intervención.
5. **Configura Nginx** como proxy inverso HTTPS (`443 → 9099` con soporte WebSocket) y abre los puertos necesarios en UFW.
6. **Genera automáticamente** los secretos de Coturn y una **contraseña aleatoria segura de 16 caracteres** para el usuario `admin`.
7. **Levanta los contenedores** en `/opt/torobyte-server` y muestra en pantalla (y guarda en `/opt/torobyte-server/CREDENCIALES.txt` con permisos `600`) las URLs, usuario y clave generados.

---

<a id="actualización-rápida"></a>

## Actualización rápida

Para actualizar a la última imagen publicada en GHCR sin perder datos ni configuración:

```bash
cd /opt/torobyte-server && sudo docker compose pull crossdesk-server && sudo docker compose up -d crossdesk-server && sudo docker compose ps
```

---

<a id="puertos-necesarios"></a>

## Puertos necesarios

El instalador automático configura estos puertos en **UFW** (asegúrate de permitirlos también en el firewall externo de tu proveedor cloud si aplica):

| Puerto | Protocolo | Servicio |
| --- | --- | --- |
| `80` / `443` | TCP | Nginx HTTPS (Portal, Admin, Descargas y validación Let's Encrypt) |
| `9099` | TCP | Señalización WSS (TLS) |
| `3478` | TCP y UDP | Coturn STUN / TURN |
| `50000–60000` | UDP | Rango de puertos de media WebRTC / TURN |

---

<a id="despliegue-manual-con-docker"></a>

## Despliegue manual con Docker

Si prefieres instalar manualmente en tu propio servidor Linux con Docker Engine y `docker compose`:

```bash
git clone https://github.com/torobyte/torobyte-remote-server.git /opt/torobyte-server
cd /opt/torobyte-server
cp .env.example .env

# Genera dos secretos aleatorios distintos para .env:
openssl rand -hex 32
openssl rand -hex 32
```

Edita `.env` con tus datos (`EXTERNAL_IP`, `INTERNAL_IP`, `COTURN_PUBLIC_HOST`, `COTURN_AUTH_SECRET`, `COTURN_STATELESS_NONCE_SECRET`, `ADMIN_USERNAME` y `ADMIN_PASSWORD`) y levanta el stack:

```bash
sudo docker compose config -q
sudo docker compose pull
sudo docker compose up -d
sudo docker compose ps
```

### Restaurar desde un respaldo

Si necesitas restaurar una copia de seguridad generada desde el panel de administración, utiliza el script incluido en [`deploy/restore-torobyte.sh`](deploy/restore-torobyte.sh).

---

<a id="seguridad-y-cifrado"></a>

## Seguridad y cifrado

- **Sesiones remotas cifradas de extremo a extremo (E2EE):** video, audio, entrada remota, archivos, chat y llamadas de voz/cámara usan **DTLS-SRTP (AES)** negociado directamente entre los extremos; el servidor relay TURN no puede descifrar el contenido.
- **Señalización y paneles sobre TLS 1.2/1.3 (`WSS / HTTPS`)** con certificados válidos de Let's Encrypt.
- **Bóveda de contraseñas cifrada (`AES-256-GCM`):** las contraseñas de equipos guardados en `/portal` se cifran en disco con clave local del servidor.
- **Aislamiento de red TURN:** Coturn bloquea destinos RFC 1918 y metadatos cloud (`--denied-peer-ip`) para evitar abusos de relay interno.

---

## Licencia y créditos

Basado en **[CrossDesk Server](https://github.com/kunkundi/crossdesk-server)** y distribuido bajo la licencia **GNU Lesser General Public License v3.0 (`LGPL-3.0`)**. Consulta [LICENSE](LICENSE) para más información.
