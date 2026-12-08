// Torobyte Remote Web Client configuration & Portal auto-connect bridge
(function () {
  const host = window.location.hostname || "remoto.torobyte.com";
  window.CROSSDESK_CONFIG = {
    signalingUrl: `wss://${host}:9099`,
    iceServers: [{ urls: [`stun:${host}:3478`] }],
  };

  window.addEventListener("DOMContentLoaded", function () {
    let target = null;
    try {
      const raw = localStorage.getItem("torobyte_web_target") || sessionStorage.getItem("torobyte_web_target");
      if (raw) {
        localStorage.removeItem("torobyte_web_target");
        sessionStorage.removeItem("torobyte_web_target");
        const parsed = JSON.parse(raw);
        if (!parsed.expiresAt || Date.now() <= parsed.expiresAt) {
          target = parsed;
        }
      }
    } catch (_) {}

    if (!target || !target.id) return;

    const idInput = document.getElementById("transmission-id");
    const pwdInput = document.getElementById("transmission-pwd");
    const connectBtn = document.getElementById("connect");
    const titleEl = document.getElementById("connection-title");

    if (idInput) {
      idInput.value = String(target.id).replace(/\D/g, "");
      idInput.dispatchEvent(new Event("input", { bubbles: true }));
    }
    if (pwdInput && target.password) {
      pwdInput.value = String(target.password);
      pwdInput.dispatchEvent(new Event("input", { bubbles: true }));
    }
    if (titleEl && target.name) {
      titleEl.innerHTML = `Conectando con <span></span>`;
      titleEl.querySelector("span").textContent = target.name;
    }

    // If both ID and saved password exist, auto-connect as soon as signaling logs in
    if (target.password && target.password.length >= 6) {
      let attempts = 0;
      const timer = setInterval(function () {
        attempts++;
        if (attempts > 80) {
          clearInterval(timer);
          return;
        }
        if (connectBtn && !connectBtn.disabled && typeof window.connect === "function") {
          clearInterval(timer);
          window.connect();
        }
      }, 200);
    } else if (pwdInput) {
      pwdInput.focus();
    }
  });
})();
