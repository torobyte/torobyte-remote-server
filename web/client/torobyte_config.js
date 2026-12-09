// Torobyte Remote Web Client — Private Direct Popup Session Bridge
(function () {
  const host = window.location.hostname || "remoto.torobyte.com";
  window.CROSSDESK_CONFIG = {
    signalingUrl: `wss://${host}:9099`,
    iceServers: [{ urls: [`stun:${host}:3478`] }],
  };

  // Read target BEFORE DOM paint; block direct public access to /web/
  let target = null;
  try {
    const raw = localStorage.getItem("torobyte_web_target") || sessionStorage.getItem("torobyte_web_target");
    if (raw) {
      localStorage.removeItem("torobyte_web_target");
      sessionStorage.removeItem("torobyte_web_target");
      const parsed = JSON.parse(raw);
      if (parsed && parsed.id && (!parsed.expiresAt || Date.now() <= parsed.expiresAt)) {
        target = parsed;
      }
    }
  } catch (_) {}

  const hasCookie = document.cookie.split(";").some((c) => c.trim() === "torobyte_tech_auth=1");
  if (!hasCookie || !target || !target.id) {
    window.location.replace("/portal/");
    return;
  }

  // Immediately hide the legacy /web/ connection form before first paint
  document.documentElement.classList.add("tb-direct-session");

  window.addEventListener("DOMContentLoaded", function () {
    document.title = `Torobyte Remoto — ${target.name || target.id}`;

    // Add sleek direct connecting splash (replaced automatically when video starts)
    const splash = document.createElement("div");
    splash.id = "tb-connecting-splash";
    splash.innerHTML = `
      <div class="tb-splash-card">
        <div class="tb-spinner"></div>
        <div class="tb-splash-title">Conectando con <strong></strong></div>
        <div class="tb-splash-sub">Estableciendo sesión cifrada de extremo a extremo (DTLS-SRTP)...</div>
      </div>
    `;
    splash.querySelector("strong").textContent = target.name || target.id;
    document.body.appendChild(splash);

    const wantViewOnly = Boolean(target.viewOnly) || window.location.search.includes("view_only=1");
    // Floating quick Fullscreen + Close bar (top-right, subtle)
    const fsBar = document.createElement("div");
    fsBar.id = "tb-popup-bar";
    fsBar.innerHTML = `
      ${wantViewOnly ? `<span style="background:#1e3a8a;color:#e0f2fe;padding:4px 9px;border-radius:6px;font-size:11.5px;font-weight:700;">👁 Solo ver</span>` : ""}
      <button id="tb-btn-fs" type="button" title="Pantalla completa">⛶ Pantalla completa</button>
    `;
    document.body.appendChild(fsBar);
    if (wantViewOnly) {
      const enforceViewOnly = () => {
        if (window.CrossDeskControl && !window.CrossDeskControl.viewOnly) {
          window.CrossDeskControl.setViewOnly(true);
        }
      };
      setInterval(enforceViewOnly, 400);
    }

    const fsBtn = document.getElementById("tb-btn-fs");
    function syncFsLabel() {
      const isFs = !!document.fullscreenElement;
      fsBtn.textContent = isFs ? "✕ Salir pantalla completa" : "⛶ Pantalla completa";
    }
    fsBtn.addEventListener("click", () => {
      if (!document.fullscreenElement) {
        document.documentElement.requestFullscreen?.().catch(() => {});
      } else {
        document.exitFullscreen?.().catch(() => {});
      }
    });
    document.addEventListener("fullscreenchange", syncFsLabel);

    const videoEl = document.getElementById("video");
    if (videoEl) {
      const hideSplash = () => {
        if (splash && splash.parentNode) splash.classList.add("hidden");
      };
      videoEl.addEventListener("playing", hideSplash);
      videoEl.addEventListener("loadeddata", hideSplash);
    }

    const idInput = document.getElementById("transmission-id");
    const pwdInput = document.getElementById("transmission-pwd");
    const connectBtn = document.getElementById("connect");

    if (idInput) {
      idInput.value = String(target.id).replace(/\D/g, "");
      idInput.dispatchEvent(new Event("input", { bubbles: true }));
    }
    if (pwdInput && target.password) {
      pwdInput.value = String(target.password);
      pwdInput.dispatchEvent(new Event("input", { bubbles: true }));
    }

    // If no saved password, prompt cleanly via lightweight overlay
    if (!target.password || target.password.length < 6) {
      splash.innerHTML = `
        <form id="tb-pw-form" class="tb-splash-card">
          <div class="tb-splash-title">Contraseña para <strong></strong></div>
          <input id="tb-pw-input" type="password" placeholder="Ingresa la contraseña (6-32 caracteres)" minlength="6" maxlength="32" required autofocus />
          <button type="submit" class="tb-splash-btn">Conectar ahora</button>
        </form>
      `;
      splash.querySelector("strong").textContent = target.name || target.id;
      document.getElementById("tb-pw-form").addEventListener("submit", (e) => {
        e.preventDefault();
        const pw = document.getElementById("tb-pw-input").value;
        if (pwdInput) {
          pwdInput.value = pw;
          pwdInput.dispatchEvent(new Event("input", { bubbles: true }));
        }
        splash.innerHTML = `
          <div class="tb-splash-card">
            <div class="tb-spinner"></div>
            <div class="tb-splash-title">Conectando...</div>
          </div>
        `;
        startAutoConnect();
      });
      return;
    }

    function startAutoConnect() {
      let attempts = 0;
      const timer = setInterval(function () {
        attempts++;
        if (attempts > 200) {
          clearInterval(timer);
          return;
        }
        if (connectBtn && !connectBtn.disabled && typeof window.connect === "function") {
          clearInterval(timer);
          window.connect();
        }
      }, 60);
    }

    startAutoConnect();
  });
})();
