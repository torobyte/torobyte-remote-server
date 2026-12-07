<div align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/branding/torobyte-banner-dark.png" />
    <source media="(prefers-color-scheme: light)" srcset="docs/branding/torobyte-banner-light.png" />
    <img src="docs/branding/torobyte-banner-light.png" width="460" alt="Torobyte — Servicios Informáticos" />
  </picture>

  <h1>Torobyte Remote Server</h1>
  <p><strong>Servidor propio de señalización WSS, panel de administración y relay TURN (Coturn) para <a href="https://github.com/torobyte/torobyte-remote">Torobyte Remote</a>.</strong></p>

  <p>
    <a href="#despliegue-rápido-con-docker">Despliegue rápido</a> ·
    <a href="#puertos-necesarios">Puertos</a> ·
    <a href="#certificado-tls-y-dominio">Certificado TLS</a> ·
    <a href="#panel-de-administración">Panel Admin</a> ·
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

**Torobyte Remote Server** provee la infraestructura propia de señalización y relay TURN para **[Torobyte Remote](https://github.com/torobyte/torobyte-remote)**, basado en [CrossDesk Server](https://github.com/kunkundi/crossdesk-server).

Incluye:
- **Servidor de señalización WebSocket seguro (WSS)** para asignación de IDs de 9 dígitos, descubrimiento de pares y negociación P2P.
- **Servidor Coturn (STUN/TURN)** integrado en Docker Compose con credenciales temporales firmadas para garantizar conexión incluso detrás de NAT estrictos o firewalls corporativos.
- **Panel web de administración** opcional (con logo de Torobyte) para monitorear dispositivos, sesiones activas y anuncios.

---

<a id="puertos-necesarios"></a>

## Puertos necesarios

Abre estos puertos en el firewall de tu VPS Linux (Ubuntu 22.04/24.04 o Debian 12):

| Puerto | Protocolo | Servicio |
| --- | --- | --- |
| `9099` *(o `443` detrás de Caddy/Nginx)* | TCP | Señalización WSS y panel web |
| `3478` | TCP y UDP | Coturn STUN / TURN |
| `50000–60000` | UDP | Rango de puertos de media TURN |

---

<a id="despliegue-rápido-con-docker"></a>

## Despliegue rápido con Docker

En tu servidor Linux con Docker Engine y el plugin `docker compose`:

```bash
git clone https://github.com/torobyte/torobyte-remote-server.git
cd torobyte-remote-server
cp .env.example .env

# Genera dos secretos aleatorios distintos para .env:
openssl rand -hex 32
openssl rand -hex 32
```

Edita `.env` con tus datos:

```env
EXTERNAL_IP=TU_IP_PUBLICA
INTERNAL_IP=TU_IP_PRIVADA_O_PUBLICA
CROSSDESK_SERVER_PORT=9099
CROSSDESK_IMAGE=ghcr.io/torobyte/torobyte-remote-server:latest

COTURN_PORT=3478
MIN_PORT=50000
MAX_PORT=60000
COTURN_REALM=torobyte
COTURN_PUBLIC_HOST=remote.torobyte.com
COTURN_AUTH_SECRET=<primer_secreto_generado>
COTURN_STATELESS_NONCE_SECRET=<segundo_secreto_generado>

# Opcional: habilita el panel de administración web
ADMIN_USERNAME=admin
ADMIN_PASSWORD=<contraseña_segura>
```

Valida e inicia los contenedores:

```bash
sudo docker compose config -q
sudo docker compose pull
sudo docker compose up -d
sudo docker compose ps
```

---

<a id="certificado-tls-y-dominio"></a>

## Certificado TLS y dominio

- **Producción (recomendado):** apunta un subdominio (por ejemplo `remote.torobyte.com`) a tu VPS y usa un certificado válido de **Let's Encrypt** (ya sea montando el certificado en `/var/lib/crossdesk/certs/` o colocando **Caddy / Nginx** delante en el puerto `443` con proxy WebSocket). Con un certificado público válido **ningún cliente Mac ni Windows necesita instalar certificados raíz manualmente**.
- **Pruebas con IP (autofirmado):** al arrancar por primera vez sin certificados propios, el contenedor genera un certificado autofirmado en `/var/lib/crossdesk/certs/`. Para conectar clientes en ese modo debes confiar el archivo `api.crossdesk.cn_root.crt` en cada equipo cliente.

---

<a id="panel-de-administración"></a>

## Panel de administración

Si defines `ADMIN_USERNAME` y `ADMIN_PASSWORD` en `.env`, el panel de administración de **Torobyte Remote Server** queda disponible en `https://<tu-servidor>:9099/admin` (o en el puerto configurado en `CROSSDESK_ADMIN_PORT`).

---

## Licencia y créditos

Basado en **[CrossDesk Server](https://github.com/kunkundi/crossdesk-server)** y distribuido bajo la licencia **GNU Lesser General Public License v3.0 (`LGPL-3.0`)**. Consulta [LICENSE](LICENSE) para más información.
