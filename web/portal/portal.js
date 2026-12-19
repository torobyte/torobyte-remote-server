(function () {
  const SESSION_KEY = "torobyte_portal_session_v1";
  const WEB_TARGET_KEY = "torobyte_web_target";

  let session = null;
  let folders = [];
  let technicians = [];
  let selectedFolderId = 0;
  let shareFolderId = 0;
  let searchQuery = "";
  let onlineOnly = false;
  let showWol = true;
  let gridMode = false;
  let srProfile = null;
  let chatPeerId = "";
  let chatPeerName = "";
  let chatPollTimer = null;
  let diagDeviceId = "";
  let diagDeviceName = "";
  let diagPollTimer = null;
  let pendingTotpSecret = "";
  let lastPortalReports = [];

  const $ = (id) => document.getElementById(id);

  function loadStoredSession() {
    try {
      const raw = localStorage.getItem(SESSION_KEY);
      if (!raw) return null;
      const parsed = JSON.parse(raw);
      if (parsed && parsed.token) return parsed;
    } catch (_) {}
    return null;
  }

  function saveStoredSession(s) {
    session = s;
    try {
      if (s) localStorage.setItem(SESSION_KEY, JSON.stringify(s));
      else localStorage.removeItem(SESSION_KEY);
    } catch (_) {}
  }

  function formatId(raw) {
    const d = String(raw || "").replace(/\D/g, "");
    if (d.length === 9) return `${d.slice(0, 3)} ${d.slice(3, 6)} ${d.slice(6, 9)}`;
    return raw || "";
  }

  function translateError(code) {
    const map = {
      invalid_credentials: "Usuario o contraseña incorrectos.",
      account_disabled: "Esta cuenta está deshabilitada.",
      plan_expired: "Tu licencia venció. Contacta al administrador para renovarla.",
      device_limit_reached: "Alcanzaste el límite de equipos de tu plan actual.",
      duplicate_device_id: "Ya existe un equipo registrado con ese mismo ID en tu cuenta.",
      slug_taken: "Ese identificador de enlace ya está en uso por otro técnico.",
      invalid_slug: "El identificador debe tener entre 3 y 48 caracteres (letras, números o guiones).",
      too_many_attempts: "Demasiados intentos fallidos. Espera unos minutos.",
      unauthorized: "Tu sesión expiró. Vuelve a iniciar sesión.",
      forbidden: "No tienes permisos para modificar esta empresa.",
      user_not_found: "No se encontró un técnico activo con ese usuario.",
      cannot_share_with_self: "No puedes compartir una carpeta contigo mismo.",
      invalid_folder_name: "Ingresa un nombre válido para la empresa.",
      invalid_device_name: "Ingresa un nombre válido para el equipo.",
      invalid_device_id: "El ID del equipo debe tener 9 dígitos.",
      invalid_device_password: "La contraseña del equipo puede tener hasta 32 caracteres.",
      invalid_current_password: "La contraseña actual es incorrecta.",
      invalid_new_password: "La nueva contraseña debe tener entre 6 y 64 caracteres.",
      "2fa_required": "Ingresa el código de 6 dígitos de tu app Authenticator.",
      invalid_2fa_code: "Código 2FA incorrecto o vencido. Intenta con el código actual.",
      viewer_readonly: "Tu rol es Solo visualización y no permite realizar cambios ni ejecutar comandos.",
    };
    return map[code] || `No se pudo completar la operación (${code || "error"}).`;
  }

  function showPortalAlert(msg) {
    const el = $("portal-alert");
    if (!msg) {
      el.classList.add("hidden");
      el.textContent = "";
    } else {
      el.textContent = msg;
      el.classList.remove("hidden");
    }
  }

  async function api(path, options = {}) {
    const headers = Object.assign({ "Content-Type": "application/json" }, options.headers || {});
    if (session && session.token) {
      headers["Authorization"] = `Bearer ${session.token}`;
    }
    const res = await fetch(path, {
      ...options,
      headers,
      cache: "no-store",
    });
    const data = await res.json().catch(() => ({}));
    if (res.status === 401 && path !== "/api/account/login") {
      saveStoredSession(null);
      showLogin("Tu sesión expiró. Vuelve a iniciar sesión.");
      throw new Error("unauthorized");
    }
    if (!res.ok) {
      const err = new Error(data.error || `http_${res.status}`);
      err.data = data;
      throw err;
    }
    return data;
  }

  function setTechAuthCookie(active) {
    const secure = window.location.protocol === "https:" ? "; Secure" : "";
    if (active) {
      document.cookie = "torobyte_tech_auth=1; path=/; SameSite=Lax" + secure;
    } else {
      document.cookie = "torobyte_tech_auth=; path=/; max-age=0; SameSite=Lax" + secure;
    }
  }

  function showLogin(errorMsg = "") {
    setTechAuthCookie(false);
    $("portal-view").classList.add("hidden");
    $("login-view").classList.remove("hidden");
    const err = $("login-error");
    if (errorMsg) {
      err.textContent = errorMsg;
      err.classList.remove("hidden");
    } else {
      err.classList.add("hidden");
    }
  }

  const SVG = {
    monitor: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="2" y="3" width="20" height="14" rx="2"/><line x1="8" y1="21" x2="16" y2="21"/><line x1="12" y1="17" x2="12" y2="21"/></svg>`,
    eye: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M1 12s4-8 11-8 11 8 11 8-4 8-11 8-11-8-11-8z"/><circle cx="12" cy="12" r="3"/></svg>`,
    terminal: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><polyline points="4 17 10 11 4 5"/><line x1="12" y1="19" x2="20" y2="19"/></svg>`,
    folder: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M22 19a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h5l2 3h9a2 2 0 0 1 2 2z"/></svg>`,
    subfolder: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><polyline points="15 10 20 15 15 20"/><path d="M4 4v7a4 4 0 0 0 4 4h12"/></svg>`,
    building: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="4" y="2" width="16" height="20" rx="2"/><line x1="9" y1="6" x2="9" y2="6.01"/><line x1="15" y1="6" x2="15" y2="6.01"/><line x1="9" y1="10" x2="9" y2="10.01"/><line x1="15" y1="10" x2="15" y2="10.01"/><line x1="9" y1="14" x2="9" y2="14.01"/><line x1="15" y1="14" x2="15" y2="14.01"/><path d="M9 22v-4h6v4"/></svg>`,
    zap: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><polygon points="13 2 3 14 12 14 11 22 21 10 12 10 13 2"/></svg>`,
    chat: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M21 15a2 2 0 0 1-2 2H7l-4 4V5a2 2 0 0 1 2-2h14a2 2 0 0 1 2 2z"/></svg>`,
    video: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><polygon points="23 7 16 12 23 17 23 7"/><rect x="1" y="5" width="15" height="14" rx="2"/></svg>`,
    bell: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M18 8A6 6 0 0 0 6 8c0 7-3 9-3 9h18s-3-2-3-9"/><path d="M13.73 21a2 2 0 0 1-3.46 0"/></svg>`,
    bellOff: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M13.73 21a2 2 0 0 1-3.46 0"/><path d="M18.63 13A17.89 17.89 0 0 1 18 8"/><path d="M6.26 6.26A5.86 5.86 0 0 0 6 8c0 7-3 9-3 9h14"/><path d="M18 8a6 6 0 0 0-9.33-5"/><line x1="1" y1="1" x2="23" y2="23"/></svg>`,
    edit: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M11 4H4a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h14a2 2 0 0 0 2-2v-7"/><path d="M18.5 2.5a2.121 2.121 0 0 1 3 3L12 15l-4 1 1-4 9.5-9.5z"/></svg>`,
    trash: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><polyline points="3 6 5 6 21 6"/><path d="M19 6v14a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2V6m3 0V4a2 2 0 0 1 2-2h4a2 2 0 0 1 2 2v2"/></svg>`,
    shield: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M12 22s8-4 8-10V5l-8-3-8 3v7c0 6 8 10 8 10z"/></svg>`,
    shieldCheck: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M12 22s8-4 8-10V5l-8-3-8 3v7c0 6 8 10 8 10z"/><polyline points="9 12 11 14 15 10"/></svg>`,
    starFill: `<svg class="ico-svg" viewBox="0 0 24 24" fill="currentColor" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><polygon points="12 2 15.09 8.26 22 9.27 17 14.14 18.18 21.02 12 17.77 5.82 21.02 7 14.14 2 9.27 8.91 8.26 12 2"/></svg>`,
    star: `<svg class="ico-svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><polygon points="12 2 15.09 8.26 22 9.27 17 14.14 18.18 21.02 12 17.77 5.82 21.02 7 14.14 2 9.27 8.91 8.26 12 2"/></svg>`,
    cpu: `<svg class="ico-svg" style="width:13px;height:13px;" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round"><rect x="4" y="4" width="16" height="16" rx="2"/><rect x="9" y="9" width="6" height="6"/><line x1="9" y1="1" x2="9" y2="4"/><line x1="15" y1="1" x2="15" y2="4"/><line x1="9" y1="20" x2="9" y2="23"/><line x1="15" y1="20" x2="15" y2="23"/><line x1="20" y1="9" x2="23" y2="9"/><line x1="20" y1="14" x2="23" y2="14"/><line x1="1" y1="9" x2="4" y2="9"/><line x1="1" y1="14" x2="4" y2="14"/></svg>`,
    ram: `<svg class="ico-svg" style="width:13px;height:13px;" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round"><rect x="2" y="7" width="20" height="10" rx="2"/><line x1="6" y1="17" x2="6" y2="20"/><line x1="10" y1="17" x2="10" y2="20"/><line x1="14" y1="17" x2="14" y2="20"/><line x1="18" y1="17" x2="18" y2="20"/><line x1="7" y1="11" x2="7" y2="13"/><line x1="12" y1="11" x2="12" y2="13"/><line x1="17" y1="11" x2="17" y2="13"/></svg>`,
    disk: `<svg class="ico-svg" style="width:13px;height:13px;" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round"><line x1="22" y1="12" x2="2" y2="12"/><path d="M5.45 5.11L2 12v6a2 2 0 0 0 2 2h16a2 2 0 0 0 2-2v-6l-3.45-6.89A2 2 0 0 0 16.76 4H7.24a2 2 0 0 0-1.79 1.11z"/><line x1="6" y1="16" x2="6.01" y2="16"/><line x1="10" y1="16" x2="10.01" y2="16"/></svg>`,
    osWin: `<svg class="ico-svg" style="width:13px;height:13px;color:#0284c7;" viewBox="0 0 24 24" fill="currentColor"><path d="M2 3.5h9.2v8.2H2V3.5zm10.8 0H22v8.2h-9.2V3.5zM2 13.3h9.2v8.2H2v-8.2zm10.8 0H22v8.2h-9.2v-8.2z"/></svg>`,
    osMac: `<svg class="ico-svg" style="width:13px;height:13px;" viewBox="0 0 384 512" fill="currentColor"><path d="M318.7 268.7c-.2-36.7 16.4-64.4 50-84.8-18.8-26.9-47.2-41.7-84.7-44.6-35.5-2.8-74.3 20.7-88.5 20.7-15 0-49.4-19.7-76.4-19.7C63.3 141.2 4 184.8 4 273.5q0 39.3 14.4 81.2c12.8 36.7 59 126.7 107.2 125.2 25.2-.6 43-17.9 75.8-17.9 31.8 0 48.3 17.9 76.4 17.9 48.6-.7 90.4-82.5 102.6-119.3-65.2-30.7-61.7-90-61.7-91.9zm-56.6-164.2c27.3-32.4 24.8-61.9 24-72.5-24.1 1.4-52 16.4-67.9 34.9-17.5 19.8-27.8 44.3-25.6 71.9 26.1 2 49.9-11.4 69.5-34.3z"/></svg>`,
    osLinux: `<svg class="ico-svg" style="width:13px;height:13px;" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round"><polyline points="4 17 10 11 4 5"/><line x1="12" y1="19" x2="20" y2="19"/></svg>`
  };
  function osIconFor(osName) {
    const s = String(osName || "").toLowerCase();
    if (s.includes("win")) return SVG.osWin;
    if (s.includes("mac") || s.includes("darwin") || s.includes("osx")) return SVG.osMac;
    return SVG.osLinux;
  }

  function showPortal() {
    setTechAuthCookie(true);
    $("login-view").classList.add("hidden");
    $("portal-view").classList.remove("hidden");
    const u = session.user || {};
    $("user-label").textContent = `${u.display_name || u.username} (@${u.username})`;
    const roleMap = { super_admin: "Super Admin", company_admin: "Admin Empresa", technician: "Técnico", viewer: "Solo ver" };
    if ($("role-pill")) {
      $("role-pill").textContent = roleMap[u.role || "technician"] || "Técnico";
      $("role-pill").classList.remove("hidden");
    }
    if ($("btn-2fa")) {
      $("btn-2fa").innerHTML = u.totp_enabled ? `${SVG.shieldCheck}<span>2FA</span>` : `${SVG.shield}<span>2FA</span>`;
    }
  }

  function openWebConnection(deviceId, password, name, opts = {}) {
    const cleanId = String(deviceId || "").replace(/\D/g, "");
    if (cleanId.length !== 9) {
      showPortalAlert("El ID del equipo debe tener 9 dígitos.");
      return;
    }
    const isViewerRole = (session?.user?.role === "viewer");
    const viewOnly = isViewerRole || Boolean(opts.viewOnly);
    const folderName = opts.folderName || "";
    setTechAuthCookie(true);
    const secure = window.location.protocol === "https:" ? "; Secure" : "";
    document.cookie = "torobyte_web_launch=1; path=/; max-age=20; SameSite=Lax" + secure;
    try {
      localStorage.setItem(
        WEB_TARGET_KEY,
        JSON.stringify({
          id: cleanId,
          password: password || "",
          name: name || formatId(cleanId),
          viewOnly,
          directPopup: true,
          expiresAt: Date.now() + 45000,
        })
      );
    } catch (_) {}
    const w = Math.min(1400, Math.max(1024, Math.round(window.screen.availWidth * 0.88)));
    const h = Math.min(900, Math.max(680, Math.round(window.screen.availHeight * 0.88)));
    const left = Math.max(0, Math.round((window.screen.availWidth - w) / 2));
    const top = Math.max(0, Math.round((window.screen.availHeight - h) / 2));
    const features = `popup=yes,width=${w},height=${h},left=${left},top=${top},menubar=no,toolbar=no,location=no,status=no,resizable=yes,scrollbars=no`;
    const pop = window.open(`/web/?popup=1${viewOnly ? "&view_only=1" : ""}&t=${Date.now()}`, `tb_remote_${cleanId}`, features);
    if (pop) pop.focus();
    // Register auditable session report
    const startedMs = Date.now();
    api("/api/account/sessions/start", {
      method: "POST",
      body: JSON.stringify({
        device_id: cleanId,
        device_name: name || formatId(cleanId),
        folder_name: folderName,
        source: "web",
        view_only: viewOnly,
      }),
    }).then((res) => {
      const uid = res?.session?.session_uid;
      if (!uid || !pop) return;
      const watcher = setInterval(() => {
        if (pop.closed) {
          clearInterval(watcher);
          const dur = Math.max(1, Math.round((Date.now() - startedMs) / 1000));
          api("/api/account/sessions/end", {
            method: "POST",
            body: JSON.stringify({ session_uid: uid, duration_seconds: dur, notes: "" }),
          }).catch(() => {});
        }
      }, 2500);
    }).catch(() => {});
  }

  function render() {
    let totalDevices = 0;
    let totalOnline = 0;
    let totalFavorites = 0;
    const owned = [];
    const shared = [];
    const editableFolders = [];
    let selectedFolder = null;

    for (const f of folders) {
      const devs = f.devices || [];
      const onlineCount = devs.filter((d) => d.online).length;
      const favCount = devs.filter((d) => d.is_favorite).length;
      totalDevices += devs.length;
      totalOnline += onlineCount;
      totalFavorites += favCount;
      f._online = onlineCount;
      if (f.owned) owned.push(f);
      else shared.push(f);
      if (f.owned || f.permission === "edit") editableFolders.push(f);
      if (f.id === selectedFolderId) selectedFolder = f;
    }

    if (selectedFolderId > 0 && !selectedFolder) {
      selectedFolderId = 0;
    }

    $("all-count").textContent = `${totalOnline}/${totalDevices}`;
    $("folder-all").classList.toggle("active", selectedFolderId === 0);
    if ($("fav-count")) $("fav-count").textContent = String(totalFavorites);
    if ($("folder-favorites")) $("folder-favorites").classList.toggle("active", selectedFolderId === -1);
    if ($("kpi-p-online")) $("kpi-p-online").textContent = String(totalOnline);
    if ($("kpi-p-total")) $("kpi-p-total").textContent = String(totalDevices);
    if ($("kpi-p-fav")) $("kpi-p-fav").textContent = String(totalFavorites);
    if (session && session.user && $("plan-pill")) {
      const u = session.user;
      const plan = u.plan_name || "Pro";
      const quota = u.max_devices > 0 ? ` · ${totalDevices}/${u.max_devices}` : "";
      const isLifetime = plan.toLowerCase() === "de por vida";
      $("plan-pill").textContent = `${isLifetime ? "★ " : ""}Plan ${plan}${quota}`;
      $("plan-pill").classList.remove("hidden");
    }

    const ownedWrap = $("owned-folders");
    ownedWrap.replaceChildren();
    if (!owned.length) {
      const p = document.createElement("p");
      p.style.cssText = "font-size:12px;color:#94a3b8;padding:4px 6px;";
      p.textContent = "Crea una empresa con «+ Nueva».";
      ownedWrap.append(p);
    }

    // Build recursive subfolder tree for owned folders
    const ownedById = new Map(owned.map((f) => [f.id, f]));
    const childrenMap = new Map();
    for (const f of owned) {
      const pid = f.parent_id && ownedById.has(f.parent_id) ? f.parent_id : 0;
      if (!childrenMap.has(pid)) childrenMap.set(pid, []);
      childrenMap.get(pid).push(f);
    }
    let draggingPortalDeviceId = 0;
    const flatOwnedOrder = [];
    const renderFolderTree = (parentId, depth, visited = new Set()) => {
      const listChildren = childrenMap.get(parentId) || [];
      for (const f of listChildren) {
        if (visited.has(f.id)) continue;
        visited.add(f.id);
        flatOwnedOrder.push({ folder: f, depth });
        const isSr = f.name === "Soporte Rápido";
        const btn = document.createElement("button");
        btn.type = "button";
        btn.className = "folder-item" + (isSr ? " sr-folder" : "") + (selectedFolderId === f.id ? " active" : "");
        if (depth > 0) btn.style.paddingLeft = `${10 + Math.min(depth, 4) * 16}px`;
        const shareCount = (f.shares || []).length;
        const fColor = f.color || (isSr ? "#0ea5e9" : "#38bdf8");
        const vividFolderSvg = isSr
          ? `<svg class="ico-svg" viewBox="0 0 24 24" fill="currentColor"><polygon points="13 2 3 14 12 14 11 22 21 10 12 10 13 2"/></svg>`
          : (depth > 0
            ? `<svg class="ico-svg" viewBox="0 0 24 24" fill="currentColor" opacity="0.92"><path d="M22 19a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h5l2 3h9a2 2 0 0 1 2 2z"/></svg>`
            : `<svg class="ico-svg" viewBox="0 0 24 24" fill="currentColor"><path d="M22 19a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h5l2 3h9a2 2 0 0 1 2 2z"/></svg>`);
        btn.innerHTML = `
          <div class="fmain" style="min-width:0;">
            <span class="fic-folder-badge" style="color:${fColor};background:${fColor}26;border:1px solid ${fColor}55;box-shadow:0 0 10px ${fColor}22;">${vividFolderSvg}</span>
            <div style="min-width:0;">
              <span class="fname"></span>
              ${shareCount ? `<span class="fsub">Compartida (${shareCount})</span>` : ""}
            </div>
          </div>
          <div style="display:flex;align-items:center;gap:5px;">
            <span class="fshare-trigger" title="Compartir empresa con otros técnicos" style="font-size:12px;opacity:0.75;padding:2px 5px;border-radius:6px;cursor:pointer;">👥</span>
            <span class="fcount ${f._online > 0 ? "online" : ""}">${f._online}/${(f.devices || []).length}</span>
          </div>
        `;
        btn.querySelector(".fname").textContent = f.name;
        btn.addEventListener("contextmenu", (ev) => {
          ev.preventDefault();
          ev.stopPropagation();
          openFolderContextMenu(f, ev.clientX, ev.clientY);
        });
        btn.querySelector(".fshare-trigger")?.addEventListener("click", (ev) => {
          ev.stopPropagation();
          selectedFolderId = f.id;
          shareFolderId = f.id;
          $("share-username").value = "";
          $("share-perm").value = "view";
          renderShareModal();
          $("modal-share").classList.remove("hidden");
        });
        btn.addEventListener("click", () => {
          selectedFolderId = f.id;
          showPortalPage("page-devices");
          render();
        });
        btn.addEventListener("dragover", (ev) => {
          if (!draggingPortalDeviceId) return;
          ev.preventDefault();
          ev.dataTransfer.dropEffect = "move";
          btn.classList.add("drop-target-active");
        });
        btn.addEventListener("dragleave", () => {
          btn.classList.remove("drop-target-active");
        });
        btn.addEventListener("drop", async (ev) => {
          ev.preventDefault();
          btn.classList.remove("drop-target-active");
          const rawId = ev.dataTransfer?.getData("text/plain") || String(draggingPortalDeviceId || "");
          const devId = parseInt(rawId, 10);
          draggingPortalDeviceId = 0;
          if (!devId || !f.id) return;
          let dev = null;
          for (const fld of folders || []) {
            const found = (fld.devices || []).find((x) => x.id === devId);
            if (found) {
              dev = found;
              break;
            }
          }
          if (!dev || dev.folder_id === f.id) return;
          try {
            await api(`/api/account/devices/${devId}/update`, {
              method: "POST",
              body: JSON.stringify({
                folder_id: f.id,
                name: dev.name,
                device_id: dev.device_id,
                password: "",
                keep_password: true,
                notes: dev.notes || "",
              }),
            });
            showPortalAlert(`✓ «${dev.name}» movido a «${f.name}».`, "ok");
            await refresh();
          } catch (err) {
            showPortalAlert(translateError(err.message));
          }
        });
        ownedWrap.append(btn);
        renderFolderTree(f.id, depth + 1, visited);
      }
    };
    renderFolderTree(0, 0);

    // Populate parent folder dropdown in Folder modal
    const folderParentSel = $("folder-parent");
    if (folderParentSel) {
      const prevParent = folderParentSel.value;
      folderParentSel.replaceChildren();
      const rootOpt = document.createElement("option");
      rootOpt.value = "0";
      rootOpt.textContent = "— Nivel principal (Empresa) —";
      folderParentSel.append(rootOpt);
      for (const { folder: f, depth } of flatOwnedOrder) {
        const opt = document.createElement("option");
        opt.value = String(f.id);
        opt.textContent = `${"↳ ".repeat(depth)}${f.name}`;
        folderParentSel.append(opt);
      }
      if (prevParent) folderParentSel.value = prevParent;
    }

    const sharedSec = $("shared-section");
    const sharedWrap = $("shared-folders");
    sharedWrap.replaceChildren();
    sharedSec.classList.toggle("hidden", shared.length === 0);
    for (const f of shared) {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "folder-item" + (selectedFolderId === f.id ? " active" : "");
      btn.innerHTML = `
        <div style="min-width:0;">
          <span class="fname"></span>
          <span class="fsub"></span>
        </div>
        <span class="fcount ${f._online > 0 ? "online" : ""}">${f._online}/${(f.devices || []).length}</span>
      `;
      btn.querySelector(".fname").textContent = f.name;
      btn.querySelector(".fsub").textContent = `de ${f.owner_username} · ${f.permission === "edit" ? "Editar" : "Ver"}`;
      btn.addEventListener("click", () => {
        selectedFolderId = f.id;
        render();
      });
      sharedWrap.append(btn);
    }

    if (selectedFolderId === -1) {
      $("selected-title").textContent = "★ Favoritos";
      $("selected-subtitle").textContent = `${totalFavorites} ${totalFavorites === 1 ? "equipo favorito" : "equipos favoritos"}`;
      $("btn-new-subfolder")?.classList.add("hidden");
      $("btn-batch-script")?.classList.add("hidden");
      $("btn-share-folder").classList.add("hidden");
      $("btn-rename-folder").classList.add("hidden");
      $("btn-delete-folder").classList.add("hidden");
      $("btn-add-device").classList.toggle("hidden", editableFolders.length === 0);
    } else if (!selectedFolder) {
      $("selected-title").textContent = "Todos los equipos";
      $("selected-subtitle").textContent = `${owned.length} propias · ${shared.length} compartidas contigo`;
      $("btn-new-subfolder")?.classList.add("hidden");
      $("btn-batch-script")?.classList.add("hidden");
      $("btn-share-folder").classList.add("hidden");
      $("btn-rename-folder").classList.add("hidden");
      $("btn-delete-folder").classList.add("hidden");
      $("btn-add-device").classList.toggle("hidden", editableFolders.length === 0);
    } else {
      $("selected-title").textContent = selectedFolder.name;
      if (selectedFolder.owned) {
        const sc = (selectedFolder.shares || []).length;
        $("selected-subtitle").textContent = sc
          ? `Empresa propia · Compartida con ${sc} ${sc === 1 ? "técnico" : "técnicos"}`
          : (selectedFolder.parent_id ? "Subcarpeta propia" : "Empresa propia");
      } else {
        $("selected-subtitle").textContent = `Compartida por ${selectedFolder.owner_display_name || selectedFolder.owner_username} · Permiso: ${selectedFolder.permission === "edit" ? "Editar" : "Solo ver y conectar"}`;
      }
      $("btn-new-subfolder")?.classList.toggle("hidden", !selectedFolder.owned);
      $("btn-batch-script")?.classList.toggle("hidden", session?.user?.role === "viewer");
      $("btn-share-folder").classList.toggle("hidden", !selectedFolder.owned);
      $("btn-rename-folder").classList.toggle("hidden", !selectedFolder.owned);
      $("btn-delete-folder").classList.toggle("hidden", !selectedFolder.owned);
      $("btn-add-device").classList.toggle("hidden", !(selectedFolder.owned || selectedFolder.permission === "edit"));
    }

    // Populate folder selector in Add/Edit Device modal (including indented subfolders)
    const devFolderSel = $("dev-folder");
    const prevSelVal = devFolderSel.value;
    devFolderSel.replaceChildren();
    const depthById = new Map(flatOwnedOrder.map(({ folder, depth }) => [folder.id, depth]));
    const orderedEditable = [
      ...flatOwnedOrder.map((x) => x.folder),
      ...shared.filter((f) => f.permission === "edit"),
    ];
    for (const f of orderedEditable) {
      const opt = document.createElement("option");
      opt.value = String(f.id);
      const d = depthById.get(f.id) || 0;
      opt.textContent = f.owned ? `${"↳ ".repeat(d)}${f.name}` : `${f.name} (de ${f.owner_username})`;
      devFolderSel.append(opt);
    }
    if (prevSelVal) devFolderSel.value = prevSelVal;

    // Collect selected folder + all descendant subfolder IDs
    const selectedFolderIds = new Set();
    if (selectedFolderId > 0) {
      const stack = [selectedFolderId];
      while (stack.length) {
        const cur = stack.pop();
        if (selectedFolderIds.has(cur)) continue;
        selectedFolderIds.add(cur);
        for (const child of (childrenMap.get(cur) || [])) stack.push(child.id);
      }
    }

    // Render devices
    const q = searchQuery.trim().toLowerCase();
    const list = $("device-list");
    list.replaceChildren();
    const visibleDevices = [];
    for (const f of folders) {
      if (selectedFolderId > 0 && !selectedFolderIds.has(f.id)) continue;
      const canEdit = f.owned || f.permission === "edit";
      for (const d of f.devices || []) {
        if (selectedFolderId === -1 && !d.is_favorite) continue;
        if (q) {
          const hay = `${d.name} ${d.device_id} ${f.name} ${d.notes || ""}`.toLowerCase();
          if (!hay.includes(q)) continue;
        }
        if (onlineOnly && !d.online) continue;
        visibleDevices.push({ ...d, folder_name: f.name, canEdit });
      }
    }
    visibleDevices.sort((a, b) => (b.is_favorite ? 1 : 0) - (a.is_favorite ? 1 : 0));
    list.classList.toggle("grid-view", gridMode);

    if (!visibleDevices.length) {
      const empty = document.createElement("div");
      empty.className = "empty-state";
      empty.textContent = editableFolders.length
        ? "No hay equipos en esta vista. Usa «+ Agregar equipo» para guardar un equipo."
        : "Crea tu primera empresa o carpeta en el panel izquierdo para comenzar.";
      list.append(empty);
      return;
    }

    // Build action buttons helper shared between exact List table and exact Grid cards
    function buildDeviceActions(d, compactList) {
      const actions = document.createElement("div");
      actions.className = "dev-actions";
      const isViewer = session?.user?.role === "viewer";

      // Primary action: Conectar (online) OR Encender WOL (offline with MAC & WOL enabled)
      const canWol = showWol && !isViewer && !d.online && d.telemetry && d.telemetry.mac_address;
      if (canWol) {
        const wolBtn = document.createElement("button");
        wolBtn.type = "button";
        wolBtn.className = "btn sm wol-primary-btn";
        wolBtn.innerHTML = `${SVG.zap}<span>Encender</span>`;
        wolBtn.title = `Despertar por Wake-on-LAN (MAC ${d.telemetry.mac_address})`;
        wolBtn.addEventListener("click", async () => {
          wolBtn.disabled = true;
          try {
            const res = await api(`/api/account/devices/${d.device_id}/wol`, { method: "POST", body: "{}" });
            showPortalAlert(
              `✓ Paquete Wake-on-LAN enviado a ${res.mac_address} usando como puente el equipo en línea «${res.bridge_device_name}».`,
              "ok"
            );
          } catch (err) {
            showPortalAlert(
              err.message === "no_online_lan_bridge"
                ? "No hay ningún otro equipo en línea en esta misma empresa para actuar como puente Wake-on-LAN."
                : translateError(err.message)
            );
          } finally {
            wolBtn.disabled = false;
          }
        });
        actions.append(wolBtn);
      } else {
        const connBtn = document.createElement("button");
        connBtn.type = "button";
        connBtn.className = "btn primary sm";
        connBtn.innerHTML = isViewer ? `${SVG.eye}<span>Solo ver</span>` : `${SVG.monitor}<span>Conectar</span>`;
        connBtn.addEventListener("click", () =>
          openWebConnection(d.device_id, d.password, d.name, { viewOnly: isViewer, folderName: d.folder_name })
        );
        actions.append(connBtn);
      }

      if (!isViewer && !compactList) {
        const viewBtn = document.createElement("button");
        viewBtn.type = "button";
        viewBtn.className = "btn sm icon-only";
        viewBtn.innerHTML = SVG.eye;
        viewBtn.title = "Conectar en modo Solo ver (sin mouse ni teclado)";
        viewBtn.addEventListener("click", () =>
          openWebConnection(d.device_id, d.password, d.name, { viewOnly: true, folderName: d.folder_name })
        );
        actions.append(viewBtn);
      }

      const diagBtn = document.createElement("button");
      diagBtn.type = "button";
      diagBtn.className = "btn sm icon-only";
      diagBtn.innerHTML = SVG.terminal;
      diagBtn.title = "Diagnóstico rápido, consola remota y biblioteca de scripts";
      diagBtn.addEventListener("click", () => openDiagnosticsModal(d.device_id, d.name));
      actions.append(diagBtn);

      if (!isViewer) {
        const filesBtn = document.createElement("button");
        filesBtn.type = "button";
        filesBtn.className = "btn sm icon-only";
        filesBtn.innerHTML = SVG.folder;
        filesBtn.title = "Explorador de archivos en segundo plano";
        filesBtn.addEventListener("click", () => openFilesModal(d.device_id, d.name));
        actions.append(filesBtn);
      }

      const chatBtn = document.createElement("button");
      chatBtn.type = "button";
      chatBtn.className = "btn sm icon-only";
      chatBtn.innerHTML = SVG.chat;
      chatBtn.title = "Chat previo con historial de 15 días";
      chatBtn.addEventListener("click", () => openPreChatModal(d.device_id, d.name));
      actions.append(chatBtn);

      if (!isViewer && compactList) {
        const callBtn = document.createElement("button");
        callBtn.type = "button";
        callBtn.className = "btn sm icon-only";
        callBtn.innerHTML = SVG.video;
        callBtn.title = "Iniciar videollamada HD de soporte";
        callBtn.addEventListener("click", async () => {
          const room = `tb_${String(d.device_id).replace(/\D/g, "")}_${Date.now().toString(36)}`;
          const techName = session?.user?.display_name || session?.user?.username || "Técnico";
          const callUrl = `${location.origin}/call/?room=${encodeURIComponent(room)}&mode=video&name=${encodeURIComponent(techName)}`;
          const inviteUrl = `${location.origin}/call/?room=${encodeURIComponent(room)}&mode=video&name=${encodeURIComponent(d.name || "Cliente")}`;
          window.open(callUrl, `torobyte_call_${room}`, "width=1020,height=700,resizable=yes");
          try {
            await api(`/api/account/devices/${d.device_id}/command`, {
              method: "POST",
              body: JSON.stringify({ command_type: "open_call", command_arg: inviteUrl })
            });
          } catch (_) {}
          try {
            await api("/api/account/chat/send", {
              method: "POST",
              body: JSON.stringify({
                sender_id: "000000000",
                recipient_id: String(d.device_id).replace(/\D/g, ""),
                sender_name: techName,
                text: `📞 Invitación a videollamada HD de soporte: ${inviteUrl}`
              })
            });
          } catch (_) {}
        });
        actions.append(callBtn);
      }

      if (d.canEdit && !isViewer) {
        const editBtn = document.createElement("button");
        editBtn.type = "button";
        editBtn.className = "btn sm icon-only";
        editBtn.innerHTML = SVG.edit;
        editBtn.title = "Editar equipo";
        editBtn.addEventListener("click", () => openEditDeviceModal(d));

        const delBtn = document.createElement("button");
        delBtn.type = "button";
        delBtn.className = "btn danger-outline sm icon-only";
        delBtn.innerHTML = SVG.trash;
        delBtn.title = "Eliminar equipo";
        delBtn.addEventListener("click", async () => {
          if (!window.confirm(`¿Eliminar el equipo «${d.name}»?`)) return;
          try {
            await api(`/api/account/devices/${d.id}/delete`, { method: "POST", body: "{}" });
            await refresh();
          } catch (e) {
            showPortalAlert(translateError(e.message));
          }
        });
        actions.append(editBtn, delBtn);
      }
      return actions;
    }

    function bindFavToggle(btn, d) {
      btn.addEventListener("click", async () => {
        const nextFav = !d.is_favorite;
        for (const ff of folders) {
          for (const dd of ff.devices || []) {
            if (dd.id === d.id) dd.is_favorite = nextFav;
          }
        }
        render();
        try {
          await api(`/api/account/devices/${d.id}/favorite`, {
            method: "POST",
            body: JSON.stringify({ is_favorite: nextFav }),
          });
        } catch (_) {}
      });
    }

    function attachDeviceDrag(el, d) {
      if (!d.canEdit) return;
      el.draggable = true;
      el.title = "Arrastra este equipo a una empresa/carpeta del menú izquierdo";
      el.addEventListener("dragstart", (ev) => {
        draggingPortalDeviceId = d.id;
        el.classList.add("is-dragging");
        if (ev.dataTransfer) {
          ev.dataTransfer.effectAllowed = "move";
          ev.dataTransfer.setData("text/plain", String(d.id));
        }
      });
      el.addEventListener("dragend", () => {
        draggingPortalDeviceId = 0;
        el.classList.remove("is-dragging");
        document.querySelectorAll(".drop-target-active").forEach((n) => n.classList.remove("drop-target-active"));
      });
    }

    if (!gridMode) {
      // EXACT LIST VIEW (Table matching user mockup)
      const wrap = document.createElement("div");
      wrap.className = "tb-list-table-wrap";
      const table = document.createElement("table");
      table.className = "tb-list-table";
      table.innerHTML = `
        <thead>
          <tr>
            <th style="width:36px;text-align:center;">★</th>
            <th>Equipo</th>
            <th>Empresa</th>
            <th>ID</th>
            <th>Estado</th>
            <th>Sistema / Versión</th>
            <th>Recursos</th>
            <th style="text-align:right;">Acciones</th>
          </tr>
        </thead>
        <tbody></tbody>
      `;
      const tbody = table.querySelector("tbody");
      for (const d of visibleDevices) {
        const tel = d.telemetry || null;
        const osRaw = String(tel?.os_name || "").toLowerCase();
        const osCls = osRaw.includes("win") ? "win" : (osRaw.includes("mac") || osRaw.includes("darwin") ? "mac" : "lin");
        const osLabel = tel?.os_name || "Equipo";
        const cleanVer = tel?.app_version ? `v${String(tel.app_version).replace(/^v+/i, "")}` : "—";
        const cpuPct = tel ? Math.round(tel.cpu_percent || 0) : null;
        const ramPct = tel && tel.ram_total_mb > 0 ? Math.round((tel.ram_used_mb / tel.ram_total_mb) * 100) : null;
        const diskPct = tel && tel.disk_total_gb > 0 ? Math.round((tel.disk_used_gb / tel.disk_total_gb) * 100) : null;

        const tr = document.createElement("tr");
        attachDeviceDrag(tr, d);
        tr.innerHTML = `
          <td style="text-align:center;">
            <button type="button" class="fav-star-btn" title="${d.is_favorite ? "Quitar de favoritos" : "Agregar a favoritos"}" style="background:none;border:none;cursor:pointer;color:${d.is_favorite ? "#f59e0b" : "#cbd5e1"};">${d.is_favorite ? SVG.starFill : SVG.star}</button>
          </td>
          <td>
            <div class="tbl-dev-cell">
              <span class="tbl-os-ic ${osCls}">${osIconFor(osLabel)}</span>
              <strong class="d-name"></strong>
            </div>
          </td>
          <td><span class="tbl-company-pill"></span></td>
          <td class="tbl-id-cell">${formatId(d.device_id)}</td>
          <td><span class="tbl-status ${d.online ? "online" : "offline"}"><span class="sdot"></span>${d.online ? "En línea" : "Desconectado"}</span></td>
          <td>
            <div class="tbl-sys-cell">
              <span class="tbl-os-mini ${osCls}">${osIconFor(osLabel)}</span>
              <strong>${osLabel}</strong>
              <span class="tbl-ver">${cleanVer}</span>
            </div>
          </td>
          <td>
            <div class="tbl-res-pills">
              ${cpuPct !== null ? `<span class="res-chip">${SVG.cpu}<span>CPU <b>${cpuPct}%</b></span></span>` : ""}
              ${ramPct !== null ? `<span class="res-chip">${SVG.ram}<span>RAM <b>${ramPct}%</b></span></span>` : ""}
              ${diskPct !== null ? `<span class="res-chip">${SVG.disk}<span>D <b>${diskPct}%</b></span></span>` : ""}
              ${cpuPct === null && ramPct === null && diskPct === null ? `<span style="color:var(--muted);font-size:12px;">Sin telemetría</span>` : ""}
            </div>
          </td>
          <td class="tbl-act-cell"></td>
        `;
        tr.querySelector(".d-name").textContent = d.name;
        tr.querySelector(".tbl-company-pill").textContent = d.folder_name;
        bindFavToggle(tr.querySelector(".fav-star-btn"), d);
        tr.querySelector(".tbl-act-cell").append(buildDeviceActions(d, true));
        tbody.append(tr);
      }
      wrap.append(table);
      list.append(wrap);
    } else {
      // EXACT GRID VIEW (2-column rich cards with colored resource progress bars matching mockup)
      const grid = document.createElement("div");
      grid.className = "tb-grid-cards";
      for (const d of visibleDevices) {
        const tel = d.telemetry || null;
        const osRaw = String(tel?.os_name || "").toLowerCase();
        const osCls = osRaw.includes("win") ? "win" : (osRaw.includes("mac") || osRaw.includes("darwin") ? "mac" : "lin");
        const osLabel = tel?.os_name || "Equipo";
        const cleanVer = tel?.app_version ? `v${String(tel.app_version).replace(/^v+/i, "")}` : "—";
        const cpuPct = tel ? Math.max(0, Math.min(100, Math.round(tel.cpu_percent || 0))) : 0;
        const ramPct = tel && tel.ram_total_mb > 0 ? Math.max(0, Math.min(100, Math.round((tel.ram_used_mb / tel.ram_total_mb) * 100))) : 0;
        const diskPct = tel && tel.disk_total_gb > 0 ? Math.max(0, Math.min(100, Math.round((tel.disk_used_gb / tel.disk_total_gb) * 100))) : 0;

        const card = document.createElement("div");
        card.className = "tb-gcard" + (d.online ? " is-online-card" : "");
        attachDeviceDrag(card, d);
        card.innerHTML = `
          <div class="tb-gcard-head">
            <div class="tb-gcard-idrow">
              <button type="button" class="fav-star-btn" style="background:none;border:none;cursor:pointer;color:${d.is_favorite ? "#f59e0b" : "#cbd5e1"};">${d.is_favorite ? SVG.starFill : SVG.star}</button>
              <span class="tb-gcard-osbig ${osCls}">${osIconFor(osLabel)}</span>
              <div style="min-width:0;">
                <div class="tb-gcard-title-line">
                  <strong class="d-name"></strong>
                  <span class="tbl-company-pill"></span>
                </div>
                <div class="tb-gcard-sub">
                  <span>ID: ${formatId(d.device_id)}</span>
                  <button type="button" class="tb-copy-id-mini" title="Copiar ID">📋</button>
                </div>
              </div>
            </div>
            <span class="tb-gcard-status ${d.online ? "online" : "offline"}"><span class="sdot"></span>${d.online ? "En línea" : "Desconectado"}</span>
          </div>

          <div class="tb-gcard-metrics">
            <div class="tb-metric-box">
              <div class="tb-metric-top">${SVG.cpu}<span>CPU <b>${tel ? cpuPct + "%" : "—"}</b></span></div>
              <div class="tb-bar-track"><div class="tb-bar-fill cpu" style="width:${tel ? cpuPct : 0}%;"></div></div>
            </div>
            <div class="tb-metric-box">
              <div class="tb-metric-top">${SVG.ram}<span>RAM <b>${tel && tel.ram_total_mb > 0 ? ramPct + "%" : "—"}</b></span></div>
              <div class="tb-bar-track"><div class="tb-bar-fill ram" style="width:${tel && tel.ram_total_mb > 0 ? ramPct : 0}%;"></div></div>
            </div>
            <div class="tb-metric-box">
              <div class="tb-metric-top">${SVG.disk}<span>Disco <b>${tel && tel.disk_total_gb > 0 ? diskPct + "%" : "—"}</b></span></div>
              <div class="tb-bar-track"><div class="tb-bar-fill disk" style="width:${tel && tel.disk_total_gb > 0 ? diskPct : 0}%;"></div></div>
            </div>
          </div>

          <div class="tb-gcard-foot">
            <div class="tb-gcard-sys">
              <span class="tbl-os-mini ${osCls}">${osIconFor(osLabel)}</span>
              <strong>${osLabel}</strong>
              <span class="tbl-ver-pill">${cleanVer}</span>
            </div>
            <div class="tb-gcard-acts"></div>
          </div>
        `;
        card.querySelector(".d-name").textContent = d.name;
        card.querySelector(".tbl-company-pill").textContent = d.folder_name;
        bindFavToggle(card.querySelector(".fav-star-btn"), d);
        card.querySelector(".tb-copy-id-mini").addEventListener("click", () => {
          navigator.clipboard?.writeText(String(d.device_id)).catch(() => {});
        });
        card.querySelector(".tb-gcard-acts").append(buildDeviceActions(d, false));
        grid.append(card);
      }
      list.append(grid);
    }

    if (shareFolderId > 0 && !$("modal-share").classList.contains("hidden")) {
      renderShareModal();
    }
  }

  function renderShareModal() {
    const folder = folders.find((f) => f.id === shareFolderId);
    if (!folder) {
      $("modal-share").classList.add("hidden");
      return;
    }
    $("modal-share-title").textContent = `Compartir empresa: ${folder.name}`;

    const chips = $("share-tech-chips");
    chips.replaceChildren();
    for (const t of technicians) {
      const chip = document.createElement("button");
      chip.type = "button";
      chip.className = "tech-chip";
      chip.textContent = `${t.display_name || t.username} (@${t.username})`;
      chip.addEventListener("click", () => {
        $("share-username").value = t.username;
      });
      chips.append(chip);
    }

    const list = $("share-list");
    list.replaceChildren();
    const shares = folder.shares || [];
    if (!shares.length) {
      const p = document.createElement("p");
      p.style.cssText = "font-size:12px;color:#94a3b8;";
      p.textContent = "Esta empresa aún no está compartida con otros técnicos.";
      list.append(p);
      return;
    }
    for (const sh of shares) {
      const row = document.createElement("div");
      row.className = "share-row";
      const info = document.createElement("div");
      info.innerHTML = `<strong></strong><div style="font-size:11px;color:#64748b;">${sh.permission === "edit" ? "Puede ver, conectar y editar" : "Puede ver y conectar"}</div>`;
      info.querySelector("strong").textContent = `${sh.display_name || sh.username} (@${sh.username})`;
      const rm = document.createElement("button");
      rm.type = "button";
      rm.className = "btn danger sm";
      rm.textContent = "Quitar";
      rm.addEventListener("click", async () => {
        try {
          await api(`/api/account/folders/${folder.id}/shares/${sh.user_id}/delete`, { method: "POST", body: "{}" });
          await refresh();
        } catch (e) {
          showPortalAlert(translateError(e.message));
        }
      });
      row.append(info, rm);
      list.append(row);
    }
  }

  function openEditDeviceModal(d) {
    $("modal-device-title").textContent = "Editar equipo";
    $("dev-id").value = String(d.id);
    $("dev-had-pw").value = d.has_password ? "1" : "0";
    $("dev-folder").value = String(d.folder_id);
    $("dev-name").value = d.name;
    $("dev-device-id").value = formatId(d.device_id);
    $("dev-password").value = "";
    $("dev-pw-label").textContent = d.has_password
      ? "Contraseña de acceso (dejar vacío para mantener la guardada)"
      : "Contraseña de acceso (opcional, 6–32 caracteres)";
    $("dev-notes").value = d.notes || "";
    if ($("dev-win-user")) $("dev-win-user").value = d.win_username || "";
    if ($("dev-win-pass")) $("dev-win-pass").value = "";
    if ($("dev-had-win-pw")) $("dev-had-win-pw").value = d.has_win_password ? "1" : "0";
    if ($("dev-win-pw-label")) {
      $("dev-win-pw-label").textContent = d.has_win_password
        ? "Contraseña Windows (vacío = mantener)"
        : "Contraseña Windows";
    }
    if ($("dev-win-auto")) $("dev-win-auto").checked = !!d.win_auto_unlock;
    $("modal-device").classList.remove("hidden");
  }

  async function refresh() {
    if (!session) return;
    $("btn-refresh").disabled = true;
    showPortalAlert("");
    try {
      const [ab, users] = await Promise.all([
        api("/api/account/addressbook"),
        api("/api/account/users").catch(() => ({ users: [] })),
      ]);
      if (ab.user) {
        session.user = ab.user;
        saveStoredSession(session);
        showPortal();
      }
      folders = ab.folders || [];
      if (typeof ab.show_wol === "boolean") {
        showWol = ab.show_wol;
        const wolChk = $("toggle-show-wol");
        if (wolChk) wolChk.checked = showWol;
      }
      technicians = users.users || [];
      render();
    } catch (e) {
      if (e.message !== "unauthorized") showPortalAlert(translateError(e.message));
    } finally {
      $("btn-refresh").disabled = false;
    }
  }

  // Event bindings
  $("toggle-show-wol")?.addEventListener("change", async (e) => {
    showWol = Boolean(e.target.checked);
    render();
    try {
      await api("/api/account/preferences", {
        method: "POST",
        body: JSON.stringify({ show_wol: showWol }),
      });
      showPortalAlert(
        showWol
          ? "✓ Botón Wake-on-LAN activado (visible en Web y aplicaciones de escritorio)."
          : "✓ Botón Wake-on-LAN oculto (aplicado en Web y aplicaciones de escritorio).",
        "ok"
      );
    } catch (err) {
      showPortalAlert(translateError(err.message));
    }
  });
  let portalPreauthToken = "";
  let portalTurnstileEnabled = false;
  let portalTurnstileWidgetId = null;
  let portalTurnstileToken = "";

  function setupOtpBoxes(rowId, onComplete) {
    const row = $(rowId);
    if (!row) return;
    const boxes = Array.from(row.querySelectorAll(".tb-otp-box"));
    boxes.forEach((box, idx) => {
      box.addEventListener("input", () => {
        const clean = box.value.replace(/\D/g, "");
        if (clean.length > 1) {
          clean.slice(0, 6).split("").forEach((ch, k) => {
            if (boxes[k]) boxes[k].value = ch;
          });
          const next = boxes[Math.min(clean.length, 5)];
          if (next) next.focus();
        } else {
          box.value = clean;
          if (clean && boxes[idx + 1]) boxes[idx + 1].focus();
        }
        const full = boxes.map((b) => b.value).join("");
        if (full.length === 6 && onComplete) onComplete(full);
      });
      box.addEventListener("keydown", (ev) => {
        if (ev.key === "Backspace" && !box.value && boxes[idx - 1]) {
          boxes[idx - 1].value = "";
          boxes[idx - 1].focus();
        }
      });
      box.addEventListener("paste", (ev) => {
        const txt = (ev.clipboardData || window.clipboardData)?.getData("text") || "";
        const digits = txt.replace(/\D/g, "").slice(0, 6);
        if (digits.length > 0) {
          ev.preventDefault();
          digits.split("").forEach((ch, k) => { if (boxes[k]) boxes[k].value = ch; });
          const next = boxes[Math.min(digits.length, 5)];
          if (next) next.focus();
          if (digits.length === 6 && onComplete) onComplete(digits);
        }
      });
    });
  }
  function getPortalOtpCode() {
    return Array.from(document.querySelectorAll("#portal-otp-row .tb-otp-box")).map((b) => b.value).join("");
  }
  function clearPortalOtpBoxes() {
    document.querySelectorAll("#portal-otp-row .tb-otp-box").forEach((b) => { b.value = ""; });
  }
  function resetPortalLoginSlider() {
    portalPreauthToken = "";
    clearPortalOtpBoxes();
    $("login-slider-track")?.classList.remove("step-2");
    $("login-2fa-error")?.classList.add("hidden");
    $("login-error")?.classList.add("hidden");
    if (window.turnstile && portalTurnstileWidgetId !== null) {
      try { window.turnstile.reset(portalTurnstileWidgetId); } catch (_) {}
      portalTurnstileToken = "";
    }
  }
  setupOtpBoxes("portal-otp-row", () => {
    $("login-2fa-form")?.requestSubmit();
  });
  $("login-2fa-back")?.addEventListener("click", () => {
    resetPortalLoginSlider();
    $("login-username")?.focus();
  });

  $("login-form")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    $("login-submit").disabled = true;
    $("login-error").classList.add("hidden");
    try {
      if (portalTurnstileEnabled && !portalTurnstileToken) {
        throw new Error("Por favor completa la verificación de seguridad (Cloudflare Turnstile).");
      }
      const payload = {
        username: $("login-username").value.trim(),
        password: $("login-password").value,
        source: "web",
      };
      if (portalTurnstileToken) payload.turnstile_token = portalTurnstileToken;
      const data = await api("/api/account/login", {
        method: "POST",
        body: JSON.stringify(payload),
      });
      $("login-password").value = "";
      resetPortalLoginSlider();
      saveStoredSession({ token: data.token, user: data.user });
      showPortal();
      await refresh();
    } catch (err) {
      if (err.data?.requires_2fa || err.message === "2fa_required") {
        portalPreauthToken = err.data?.preauth_token || "";
        clearPortalOtpBoxes();
        $("login-2fa-error")?.classList.add("hidden");
        $("login-slider-track")?.classList.add("step-2");
        setTimeout(() => {
          document.querySelector("#portal-otp-row .tb-otp-box")?.focus();
        }, 360);
      } else {
        if (window.turnstile && portalTurnstileWidgetId !== null) {
          try { window.turnstile.reset(portalTurnstileWidgetId); } catch (_) {}
          portalTurnstileToken = "";
        }
        $("login-error").textContent =
          err.message === "turnstile_failed"
            ? "La verificación de seguridad (Turnstile) falló. Intenta nuevamente."
            : translateError(err.message);
        $("login-error").classList.remove("hidden");
      }
    } finally {
      $("login-submit").disabled = false;
    }
  });

  $("login-2fa-form")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    const code = getPortalOtpCode();
    if (code.length !== 6) {
      $("login-2fa-error").textContent = "Ingresa los 6 dígitos del código 2FA.";
      $("login-2fa-error").classList.remove("hidden");
      return;
    }
    $("login-2fa-submit").disabled = true;
    $("login-2fa-error").classList.add("hidden");
    try {
      const data = await api("/api/account/login", {
        method: "POST",
        body: JSON.stringify({
          preauth_token: portalPreauthToken,
          totp_code: code,
        }),
      });
      $("login-password").value = "";
      resetPortalLoginSlider();
      saveStoredSession({ token: data.token, user: data.user });
      showPortal();
      await refresh();
    } catch (err) {
      if (err.message === "preauth_expired") {
        resetPortalLoginSlider();
        $("login-error").textContent = "La sesión de verificación expiró. Vuelve a iniciar sesión.";
        $("login-error").classList.remove("hidden");
      } else {
        $("login-2fa-error").textContent =
          err.message === "invalid_2fa_code" ? "Código 2FA incorrecto. Verifica e intenta de nuevo." : translateError(err.message);
        $("login-2fa-error").classList.remove("hidden");
        clearPortalOtpBoxes();
        document.querySelector("#portal-otp-row .tb-otp-box")?.focus();
      }
    } finally {
      $("login-2fa-submit").disabled = false;
    }
  });

  $("btn-logout").addEventListener("click", async () => {
    if (session) {
      api("/api/account/logout", { method: "POST", body: "{}" }).catch(() => {});
    }
    saveStoredSession(null);
    folders = [];
    selectedFolderId = 0;
    showLogin("");
  });

  let activePortalPage = "page-devices";
  function showPortalPage(pageId) {
    activePortalPage = pageId;
    const pages = ["page-devices", "modal-sr", "page-diag-catalog", "modal-reports", "modal-portal-settings", "page-profile"];
    for (const id of pages) {
      $(id)?.classList.toggle("hidden", id !== pageId);
    }
    const navMap = {
      "modal-sr": "nav-sr",
      "page-diag-catalog": "nav-diag-catalog",
      "modal-reports": "nav-reports",
      "modal-portal-settings": "nav-settings",
      "page-profile": "nav-profile",
    };
    ["nav-sr", "nav-diag-catalog", "nav-reports", "nav-settings", "nav-profile"].forEach((nid) => {
      $(nid)?.classList.toggle("active", navMap[pageId] === nid);
    });
    if (pageId !== "page-devices") {
      $("folder-all")?.classList.remove("active");
      $("folder-favorites")?.classList.remove("active");
      document.querySelectorAll("#owned-folders .folder-item, #shared-folders .folder-item").forEach((el) => el.classList.remove("active"));
    }
    const titles = {
      "page-devices": "Equipos y favoritos",
      "modal-sr": "Soporte Rápido — Diseñar y distribuir",
      "page-diag-catalog": "Centro de Diagnóstico Sincronizado",
      "modal-reports": "Reportes de Horas y Sesiones",
      "modal-portal-settings": "Configuración sincronizada",
      "page-profile": "Mi Perfil y Seguridad",
    };
    if ($("portal-brand-title")) $("portal-brand-title").textContent = titles[pageId] || "Equipos y favoritos";
    document.body.classList.remove("portal-sidebar-mobile-open");
  }

  function openProfilePage() {
    const u = session?.user || {};
    if ($("prof-username")) $("prof-username").value = u.username || "";
    if ($("prof-display-name")) $("prof-display-name").value = u.display_name || "";
    if ($("prof-company-name")) $("prof-company-name").value = u.company_name || "";
    if ($("prof-plan")) $("prof-plan").textContent = u.plan_name || "Pro";
    if ($("prof-role")) $("prof-role").textContent = u.role || "Técnico";
    if ($("prof-2fa-status")) {
      $("prof-2fa-status").textContent = u.totp_enabled
        ? "✓ Verificación en dos pasos (2FA) ACTIVA en tu cuenta."
        : "Protege tu cuenta con Google Authenticator o Authy.";
    }
    if ($("prof-info-alert")) $("prof-info-alert").className = "alert hidden";
    if ($("prof-pw-alert")) $("prof-pw-alert").className = "alert hidden";
    showPortalPage("page-profile");
  }

  $("nav-profile")?.addEventListener("click", openProfilePage);
  $("top-user-pill")?.addEventListener("click", openProfilePage);

  $("form-profile-info")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    const al = $("prof-info-alert");
    al.className = "alert hidden";
    try {
      const disp = $("prof-display-name").value.trim();
      const comp = $("prof-company-name").value.trim();
      const res = await api("/api/account/profile", {
        method: "POST",
        body: JSON.stringify({ display_name: disp, company_name: comp }),
      });
      if (session && session.user) {
        session.user.display_name = res.display_name || disp;
        session.user.company_name = res.company_name || comp;
        saveSession(session);
        $("user-label").textContent = `${session.user.display_name || session.user.username} (@${session.user.username})`;
      }
      al.textContent = "✓ Perfil actualizado correctamente.";
      al.className = "alert ok";
    } catch (err) {
      al.textContent = translateError(err.message);
      al.className = "alert error";
    }
  });

  $("form-profile-pw")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    const al = $("prof-pw-alert");
    al.className = "alert hidden";
    const cur = $("prof-pw-current").value;
    const nw = $("prof-pw-new").value;
    const cf = $("prof-pw-confirm").value;
    if (nw !== cf) {
      al.textContent = "Las contraseñas nuevas no coinciden.";
      al.className = "alert error";
      return;
    }
    try {
      await api("/api/account/change-password", {
        method: "POST",
        body: JSON.stringify({ current_password: cur, new_password: nw }),
      });
      $("form-profile-pw").reset();
      al.textContent = "✓ Contraseña actualizada correctamente.";
      al.className = "alert ok";
    } catch (err) {
      al.textContent = translateError(err.message);
      al.className = "alert error";
    }
  });

  $("btn-refresh").addEventListener("click", refresh);
  $("folder-all").addEventListener("click", () => {
    selectedFolderId = 0;
    showPortalPage("page-devices");
    render();
  });
  if ($("folder-favorites")) {
    $("folder-favorites").addEventListener("click", () => {
      selectedFolderId = -1;
      showPortalPage("page-devices");
      render();
    });
  }
  $("nav-sr")?.addEventListener("click", () => openSrModal());
  $("nav-reports")?.addEventListener("click", () => {
    showPortalPage("modal-reports");
    loadPortalReports();
  });
  $("nav-settings")?.addEventListener("click", () => {
    showPortalPage("modal-portal-settings");
    loadPortalSettings();
  });
  $("search-input").addEventListener("input", (e) => {
    searchQuery = e.target.value;
    render();
  });

  $("quick-connect-form").addEventListener("submit", (e) => {
    e.preventDefault();
    openWebConnection($("qc-id").value, $("qc-pw").value, formatId($("qc-id").value));
  });

  $("btn-new-folder").addEventListener("click", () => {
    $("modal-folder-title").textContent = "Nueva empresa / carpeta";
    $("folder-id").value = "0";
    if ($("folder-parent")) $("folder-parent").value = "0";
    $("folder-name").value = "";
    $("modal-folder").classList.remove("hidden");
    $("folder-name").focus();
  });

  $("btn-new-subfolder")?.addEventListener("click", () => {
    const parent = folders.find((x) => x.id === selectedFolderId && x.owned);
    $("modal-folder-title").textContent = parent ? `Nueva subcarpeta en «${parent.name}»` : "Nueva subcarpeta";
    $("folder-id").value = "0";
    if ($("folder-parent")) $("folder-parent").value = parent ? String(parent.id) : "0";
    $("folder-name").value = "";
    $("modal-folder").classList.remove("hidden");
    $("folder-name").focus();
  });

  $("btn-rename-folder").addEventListener("click", () => {
    const f = folders.find((x) => x.id === selectedFolderId);
    if (!f) return;
    $("modal-folder-title").textContent = "Editar carpeta / empresa";
    $("folder-id").value = String(f.id);
    if ($("folder-parent")) $("folder-parent").value = String(f.parent_id || 0);
    $("folder-name").value = f.name;
    $("modal-folder").classList.remove("hidden");
    $("folder-name").focus();
  });

  $("btn-delete-folder").addEventListener("click", async () => {
    const f = folders.find((x) => x.id === selectedFolderId);
    if (!f) return;
    if (!window.confirm(`¿Eliminar la carpeta «${f.name}» junto con todos sus equipos?`)) return;
    try {
      await api(`/api/account/folders/${f.id}/delete`, { method: "POST", body: "{}" });
      selectedFolderId = 0;
      await refresh();
    } catch (e) {
      showPortalAlert(translateError(e.message));
    }
  });

  $("form-folder").addEventListener("submit", async (e) => {
    e.preventDefault();
    const id = Number($("folder-id").value) || 0;
    const parent_id = Number($("folder-parent")?.value) || 0;
    const name = $("folder-name").value.trim();
    try {
      if (id === 0) {
        const res = await api("/api/account/folders", { method: "POST", body: JSON.stringify({ name, parent_id }) });
        if (res.id) selectedFolderId = res.id;
      } else {
        await api(`/api/account/folders/${id}`, { method: "PUT", body: JSON.stringify({ name, parent_id }) });
      }
      $("modal-folder").classList.add("hidden");
      await refresh();
    } catch (err) {
      showPortalAlert(translateError(err.message));
    }
  });

  $("btn-add-device").addEventListener("click", () => {
    $("modal-device-title").textContent = "Agregar equipo";
    $("dev-id").value = "0";
    $("dev-had-pw").value = "0";
    if (selectedFolderId > 0) $("dev-folder").value = String(selectedFolderId);
    $("dev-name").value = "";
    $("dev-device-id").value = "";
    $("dev-password").value = "";
    $("dev-pw-label").textContent = "Contraseña de acceso (opcional, 6–32 caracteres)";
    $("dev-notes").value = "";
    if ($("dev-win-user")) $("dev-win-user").value = "";
    if ($("dev-win-pass")) $("dev-win-pass").value = "";
    if ($("dev-had-win-pw")) $("dev-had-win-pw").value = "0";
    if ($("dev-win-pw-label")) $("dev-win-pw-label").textContent = "Contraseña Windows";
    if ($("dev-win-auto")) $("dev-win-auto").checked = false;
    $("modal-device").classList.remove("hidden");
    $("dev-name").focus();
  });

  $("form-device").addEventListener("submit", async (e) => {
    e.preventDefault();
    const rowId = Number($("dev-id").value) || 0;
    const folderId = Number($("dev-folder").value);
    const pw = $("dev-password").value;
    const hadPw = $("dev-had-pw").value === "1";
    const winPw = $("dev-win-pass") ? $("dev-win-pass").value : "";
    const hadWinPw = $("dev-had-win-pw") && $("dev-had-win-pw").value === "1";
    const payload = {
      folder_id: folderId,
      name: $("dev-name").value.trim(),
      device_id: $("dev-device-id").value.trim(),
      password: pw,
      keep_password: rowId > 0 && pw === "" && hadPw,
      notes: $("dev-notes").value.trim(),
      win_username: $("dev-win-user") ? $("dev-win-user").value.trim() : "",
      win_password: winPw,
      keep_win_password: rowId > 0 && winPw === "" && hadWinPw,
      win_auto_unlock: $("dev-win-auto") ? $("dev-win-auto").checked : false,
    };
    const normId = payload.device_id.replace(/\D/g, "");
    if (normId.length === 9) {
      for (const f of folders || []) {
        for (const d of f.devices || []) {
          if (d.id !== rowId && String(d.device_id || "").replace(/\D/g, "") === normId) {
            showPortalAlert(`Ya existe un equipo con el ID ${formatId(normId)} («${d.name}» en ${f.name}). No se permiten duplicados.`);
            return;
          }
        }
      }
    }
    try {
      if (rowId === 0) {
        await api("/api/account/devices", { method: "POST", body: JSON.stringify(payload) });
      } else {
        await api(`/api/account/devices/${rowId}/update`, { method: "POST", body: JSON.stringify(payload) });
      }
      $("modal-device").classList.add("hidden");
      await refresh();
    } catch (err) {
      showPortalAlert(translateError(err.message));
    }
  });

  $("btn-share-folder").addEventListener("click", () => {
    shareFolderId = selectedFolderId;
    $("share-username").value = "";
    $("share-perm").value = "view";
    renderShareModal();
    $("modal-share").classList.remove("hidden");
  });

  $("form-share").addEventListener("submit", async (e) => {
    e.preventDefault();
    try {
      await api(`/api/account/folders/${shareFolderId}/shares`, {
        method: "POST",
        body: JSON.stringify({
          username: $("share-username").value.trim(),
          permission: $("share-perm").value,
        }),
      });
      $("share-username").value = "";
      await refresh();
    } catch (err) {
      showPortalAlert(translateError(err.message));
    }
  });

  $("btn-change-pw")?.addEventListener("click", () => {
    $("form-password")?.reset();
    $("pw-alert")?.classList.add("hidden");
    $("modal-password")?.classList.remove("hidden");
  });

  $("form-password")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    const alertEl = $("pw-alert");
    alertEl.className = "alert hidden";
    const cur = $("pw-current").value;
    const nw = $("pw-new").value;
    const cf = $("pw-confirm").value;
    if (nw !== cf) {
      alertEl.textContent = "Las contraseñas nuevas no coinciden.";
      alertEl.className = "alert error";
      return;
    }
    try {
      await api("/api/account/change-password", {
        method: "POST",
        body: JSON.stringify({ current_password: cur, new_password: nw }),
      });
      $("form-password").reset();
      alertEl.textContent = "Contraseña actualizada correctamente.";
      alertEl.className = "alert ok";
    } catch (err) {
      alertEl.textContent = translateError(err.message);
      alertEl.className = "alert error";
    }
  });

  document.querySelectorAll("[data-close]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const targetId = btn.dataset.close;
      if (targetId === "modal-sr" || targetId === "modal-reports" || targetId === "modal-portal-settings") {
        showPortalPage("page-devices");
        render();
        return;
      }
      $(targetId).classList.add("hidden");
      if (targetId === "modal-chat" && chatPollTimer) {
        clearInterval(chatPollTimer);
        chatPollTimer = null;
      }
    });
  });

  // View toggle + online filter pills
  $("pill-all")?.addEventListener("click", () => {
    onlineOnly = false;
    $("pill-all").classList.add("active");
    $("pill-online").classList.remove("active");
    render();
  });
  $("pill-online")?.addEventListener("click", () => {
    onlineOnly = true;
    $("pill-online").classList.add("active");
    $("pill-all").classList.remove("active");
    render();
  });
  $("view-list")?.addEventListener("click", () => {
    gridMode = false;
    $("view-list").classList.add("active");
    $("view-grid").classList.remove("active");
    render();
  });
  $("view-grid")?.addEventListener("click", () => {
    gridMode = true;
    $("view-grid").classList.add("active");
    $("view-list").classList.remove("active");
    render();
  });

  // White-label branding application
  async function applyWhiteLabelBranding() {
    try {
      const res = await fetch("/api/account/branding", { cache: "no-store" });
      if (!res.ok) return;
      const b = await res.json();
      if (b.primary_color) document.documentElement.style.setProperty("--primary", b.primary_color);
      if (b.accent_color) document.documentElement.style.setProperty("--brand-navy-2", b.accent_color);
      if (b.brand_name) {
        document.title = `Portal Técnico — ${b.brand_name}`;
      }
      if ($("login-heading")) {
        $("login-heading").textContent = b.portal_login_title || b.login_title || (b.brand_name ? `Portal Técnico · ${b.brand_name}` : "Iniciar sesión");
      }
      const pSub = b.portal_login_subtitle || b.login_subtitle || "";
      if ($("login-sub") && pSub) {
        $("login-sub").textContent = pSub;
      }
      if (b.logo_url) {
        const l1 = $("portal-brand-logo");
        if (l1) l1.src = b.logo_url;
      }
      const pLogo = b.portal_login_logo_url || b.logo_url || "";
      if (pLogo && $("login-brand-logo")) {
        $("login-brand-logo").src = pLogo;
      }
      const bgLayer = $("login-bg-layer");
      const pBg = b.portal_login_bg_url || b.login_bg_url || "";
      if (bgLayer) {
        if (pBg) {
          bgLayer.style.backgroundImage = `url("${pBg.replace(/"/g, '\\"')}")`;
          const rawOp = typeof b.portal_login_bg_opacity === "number" ? b.portal_login_bg_opacity : (b.login_bg_opacity ?? 45);
          bgLayer.style.opacity = String(Math.max(0, Math.min(100, rawOp)) / 100);
        } else {
          bgLayer.style.backgroundImage = "none";
          bgLayer.style.opacity = "0";
        }
      }
      if (b.turnstile_enabled && b.turnstile_site_key) {
        portalTurnstileEnabled = true;
        const wrap = $("portal-turnstile-wrap");
        if (wrap) {
          wrap.classList.remove("hidden");
          const renderTs = () => {
            if (!window.turnstile || portalTurnstileWidgetId !== null) return;
            portalTurnstileWidgetId = window.turnstile.render(wrap, {
              sitekey: b.turnstile_site_key,
              theme: "dark",
              callback: (tok) => { portalTurnstileToken = tok; },
              "expired-callback": () => { portalTurnstileToken = ""; },
              "error-callback": () => { portalTurnstileToken = ""; },
            });
          };
          if (window.turnstile) {
            renderTs();
          } else if (!document.getElementById("cf-turnstile-script")) {
            const sc = document.createElement("script");
            sc.id = "cf-turnstile-script";
            sc.src = "https://challenges.cloudflare.com/turnstile/v0/api.js?render=explicit";
            sc.async = true;
            sc.defer = true;
            sc.onload = renderTs;
            document.head.appendChild(sc);
          }
        }
      }
    } catch (_) {}
  }

  // Soporte Rápido customizer modal
  function updateSrPreviewUrl() {
    const slug = ($("sr-slug").value || "").trim().toLowerCase().replace(/[^a-z0-9-]+/g, "-").replace(/^-|-$/g, "");
    const safeSlug = slug || "soporte";
    const url = `${window.location.origin}/sr/${safeSlug}`;
    $("sr-public-url").value = url;
    $("sr-open-url").href = url;
    if ($("sr-dl-win-direct")) $("sr-dl-win-direct").href = `/api/account/sr/download/${encodeURIComponent(safeSlug)}?os=win`;
    if ($("sr-dl-mac-direct")) $("sr-dl-mac-direct").href = `/api/account/sr/download/${encodeURIComponent(safeSlug)}?os=mac-arm64`;
    if ($("sr-dl-mac-x64-direct")) $("sr-dl-mac-x64-direct").href = `/api/account/sr/download/${encodeURIComponent(safeSlug)}?os=mac-x64`;
    if ($("kpi-p-sr") && slug) $("kpi-p-sr").textContent = `/sr/${slug}`;
  }

  function updateSrLivePreview() {
    const winTitle = ($("sr-window-title")?.value || "").trim() || "Mi QuickSupport";
    const welcome = ($("sr-welcome")?.value || "").trim() || "Espere hasta que su asociado se conecte a la sesión.";
    const headerColor = $("sr-color")?.value || "#0284c7";
    const bgColor = $("sr-bg-color")?.value || "#ffffff";
    const textColor = $("sr-text-color")?.value || "#1e293b";
    const logoVal = ($("sr-logo")?.value || "").trim();
    const allowDesc = !!$("sr-allow-desc")?.checked;
    const discEnabled = !!$("sr-disclaimer-enabled")?.checked;
    const discText = ($("sr-disclaimer-text")?.value || "").trim();
    const webUrl = ($("sr-website")?.value || "").trim() || "remoto.torobyte.com";

    if ($("sr-prev-win-title")) $("sr-prev-win-title").textContent = winTitle;
    if ($("sr-prev-header")) $("sr-prev-header").style.background = headerColor;
    if ($("sr-prev-logo")) $("sr-prev-logo").src = logoVal || "/assets/torobyte-logo.png";
    if ($("sr-prev-body")) {
      $("sr-prev-body").style.background = bgColor;
      $("sr-prev-body").style.color = textColor;
    }
    if ($("sr-prev-welcome")) $("sr-prev-welcome").textContent = welcome;
    if ($("sr-prev-desc-wrap")) $("sr-prev-desc-wrap").classList.toggle("hidden", !allowDesc);
    if ($("sr-disclaimer-wrap")) $("sr-disclaimer-wrap").classList.toggle("hidden", !discEnabled);
    if ($("sr-prev-disclaimer")) {
      $("sr-prev-disclaimer").classList.toggle("hidden", !discEnabled || !discText);
      $("sr-prev-disclaimer").textContent = discText;
    }
    if ($("sr-prev-web")) {
      $("sr-prev-web").textContent = webUrl.replace(/^https?:\/\//i, "");
    }
    if ($("sr-target-folder")) {
      $("sr-target-folder").disabled = !$("sr-auto-add")?.checked;
    }
  }

  function populateSrFolderSelect(selectedFolderId) {
    const sel = $("sr-target-folder");
    if (!sel) return;
    sel.innerHTML = "";
    const defOpt = document.createElement("option");
    defOpt.value = "0";
    defOpt.textContent = "QuickSupport (carpeta automática)";
    sel.appendChild(defOpt);
    const owned = (Array.isArray(folders) ? folders : []).filter(f => f && f.owned);
    for (const f of owned) {
      const opt = document.createElement("option");
      opt.value = String(f.id);
      opt.textContent = f.name || `Carpeta #${f.id}`;
      sel.appendChild(opt);
    }
    sel.value = String(selectedFolderId || 0);
    if (sel.value !== String(selectedFolderId || 0)) sel.value = "0";
  }

  async function loadSoporteRapidoProfile() {
    if (!session) return;
    try {
      const res = await api("/api/account/soporte-rapido");
      srProfile = res.profile || null;
      if (srProfile && $("kpi-p-sr")) {
        $("kpi-p-sr").textContent = srProfile.enabled ? `/sr/${srProfile.slug}` : "Pausado";
      }
    } catch (_) {}
  }

  async function openSrModal() {
    $("sr-alert").className = "alert hidden";
    await loadSoporteRapidoProfile();
    populateSrFolderSelect(srProfile?.target_folder_id || 0);
    if (srProfile) {
      $("sr-slug").value = srProfile.slug || "";
      if ($("sr-custom-code")) $("sr-custom-code").value = String(srProfile.token || "").toUpperCase().slice(0, 6);
      if ($("sr-module-name")) $("sr-module-name").value = srProfile.module_name || srProfile.title || "Mi QuickSupport";
      if ($("sr-window-title")) $("sr-window-title").value = srProfile.window_title || "Mi QuickSupport";
      $("sr-title").value = srProfile.title || "";
      $("sr-welcome").value = srProfile.welcome_message || "";
      $("sr-color").value = srProfile.accent_color || "#0284c7";
      if ($("sr-bg-color")) $("sr-bg-color").value = srProfile.bg_color || "#ffffff";
      if ($("sr-text-color")) $("sr-text-color").value = srProfile.text_color || "#1e293b";
      $("sr-enabled").value = srProfile.enabled ? "1" : "0";
      $("sr-logo").value = srProfile.logo_url || "";
      if ($("sr-auto-add")) $("sr-auto-add").checked = srProfile.auto_add_to_folder !== false;
      if ($("sr-allow-desc")) $("sr-allow-desc").checked = !!srProfile.allow_description;
      if ($("sr-allow-chat")) $("sr-allow-chat").checked = srProfile.allow_chat !== false;
      if ($("sr-show-csat")) $("sr-show-csat").checked = !!srProfile.show_csat;
      if ($("sr-disclaimer-enabled")) $("sr-disclaimer-enabled").checked = !!srProfile.disclaimer_enabled;
      if ($("sr-disclaimer-text")) $("sr-disclaimer-text").value = srProfile.disclaimer_text || "";
      if ($("sr-website")) $("sr-website").value = srProfile.website_url || "https://remoto.torobyte.com";
    }
    updateSrPreviewUrl();
    updateSrLivePreview();
    showPortalPage("modal-sr");
  }

  $("btn-soporte-rapido")?.addEventListener("click", openSrModal);
  $("kpi-sr-card")?.addEventListener("click", openSrModal);
  $("sr-slug")?.addEventListener("input", updateSrPreviewUrl);
  $("sr-custom-code")?.addEventListener("input", (e) => {
    e.target.value = e.target.value.toUpperCase().replace(/[^A-Z0-9]/g, "").slice(0, 6);
  });
  [
    "sr-window-title", "sr-welcome", "sr-color", "sr-bg-color", "sr-text-color",
    "sr-allow-desc", "sr-disclaimer-enabled", "sr-disclaimer-text", "sr-website", "sr-auto-add"
  ].forEach(id => {
    $(id)?.addEventListener("input", updateSrLivePreview);
    $(id)?.addEventListener("change", updateSrLivePreview);
  });

  $("sr-upload-logo-btn")?.addEventListener("click", () => $("sr-logo-file")?.click());
  $("sr-clear-logo-btn")?.addEventListener("click", () => {
    if ($("sr-logo")) $("sr-logo").value = "";
    updateSrLivePreview();
  });
  $("sr-logo-file")?.addEventListener("change", (ev) => {
    const file = ev.target.files?.[0];
    if (!file) return;
    const reader = new FileReader();
    reader.onload = () => {
      const img = new Image();
      img.onload = () => {
        const maxW = 420, maxH = 160;
        let w = img.naturalWidth || 240, h = img.naturalHeight || 80;
        const scale = Math.min(1, maxW / w, maxH / h);
        w = Math.max(1, Math.round(w * scale));
        h = Math.max(1, Math.round(h * scale));
        const canvas = document.createElement("canvas");
        canvas.width = w;
        canvas.height = h;
        const ctx = canvas.getContext("2d");
        ctx.drawImage(img, 0, 0, w, h);
        const dataUrl = canvas.toDataURL("image/png");
        if ($("sr-logo")) $("sr-logo").value = dataUrl;
        updateSrLivePreview();
      };
      img.src = String(reader.result || "");
    };
    reader.readAsDataURL(file);
    ev.target.value = "";
  });

  $("sr-copy-url")?.addEventListener("click", async () => {
    try {
      await navigator.clipboard.writeText($("sr-public-url").value);
      $("sr-copy-url").textContent = "Copiado ✓";
      setTimeout(() => ($("sr-copy-url").textContent = "Copiar"), 1800);
    } catch (_) {}
  });
  $("form-sr")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    const alertEl = $("sr-alert");
    alertEl.className = "alert hidden";
    try {
      const res = await api("/api/account/soporte-rapido", {
        method: "POST",
        body: JSON.stringify({
          slug: $("sr-slug").value.trim(),
          custom_code: ($("sr-custom-code")?.value || "").toUpperCase().replace(/[^A-Z0-9]/g, "").slice(0, 6),
          module_name: ($("sr-module-name")?.value || "").trim(),
          window_title: ($("sr-window-title")?.value || "").trim(),
          title: $("sr-title").value.trim(),
          welcome_message: $("sr-welcome").value.trim(),
          accent_color: $("sr-color").value,
          bg_color: $("sr-bg-color")?.value || "#ffffff",
          text_color: $("sr-text-color")?.value || "#1e293b",
          enabled: $("sr-enabled").value === "1",
          logo_url: $("sr-logo").value.trim(),
          target_folder_id: Number($("sr-target-folder")?.value || 0),
          auto_add_to_folder: !!$("sr-auto-add")?.checked,
          allow_description: !!$("sr-allow-desc")?.checked,
          allow_chat: !!$("sr-allow-chat")?.checked,
          show_csat: !!$("sr-show-csat")?.checked,
          disclaimer_enabled: !!$("sr-disclaimer-enabled")?.checked,
          disclaimer_text: ($("sr-disclaimer-text")?.value || "").trim(),
          website_url: ($("sr-website")?.value || "").trim(),
        }),
      });
      srProfile = res.profile;
      updateSrPreviewUrl();
      updateSrLivePreview();
      alertEl.textContent = "Módulo QuickSupport guardado correctamente. Tu enlace permanente ya entrega el ejecutable personalizado.";
      alertEl.className = "alert ok";
    } catch (err) {
      alertEl.textContent = translateError(err.message);
      alertEl.className = "alert error";
    }
  });

  // Pre-connection 15-day chat from Portal Técnico
  function portalTechChatId() {
    const uid = Number(session?.user?.id || 1);
    return String(900000000 + (uid % 99999999));
  }

  async function refreshPreChat() {
    if (!chatPeerId) return;
    try {
      const myId = portalTechChatId();
      const data = await api("/api/account/chat/poll", {
        method: "POST",
        body: JSON.stringify({ my_id: myId, peer_id: chatPeerId, since_id: 0 }),
      });
      const feed = $("chat-messages");
      feed.replaceChildren();
      const msgs = data.messages || [];
      if (!msgs.length) {
        const p = document.createElement("p");
        p.style.cssText = "color:#94a3b8;font-size:12.5px;text-align:center;margin:auto;";
        p.textContent = "Inicia una conversación previa con el usuario antes de tomar el control remoto.";
        feed.append(p);
        return;
      }
      for (const m of msgs) {
        const div = document.createElement("div");
        const mine = m.sender_id === myId;
        div.className = "chat-bubble" + (mine ? " mine" : "");
        const dt = m.created_at ? new Date(m.created_at * 1000).toLocaleString("es-CL", { dateStyle: "short", timeStyle: "short" }) : "";
        const meta = document.createElement("div");
        meta.className = "cb-meta";
        const sSpan = document.createElement("strong");
        sSpan.textContent = mine ? "Tú" : (m.sender_name || formatId(chatPeerId));
        const tSpan = document.createElement("span");
        tSpan.textContent = dt;
        meta.append(sSpan, tSpan);
        const body = document.createElement("div");
        body.textContent = m.text;
        div.append(meta, body);
        feed.append(div);
      }
      feed.scrollTop = feed.scrollHeight;
    } catch (_) {}
  }

  function openPreChatModal(deviceId, name) {
    chatPeerId = String(deviceId || "").replace(/\D/g, "");
    chatPeerName = name || formatId(chatPeerId);
    $("chat-modal-title").textContent = `Chat · ${chatPeerName} (${formatId(chatPeerId)})`;
    $("chat-input").value = "";
    $("modal-chat").classList.remove("hidden");
    refreshPreChat();
    if (chatPollTimer) clearInterval(chatPollTimer);
    chatPollTimer = setInterval(() => {
      if (!$("modal-chat").classList.contains("hidden")) refreshPreChat();
    }, 3000);
    $("chat-input").focus();
  }

  $("form-chat")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    const text = $("chat-input").value.trim();
    if (!text || !chatPeerId) return;
    $("chat-input").value = "";
    try {
      await api("/api/account/chat/send", {
        method: "POST",
        body: JSON.stringify({
          sender_id: portalTechChatId(),
          recipient_id: chatPeerId,
          sender_name: session?.user?.display_name || session?.user?.username || "Técnico",
          text,
        }),
      });
      await refreshPreChat();
    } catch (_) {}
  });

  // ==================== 2FA (TOTP) MODAL ====================
  function open2faModal() {
    const enabled = Boolean(session?.user?.totp_enabled);
    pendingTotpSecret = "";
    $("tfa-alert").className = "alert hidden";
    $("tfa-setup-box").classList.add("hidden");
    $("tfa-enable-trigger").classList.toggle("hidden", enabled);
    $("form-2fa-disable").classList.toggle("hidden", !enabled);
    $("tfa-status-text").textContent = enabled
      ? "Tu cuenta está protegida con verificación en dos pasos (TOTP)."
      : "Protege tu cuenta solicitando un código temporal de 6 dígitos (Google Authenticator / Authy) cada vez que inicies sesión.";
    $("modal-2fa").classList.remove("hidden");
  }
  $("btn-2fa")?.addEventListener("click", open2faModal);
  $("btn-start-2fa-setup")?.addEventListener("click", async () => {
    $("tfa-alert").className = "alert hidden";
    try {
      const res = await api("/api/account/2fa/setup", { method: "POST", body: "{}" });
      pendingTotpSecret = res.secret;
      $("tfa-secret-code").textContent = res.secret;
      $("tfa-qr-img").src = `https://api.qrserver.com/v1/create-qr-code/?size=180x180&data=${encodeURIComponent(res.otpauth_uri)}`;
      $("tfa-enable-trigger").classList.add("hidden");
      $("tfa-setup-box").classList.remove("hidden");
      $("tfa-verify-code").value = "";
      $("tfa-verify-code").focus();
    } catch (err) {
      $("tfa-alert").textContent = translateError(err.message);
      $("tfa-alert").className = "alert error";
    }
  });
  $("form-2fa-verify")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    try {
      await api("/api/account/2fa/verify", {
        method: "POST",
        body: JSON.stringify({ secret: pendingTotpSecret, code: $("tfa-verify-code").value.trim() }),
      });
      if (session?.user) { session.user.totp_enabled = true; saveStoredSession(session); showPortal(); }
      open2faModal();
      $("tfa-alert").textContent = "2FA activado correctamente.";
      $("tfa-alert").className = "alert ok";
    } catch (err) {
      $("tfa-alert").textContent = translateError(err.message);
      $("tfa-alert").className = "alert error";
    }
  });
  $("form-2fa-disable")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    try {
      const val = $("tfa-disable-pw").value.trim();
      await api("/api/account/2fa/disable", {
        method: "POST",
        body: JSON.stringify({ password: val, code: val }),
      });
      $("tfa-disable-pw").value = "";
      if (session?.user) { session.user.totp_enabled = false; saveStoredSession(session); showPortal(); }
      open2faModal();
      $("tfa-alert").textContent = "2FA desactivado.";
      $("tfa-alert").className = "alert ok";
    } catch (err) {
      $("tfa-alert").textContent = translateError(err.message);
      $("tfa-alert").className = "alert error";
    }
  });

  // ==================== SESSION REPORTS MODAL ====================
  function fmtDur(sec) {
    const s = Math.max(0, Number(sec || 0));
    const h = Math.floor(s / 3600);
    const m = Math.floor((s % 3600) / 60);
    const r = s % 60;
    if (h > 0) return `${h}h ${String(m).padStart(2, "0")}m`;
    if (m > 0) return `${m}m ${String(r).padStart(2, "0")}s`;
    return `${r}s`;
  }
  function buildPortalRepQs() {
    const p = new URLSearchParams();
    const fromD = $("prep-from")?.value;
    const toD = $("prep-to")?.value;
    const comp = ($("prep-company")?.value || "").trim();
    const dev = ($("prep-device")?.value || "").replace(/\D/g, "");
    if (fromD) p.set("from", String(Math.floor(new Date(fromD + "T00:00:00").getTime() / 1000)));
    if (toD) p.set("to", String(Math.floor(new Date(toD + "T23:59:59").getTime() / 1000)));
    if (comp) p.set("company", comp);
    if (dev) p.set("device_id", dev);
    return p.toString();
  }
  async function loadPortalReports() {
    try {
      const qs = buildPortalRepQs();
      const data = await api("/api/account/sessions" + (qs ? "?" + qs : ""));
      lastPortalReports = data.sessions || [];
      const totalSecs = Number(data.total_duration_seconds || 0);
      $("prep-kpi-count").textContent = String(lastPortalReports.length);
      $("prep-kpi-hours").textContent = fmtDur(totalSecs);
      $("prep-kpi-avg").textContent = lastPortalReports.length ? fmtDur(Math.round(totalSecs / lastPortalReports.length)) : "0s";
      // Aggregate hours by company/folder for executive KPI + breakdown bars
      const compMap = new Map();
      for (const r of lastPortalReports) {
        const key = (r.company_name || r.folder_name || "Sin empresa").trim();
        const prev = compMap.get(key) || { secs: 0, count: 0 };
        prev.secs += Number(r.duration_seconds || 0);
        prev.count += 1;
        compMap.set(key, prev);
      }
      if ($("prep-kpi-companies")) $("prep-kpi-companies").textContent = String(compMap.size);
      if ($("prep-table-count")) $("prep-table-count").textContent = `${lastPortalReports.length} ${lastPortalReports.length === 1 ? "registro" : "registros"}`;
      const bdCard = $("prep-breakdown-card");
      const bdList = $("prep-company-breakdown");
      if (bdCard && bdList) {
        if (compMap.size > 0) {
          const sorted = Array.from(compMap.entries()).sort((a, b) => b[1].secs - a[1].secs).slice(0, 8);
          const maxSecs = Math.max(1, sorted[0][1].secs);
          if ($("prep-breakdown-summary")) {
            $("prep-breakdown-summary").textContent = `${compMap.size} ${compMap.size === 1 ? "empresa" : "empresas"} · ${fmtDur(totalSecs)} acumulados`;
          }
          bdList.replaceChildren();
          for (const [cname, info] of sorted) {
            const pct = Math.max(4, Math.round((info.secs / maxSecs) * 100));
            const row = document.createElement("div");
            row.className = "rep-bar-row";
            row.innerHTML = `<span class="rep-bar-name"></span><div class="rep-bar-track"><div class="rep-bar-fill" style="width:${pct}%"></div></div><span class="rep-bar-meta"></span>`;
            row.querySelector(".rep-bar-name").textContent = cname;
            row.querySelector(".rep-bar-meta").textContent = `${fmtDur(info.secs)} (${info.count})`;
            bdList.append(row);
          }
          bdCard.classList.remove("hidden");
        } else {
          bdCard.classList.add("hidden");
        }
      }
      const tbody = $("prep-rows");
      tbody.replaceChildren();
      if (!lastPortalReports.length) {
        const tr = document.createElement("tr");
        const td = document.createElement("td");
        td.colSpan = 8; td.style.cssText = "text-align:center;color:var(--muted);padding:24px;";
        td.textContent = "Aún no hay sesiones registradas en este periodo.";
        tr.append(td); tbody.append(tr);
        return;
      }
      for (const r of lastPortalReports) {
        const tr = document.createElement("tr");
        const csatStr = r.csat_rating > 0
          ? ("★".repeat(r.csat_rating) + "☆".repeat(5 - r.csat_rating) + (r.csat_comment ? ` · ${r.csat_comment}` : ""))
          : "—";
        const tdStart = document.createElement("td");
        tdStart.textContent = r.started_at ? new Date(r.started_at * 1000).toLocaleString("es-CL") : "—";
        const tdComp = document.createElement("td");
        tdComp.innerHTML = `<strong></strong>`;
        tdComp.querySelector("strong").textContent = r.folder_name || r.company_name || "—";
        const tdDev = document.createElement("td");
        tdDev.textContent = `${r.device_name || r.device_id} (${formatId(r.device_id)})`;
        const tdDur = document.createElement("td");
        tdDur.innerHTML = `<span class="rep-dur-chip"></span>`;
        tdDur.querySelector("span").textContent = fmtDur(r.duration_seconds);
        const tdMode = document.createElement("td");
        tdMode.innerHTML = `<span class="rep-mode-chip"></span>`;
        tdMode.querySelector("span").textContent = `${r.source || "app"} · ${r.view_only ? "Solo ver" : "Control"}`;
        const tdCsat = document.createElement("td");
        tdCsat.style.color = r.csat_rating > 0 ? "#f59e0b" : "var(--muted)";
        tdCsat.textContent = csatStr;
        const tdNotes = document.createElement("td");
        tdNotes.textContent = r.notes || "—";
        tr.append(tdStart, tdComp, tdDev, tdDur, tdMode, tdCsat, tdNotes);
        const tdAct = document.createElement("td");
        tdAct.style.cssText = "display:flex;gap:4px;";
        const nb = document.createElement("button");
        nb.type = "button"; nb.className = "btn sm"; nb.textContent = "Nota";
        nb.addEventListener("click", async () => {
          const val = window.prompt("Nota de cierre del soporte:", r.notes || "");
          if (val === null) return;
          await api(`/api/account/sessions/${r.id}/notes`, { method: "POST", body: JSON.stringify({ notes: val }) });
          await loadPortalReports();
        });
        const csatBtn = document.createElement("button");
        csatBtn.type = "button"; csatBtn.className = "btn sm"; csatBtn.textContent = "⭐";
        csatBtn.title = "Copiar enlace de encuesta de satisfacción (CSAT) para el cliente";
        csatBtn.addEventListener("click", async () => {
          const slug = srProfileCache?.slug || session?.user?.username || "soporte";
          const link = `${window.location.origin}/sr/${encodeURIComponent(slug)}?csat=${encodeURIComponent(r.session_uid)}`;
          try { await navigator.clipboard.writeText(link); } catch {}
          showPortalAlert(`Enlace de encuesta CSAT copiado: ${link}`, "ok");
        });
        tdAct.append(nb, csatBtn); tr.append(tdAct);
        tbody.append(tr);
      }
    } catch (err) {
      showPortalAlert(translateError(err.message));
    }
  }
  $("btn-reports")?.addEventListener("click", () => {
    showPortalPage("modal-reports");
    loadPortalReports();
  });
  $("form-prep-filter")?.addEventListener("submit", (e) => { e.preventDefault(); loadPortalReports(); });
  document.querySelectorAll(".rep-preset-btn").forEach((btn) => {
    btn.addEventListener("click", () => {
      const preset = btn.dataset.repPreset;
      const now = new Date();
      const fmtYmd = (d) => `${d.getFullYear()}-${String(d.getMonth() + 1).padStart(2, "0")}-${String(d.getDate()).padStart(2, "0")}`;
      let fromStr = "";
      let toStr = fmtYmd(now);
      if (preset === "today") {
        fromStr = toStr;
      } else if (preset === "7d") {
        const d = new Date(now); d.setDate(d.getDate() - 6); fromStr = fmtYmd(d);
      } else if (preset === "30d") {
        const d = new Date(now); d.setDate(d.getDate() - 29); fromStr = fmtYmd(d);
      } else if (preset === "month") {
        fromStr = `${now.getFullYear()}-${String(now.getMonth() + 1).padStart(2, "0")}-01`;
      } else {
        fromStr = ""; toStr = "";
      }
      if ($("prep-from")) $("prep-from").value = fromStr;
      if ($("prep-to")) $("prep-to").value = toStr;
      document.querySelectorAll(".rep-preset-btn").forEach((b) => b.classList.toggle("primary", b === btn));
      loadPortalReports();
    });
  });
  $("prep-export-csv")?.addEventListener("click", async () => {
    try {
      const qs = buildPortalRepQs();
      const res = await fetch("/api/account/sessions/export.csv" + (qs ? "?" + qs : ""), {
        headers: { Authorization: `Bearer ${session.token}` },
      });
      const blob = await res.blob();
      const a = document.createElement("a");
      a.href = URL.createObjectURL(blob);
      a.download = "torobyte-reporte-sesiones.csv";
      a.click();
      setTimeout(() => URL.revokeObjectURL(a.href), 1500);
    } catch (_) {}
  });
  $("prep-print-pdf")?.addEventListener("click", () => {
    const w = window.open("", "_blank", "width=980,height=720");
    if (!w) return;
    const totalSecs = lastPortalReports.reduce((a, b) => a + Number(b.duration_seconds || 0), 0);
    const esc = (s) => String(s || "").replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));
    const rows = lastPortalReports.map((r) => `<tr><td>${esc(r.started_at ? new Date(r.started_at * 1000).toLocaleString("es-CL") : "")}</td><td>${esc(r.company_name || r.folder_name)}</td><td>${esc(r.device_name || r.device_id)} (${esc(formatId(r.device_id))})</td><td>${esc(fmtDur(r.duration_seconds))}</td><td>${esc(r.notes || "")}</td></tr>`).join("");
    w.document.write(`<!doctype html><html lang="es"><head><meta charset="utf-8"><title>Reporte de Soporte</title><style>body{font-family:system-ui,sans-serif;padding:24px;color:#0f172a}table{width:100%;border-collapse:collapse;font-size:12px}th,td{border:1px solid #cbd5e1;padding:7px}th{background:#f1f5f9}</style></head><body><h2>Torobyte Remoto — Informe de Horas de Soporte</h2><p>Técnico: <strong>${esc(session?.user?.display_name || session?.user?.username)}</strong> · Sesiones: <strong>${lastPortalReports.length}</strong> · Total: <strong>${esc(fmtDur(totalSecs))}</strong></p><table><thead><tr><th>Inicio</th><th>Empresa</th><th>Equipo</th><th>Duración</th><th>Notas</th></tr></thead><tbody>${rows}</tbody></table><script>window.onload=function(){window.print();};</script></body></html>`);
    w.document.close();
  });

  // ==================== DIAGNOSTICS & HEADLESS ACTIONS MODAL ====================
  function renderDiagKpisAndVisuals(tel, online) {
    const metricsEl = $("diag-metrics");
    if (!metricsEl) return;
    if (!tel) {
      metricsEl.innerHTML = `<div style="grid-column:1/-1;color:#64748b;font-size:12.5px;padding:10px;background:#f8fafc;border-radius:8px;border:1px solid #e2e8f0;">Sin telemetría recibida aún. Estado de red: <strong>${online ? "En línea" : "Desconectado"}</strong>.</div>`;
      return;
    }
    const ramPct = tel.ram_total_mb > 0 ? Math.min(100, Math.round((tel.ram_used_mb / tel.ram_total_mb) * 100)) : 0;
    const diskPct = tel.disk_total_gb > 0 ? Math.min(100, Math.round((tel.disk_used_gb / tel.disk_total_gb) * 100)) : 0;
    const cpuPct = Math.min(100, Math.round(tel.cpu_percent || 0));
    const upH = Math.floor((tel.uptime_seconds || 0) / 3600);
    const upM = Math.floor(((tel.uptime_seconds || 0) % 3600) / 60);
    metricsEl.innerHTML = `
      <div class="dm-kpi-box">
        <small>${SVG.cpu}<span>CPU</span></small>
        <strong>${cpuPct}%</strong>
        <div class="dm-kpi-bar"><span style="width:${Math.max(3, cpuPct)}%;background:${cpuPct >= 85 ? "#ef4444" : "#0ea5e9"};"></span></div>
      </div>
      <div class="dm-kpi-box">
        <small>${SVG.ram}<span>RAM</span></small>
        <strong>${(tel.ram_used_mb / 1024).toFixed(1)} / ${(tel.ram_total_mb / 1024).toFixed(1)} GB (${ramPct}%)</strong>
        <div class="dm-kpi-bar"><span style="width:${Math.max(3, ramPct)}%;background:${ramPct >= 85 ? "#f59e0b" : "#8b5cf6"};"></span></div>
      </div>
      <div class="dm-kpi-box">
        <small>${SVG.disk}<span>Disco</span></small>
        <strong>${Number(tel.disk_used_gb || 0).toFixed(0)} / ${Number(tel.disk_total_gb || 0).toFixed(0)} GB (${diskPct}%)</strong>
        <div class="dm-kpi-bar"><span style="width:${Math.max(3, diskPct)}%;background:${diskPct >= 90 ? "#ef4444" : (diskPct >= 75 ? "#f59e0b" : "#0ea5e9")};"></span></div>
      </div>
    `;
    const osLine = $("diag-os-line");
    if (osLine) osLine.textContent = `${tel.os_name || "Sistema"} ${tel.os_version || ""} · App v${String(tel.app_version || "—").replace(/^v+/i, "")}`;
    const onlinePill = $("diag-online-pill");
    if (onlinePill) {
      onlinePill.className = "dm-online-pill" + (online ? "" : " off");
      onlinePill.textContent = online ? "● En línea" : "● Desconectado";
    }
    const userMeta = $("diag-user-meta");
    if (userMeta) {
      const osKindLbl = detectDiagOsKind(tel.os_name) === "macos" ? "macOS" : (detectDiagOsKind(tel.os_name) === "linux" ? "Linux" : "Windows");
      userMeta.innerHTML = `
        <div>IP: <strong>${tel.ip_local || "—"}</strong></div>
        <div>Usuario: <strong>${tel.logged_user || "—"}</strong></div>
        <div style="color:#38bdf8;font-weight:700;">Agente: ${osKindLbl}</div>
      `;
    }
    const indEl = $("diag-status-indicators");
    if (indEl) {
      const perfTxt = (cpuPct >= 85 || ramPct >= 88) ? "Alto" : "Normal";
      const perfCol = (cpuPct >= 85 || ramPct >= 88) ? "#f59e0b" : "#10b981";
      const diskCol = diskPct >= 90 ? "#ef4444" : (diskPct >= 75 ? "#f59e0b" : "#0ea5e9");
      const healthTxt = diskPct >= 90 ? "Crítica" : ((ramPct >= 85 || diskPct >= 80) ? "Atención" : "Óptima");
      const healthCol = diskPct >= 90 ? "#ef4444" : ((ramPct >= 85 || diskPct >= 80) ? "#f59e0b" : "#10b981");
      const nowTime = new Date().toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
      indEl.innerHTML = `
        <div class="dm-ind-tile">
          <svg viewBox="0 0 24 24" width="22" height="22" fill="none" stroke="${perfCol}" stroke-width="2" stroke-linecap="round"><path d="M22 12a10 10 0 1 0-17.32 6.84"/><path d="M12 12l4-3"/></svg>
          <div><small>Rendimiento</small><strong style="color:${perfCol};">${perfTxt}</strong></div>
        </div>
        <div class="dm-ind-tile">
          <svg viewBox="0 0 24 24" width="22" height="22" fill="none" stroke="${diskCol}" stroke-width="2" stroke-linecap="round"><ellipse cx="12" cy="5" rx="9" ry="3"/><path d="M21 12c0 1.66-4 3-9 3s-9-1.34-9-3"/><path d="M3 5v14c0 1.66 4 3 9 3s9-1.34 9-3V5"/></svg>
          <div><small>Espacio en disco</small><strong style="color:${diskCol};">${diskPct}% usado</strong></div>
        </div>
        <div class="dm-ind-tile">
          <svg viewBox="0 0 24 24" width="22" height="22" fill="none" stroke="${healthCol}" stroke-width="2" stroke-linecap="round"><path d="M12 22s8-4 8-10V5l-8-3-8 3v7c0 6 8 10 8 10z"/><polyline points="9 12 11 14 15 10"/></svg>
          <div><small>Salud del sistema</small><strong style="color:${healthCol};">${healthTxt}</strong></div>
        </div>
        <div class="dm-ind-tile">
          <svg viewBox="0 0 24 24" width="22" height="22" fill="none" stroke="${online ? "#38bdf8" : "#ef4444"}" stroke-width="2" stroke-linecap="round"><path d="M5 12.55a11 11 0 0 1 14.08 0"/><path d="M1.42 9a16 16 0 0 1 21.16 0"/><path d="M8.53 16.11a6 6 0 0 1 6.95 0"/><line x1="12" y1="20" x2="12.01" y2="20"/></svg>
          <div><small>Última conexión</small><strong style="color:${online ? "var(--dm-text)" : "#ef4444"};">${online ? ("Hoy, " + nowTime) : "Desconectado"}</strong></div>
        </div>
      `;
    }
    const vStor = $("diag-v-storage");
    if (vStor) {
      vStor.innerHTML = `
        <div style="display:flex;justify-content:space-between;font-size:12px;margin-bottom:4px;"><span>Uso del disco</span><strong>${Number(tel.disk_used_gb || 0).toFixed(0)} / ${Number(tel.disk_total_gb || 0).toFixed(0)} GB (${diskPct}%)</strong></div>
        <div class="dbar" style="margin-bottom:10px;"><span style="width:${diskPct}%"></span></div>
        <div style="font-size:12px;color:var(--muted);">Usa <strong>Mantención completa (1 clic)</strong> para limpiar temporales, cachés y DNS.</div>
      `;
    }
    const vNet = $("diag-v-network");
    if (vNet) {
      vNet.innerHTML = `
        <div class="diag-net-grid">
          <div><small>IP local</small><strong>${tel.ip_local || "—"}</strong></div>
          <div><small>MAC / WoL</small><strong>${tel.mac_address || "—"}</strong></div>
        </div>
      `;
    }
    const osKind = detectDiagOsKind(tel.os_name);
    const osIconEl = $("diag-dev-os-icon");
    if (osIconEl) {
      if (osKind === "macos") {
        osIconEl.innerHTML = `<svg viewBox="0 0 24 24" width="26" height="26" fill="currentColor" style="color:#a78bfa;"><path d="M18.71 19.5c-.83 1.24-1.71 2.45-3.05 2.47-1.34.03-1.77-.79-3.29-.79-1.53 0-2 .77-3.27.82-1.31.05-2.3-1.32-3.14-2.53C4.25 17 2.94 12.45 4.7 9.39c.87-1.52 2.43-2.48 4.12-2.51 1.28-.02 2.5.87 3.29.87.78 0 2.26-1.07 3.81-.91.65.03 2.47.26 3.64 1.98-.09.06-2.17 1.28-2.15 3.81.03 3.02 2.65 4.03 2.68 4.04-.03.07-.42 1.44-1.38 2.83M15.97 6.33c.64-.78 1.08-1.86.96-2.94-.93.04-2.06.62-2.72 1.4-.58.68-1.1 1.79-.96 2.84 1.04.08 2.09-.52 2.72-1.3z"/></svg>`;
      } else if (osKind === "linux") {
        osIconEl.innerHTML = `<svg viewBox="0 0 24 24" width="24" height="24" fill="none" stroke="#f59e0b" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><polyline points="4 17 10 11 4 5"/><line x1="12" y1="19" x2="20" y2="19"/></svg>`;
      } else {
        osIconEl.innerHTML = `<svg viewBox="0 0 24 24" width="24" height="24" fill="currentColor" style="color:#0ea5e9;"><path d="M3 5.55 10.35 4.5v7.1H3V5.55zm8.25-1.18L21 3v8.6h-9.75V4.37zM3 12.45h7.35v7.05L3 18.45v-6zm8.25 0H21V21l-9.75-1.38v-7.17z"/></svg>`;
      }
    }
    const subEl = $("diag-subtitle");
    if (subEl && tel) {
      const chips = [];
      if (diagDeviceId) chips.push(`<span class="dm-meta-chip">ID ${formatId(diagDeviceId)}</span>`);
      if (tel.hostname) chips.push(`<span class="dm-meta-chip">${String(tel.hostname).replace(/</g, "&lt;")}</span>`);
      if (tel.logged_user) chips.push(`<span class="dm-meta-chip">${String(tel.logged_user).replace(/</g, "&lt;")}</span>`);
      if (tel.ip_local) chips.push(`<span class="dm-meta-chip">IP ${String(tel.ip_local).replace(/</g, "&lt;")}</span>`);
      if (tel.app_version) chips.push(`<span class="dm-meta-chip">v${String(tel.app_version).replace(/^v/i, "").replace(/</g, "&lt;")}</span>`);
      subEl.innerHTML = `<div class="dm-meta-pills">${chips.join("")}</div>`;
    }
    if (diagDetectedOs !== osKind) {
      diagDetectedOs = osKind;
      renderDiagNativeActions(osKind);
      if ($("diag-shell-mode")) {
        $("diag-shell-mode").value = osKind === "windows" ? "powershell" : "bash";
      }
    }
    const osPill = $("diag-os-pill");
    if (osPill) {
      osPill.className = "diag-os-pill " + osKind;
      osPill.textContent = osKind === "macos" ? " macOS (Zsh / Bash)" : (osKind === "linux" ? "🐧 Linux (Bash)" : "⊞ Windows (PowerShell)");
    }
    const banner = $("diag-health-banner");
    if (banner) {
      const issues = [];
      if (diskPct >= 85) issues.push(`Disco al ${diskPct}%`);
      if (ramPct >= 88) issues.push(`RAM al ${ramPct}%`);
      if (cpuPct >= 90) issues.push(`CPU al ${cpuPct}%`);
      if (issues.length) {
        banner.classList.remove("hidden");
        banner.innerHTML = `
          <div>
            <strong>⚠️ Alerta de salud: ${issues.join(" · ")}</strong>
            <div><span>Recomendación: ejecuta Mantención completa o analiza qué está consumiendo recursos.</span></div>
          </div>
          <div style="display:flex;gap:6px;flex-wrap:wrap;">
            <button type="button" class="btn primary sm" id="diag-banner-maint">🔧 Mantención ahora</button>
            <button type="button" class="btn sm" id="diag-banner-disk">💾 Analizar disco</button>
          </div>
        `;
        $("diag-banner-maint")?.addEventListener("click", () => {
          const item = (DIAG_NATIVE_CATALOG[diagDetectedOs] || DIAG_NATIVE_CATALOG.windows)[0].items[0];
          confirmAndRunDiagAction(item);
        });
        $("diag-banner-disk")?.addEventListener("click", () => {
          const item = (DIAG_NATIVE_CATALOG[diagDetectedOs] || DIAG_NATIVE_CATALOG.windows)[0].items[1];
          confirmAndRunDiagAction(item);
        });
      } else {
        banner.classList.add("hidden");
      }
    }
  }

  let diagDetectedOs = "";
  let activeDiagCmdId = 0;
  let activeDiagAction = null;
  let activeDiagStartedAt = 0;
  let pendingDiagConfirm = null;

  function detectDiagOsKind(osName) {
    const s = String(osName || "").toLowerCase();
    if (s.includes("mac") || s.includes("darwin") || s.includes("os x")) return "macos";
    if (s.includes("linux") || s.includes("ubuntu") || s.includes("debian") || s.includes("centos")) return "linux";
    return "windows";
  }

  const DIAG_NATIVE_CATALOG = {
    macos: [
      {
        category: "Mantenimiento y Disco",
        items: [
          {
            id: "mac_maint", icon: "🧹", color: "#0ea5e9", featured: true,
            title: "Mantención completa macOS",
            desc: "Limpia cachés de usuario, logs antiguos y vacía caché DNS para liberar espacio y agilizar el Mac.",
            engine: "Zsh / Bash", cmdType: "maint_full", cmdArg: "",
          },
          {
            id: "mac_disk", icon: "💾", color: "#f59e0b",
            title: "Analizar carpetas pesadas",
            desc: "Muestra el espacio libre de discos APFS y las carpetas más pesadas dentro del usuario.",
            engine: "Zsh / Bash", cmdType: "bash",
            cmdArg: "echo '=== ESPACIO EN DISCOS ==='; df -h /; echo ''; echo '=== CARPETAS MAS PESADAS ($HOME) ==='; du -sh \"$HOME\"/* 2>/dev/null | sort -hr | head -n 12",
          },
          {
            id: "mac_finder", icon: "🔄", color: "#6366f1", warn: true,
            title: "Reiniciar Finder y Dock",
            desc: "Reinicia Finder y el Dock sin cerrar aplicaciones ni reiniciar el equipo (ideal si la interfaz se congela).",
            engine: "Zsh / Bash", cmdType: "bash",
            cmdArg: "killall Finder Dock 2>/dev/null; echo '[OK] Finder y Dock reiniciados correctamente.'",
          },
        ],
      },
      {
        category: "Red e Impresión",
        items: [
          {
            id: "mac_dns", icon: "🌐", color: "#10b981",
            title: "Vaciar caché DNS (macOS)",
            desc: "Refresca la resolución DNS del sistema usando dscacheutil.",
            engine: "Zsh / Bash", cmdType: "bash",
            cmdArg: "dscacheutil -flushcache 2>/dev/null; echo '[OK] Caché DNS vaciada en macOS.'",
          },
          {
            id: "mac_net", icon: "📡", color: "#0284c7",
            title: "Diagnóstico Red / Wi-Fi / IPs",
            desc: "Muestra interfaces activas, direcciones IP locales, puerta de enlace y servidores DNS.",
            engine: "Zsh / Bash", cmdType: "diag_net", cmdArg: "",
          },
          {
            id: "mac_cups", icon: "🖨️", color: "#8b5cf6",
            title: "Estado de impresoras (CUPS)",
            desc: "Lista impresoras instaladas, trabajos pendientes en cola y estado del servicio de impresión.",
            engine: "Zsh / Bash", cmdType: "bash",
            cmdArg: "echo '=== IMPRESORAS ==='; lpstat -p 2>&1; echo ''; echo '=== COLA ACTIVA ==='; lpstat -o 2>&1 || echo 'Sin trabajos pendientes'",
          },
          {
            id: "mac_ping", icon: "📶", color: "#14b8a6",
            title: "Test de conectividad (Ping 8.8.8.8)",
            desc: "Verifica latencia y pérdida de paquetes hacia Internet (4 paquetes).",
            engine: "Zsh / Bash", cmdType: "diag_ping", cmdArg: "8.8.8.8",
          },
        ],
      },
      {
        category: "Sistema y Salud",
        items: [
          {
            id: "mac_frozen", icon: "🧊", color: "#f43f5e",
            title: "Programas en ejecución / congelados",
            desc: "Detecta aplicaciones abiertas y congeladas en macOS (permite forzar cierre o reiniciar cada una).",
            engine: "Zsh / Bash", cmdType: "bash",
            cmdArg: "echo '=== PROGRAMAS EN EJECUCION (macOS) ==='; ps -axo pid,stat,pcpu,pmem,comm | awk 'NR==1{printf \"%-7s %-9s %-6s %-6s %s\\n\",\"PID\",\"ESTADO\",\"CPU%\",\"RAM%\",\"PROGRAMA\"; next} $5 ~ /\\.app\\/Contents\\/MacOS\\// || $2 ~ /[TUZ]/ || $3+0 >= 25.0 { n=$5; sub(/^.*\\//,\"\",n); st=($2 ~ /[TUZ]/ || $3+0 >= 95.0)?\"CONGELADO\":\"OK\"; printf \"%-7s %-9s %-6s %-6s %s\\n\",$1,st,$3,$4,n }' | head -n 22; python3 -c 'import subprocess,json; out=subprocess.check_output([\"ps\",\"-axo\",\"pid,stat,pcpu,pmem,comm\"],text=True).splitlines()[1:]; rows=[]; \nfor l in out:\n p=l.split(None,4)\n if len(p)<5: continue\n pid,st,cpu,mem,cmd=p\n is_app=(\".app/Contents/MacOS/\" in cmd)\n frozen=(\"T\" in st or \"U\" in st or \"Z\" in st or float(cpu)>=95.0)\n if not (is_app or frozen or float(cpu)>=20.0): continue\n name=cmd.rsplit(\"/\",1)[-1]\n app_path=cmd.split(\".app/\")[0]+\".app\" if \".app/\" in cmd else \"\"\n rows.append({\"pid\":int(pid),\"name\":name,\"title\":st,\"ram_mb\":round(float(mem),1),\"cpu\":round(float(cpu),1),\"responding\":not frozen,\"path\":app_path})\nrows.sort(key=lambda r:(r[\"responding\"],-r[\"cpu\"],-r[\"ram_mb\"]))\nprint(\"TOROBYTE_PROCS_JSON:\"+json.dumps(rows[:20],separators=(\",\",\":\")))' 2>/dev/null || true",
          },
          {
            id: "mac_unfreeze", icon: "🔁", color: "#ef4444", warn: true,
            title: "Destrabar programas congelados",
            desc: "Fuerza el cierre y reinicia automáticamente cualquier aplicación congelada en macOS.",
            engine: "Zsh / Bash", cmdType: "bash",
            cmdArg: "HUNG=$(ps -axo pid,stat,comm | awk '$2 ~ /[TU]/ && $3 ~ /\\.app\\/Contents\\/MacOS\\// {print $1 \"|\" $3}'); if [ -z \"$HUNG\" ]; then echo '[OK] No se detectaron aplicaciones congeladas en macOS.'; else echo \"$HUNG\" | while IFS='|' read -r PID CMD; do NAME=$(basename \"$CMD\"); APP=$(echo \"$CMD\" | sed 's/\\.app\\/.*/.app/'); echo \"[!] Forzando cierre de $NAME (PID $PID)...\"; kill -9 \"$PID\" 2>/dev/null || true; sleep 1; if [ -d \"$APP\" ]; then open \"$APP\" 2>/dev/null && echo \"[OK] $NAME reiniciado correctamente.\"; else echo \"[OK] $NAME cerrado correctamente.\"; fi; done; fi",
          },
          {
            id: "mac_proc", icon: "📊", color: "#ec4899",
            title: "Top procesos (CPU / RAM)",
            desc: "Muestra los 15 procesos que más CPU y memoria están consumiendo en este momento.",
            engine: "Zsh / Bash", cmdType: "diag_processes", cmdArg: "",
          },
          {
            id: "mac_health", icon: "🩺", color: "#22c55e",
            title: "Salud de disco (SMART) y batería",
            desc: "Consulta estado SMART del disco interno y ciclos/condición de la batería (si es MacBook).",
            engine: "Zsh / Bash", cmdType: "bash",
            cmdArg: "echo '=== SALUD DISCO (SMART) ==='; diskutil info / | grep -E 'Device / Media Name|File System|SMART Status|Disk Size|Container Free Space'; echo ''; echo '=== BATERIA ==='; pmset -g batt 2>/dev/null || true; system_profiler SPPowerDataType 2>/dev/null | grep -E 'Cycle Count|Condition|Maximum Capacity' || true",
          },
          {
            id: "mac_sysinfo", icon: "💻", color: "#3b82f6",
            title: "Info de hardware y macOS",
            desc: "Versión exacta de macOS, arquitectura, tiempo encendido y espacio raíz.",
            engine: "Zsh / Bash", cmdType: "diag_sysinfo", cmdArg: "",
          },
          {
            id: "mac_update", icon: "⬆️", color: "#0f172a", warn: true,
            title: "Actualizar agente Torobyte",
            desc: "Descarga e instala silenciosamente la última versión disponible de Torobyte Remoto en este Mac.",
            engine: "Agente", cmdType: "remote_update", cmdArg: "",
          },
        ],
      },
    ],
    windows: [
      {
        category: "Mantenimiento y Disco",
        items: [
          {
            id: "win_maint", icon: "🧹", color: "#0ea5e9", featured: true,
            title: "Mantención completa Windows",
            desc: "Limpia temporales, Prefetch, Papelera, caché DNS/ARP y verifica el servicio de impresión.",
            engine: "PowerShell", cmdType: "maint_full", cmdArg: "",
          },
          {
            id: "win_disk", icon: "💾", color: "#f59e0b",
            title: "Espacio en discos y salud",
            desc: "Lista todas las unidades locales con capacidad total, espacio libre y porcentaje disponible.",
            engine: "PowerShell", cmdType: "powershell",
            cmdArg: "Get-PSDrive -PSProvider FileSystem | Where-Object {$_.Used -ne $null} | Select-Object Name,@{N='Usado_GB';E={[math]::Round($_.Used/1GB,1)}},@{N='Libre_GB';E={[math]::Round($_.Free/1GB,1)}} | Format-Table -AutoSize",
          },
          {
            id: "win_sfc", icon: "🛡️", color: "#10b981", warn: true,
            title: "Verificar salud de Windows (DISM)",
            desc: "Ejecuta DISM /CheckHealth para comprobar si existen archivos de sistema dañados.",
            engine: "PowerShell", cmdType: "powershell",
            cmdArg: "DISM /Online /Cleanup-Image /CheckHealth",
          },
          {
            id: "win_explorer", icon: "🔄", color: "#6366f1", warn: true,
            title: "Reiniciar Explorador de Windows",
            desc: "Reinicia la barra de tareas y escritorio sin cerrar los programas abiertos.",
            engine: "PowerShell", cmdType: "powershell",
            cmdArg: "Stop-Process -Name explorer -Force; Start-Process explorer; Write-Output '[OK] Explorador de Windows reiniciado.'",
          },
        ],
      },
      {
        category: "Red e Impresión",
        items: [
          {
            id: "win_dns", icon: "🌐", color: "#10b981",
            title: "Vaciar caché DNS (Flush DNS)",
            desc: "Limpia la caché de resolución de nombres con ipconfig /flushdns.",
            engine: "CMD", cmdType: "shell", cmdArg: "ipconfig /flushdns",
          },
          {
            id: "win_spooler", icon: "🖨️", color: "#8b5cf6", warn: true,
            title: "Reiniciar Spooler de impresión",
            desc: "Reinicia la cola de impresión de Windows para destrabar documentos atascados.",
            engine: "PowerShell", cmdType: "powershell",
            cmdArg: "Restart-Service -Name Spooler -Force; Get-Service Spooler | Format-Table Name,Status,StartType -AutoSize",
          },
          {
            id: "win_net", icon: "📡", color: "#0284c7",
            title: "Diagnóstico Red / IPs",
            desc: "Muestra adaptadores de red, IPs, puerta de enlace y servidores DNS activos.",
            engine: "CMD", cmdType: "diag_net", cmdArg: "",
          },
          {
            id: "win_ping", icon: "📶", color: "#14b8a6",
            title: "Test de conectividad (Ping 8.8.8.8)",
            desc: "Verifica latencia y pérdida de paquetes hacia Internet (4 paquetes).",
            engine: "CMD", cmdType: "diag_ping", cmdArg: "8.8.8.8",
          },
        ],
      },
      {
        category: "Sistema y Salud",
        items: [
          {
            id: "win_frozen", icon: "🧊", color: "#f43f5e",
            title: "Programas en ejecución / congelados",
            desc: "Detecta aplicaciones abiertas y marca cuáles están congeladas (sin responder) para forzar cierre o reiniciarlas.",
            engine: "PowerShell", cmdType: "powershell",
            cmdArg: "$ps=Get-Process | Where-Object {$_.MainWindowHandle -ne 0 -or $_.WS -gt 80MB} | Sort-Object @{E={$_.Responding}},@{E={$_.WS};Descending=$true} | Select-Object -First 20; $rows=@(foreach($p in $ps){$ep='';try{$ep=$p.Path}catch{}; $t=if($p.MainWindowTitle){$p.MainWindowTitle.Substring(0,[Math]::Min(45,$p.MainWindowTitle.Length))}else{''}; [PSCustomObject]@{pid=$p.Id;name=$p.ProcessName;title=$t;ram_mb=[math]::Round($p.WS/1MB,1);responding=[bool]$p.Responding;path=$ep}}); $f=@($rows | Where-Object {-not $_.responding}).Count; Write-Output \"=== PROGRAMAS EN EJECUCION ($($rows.Count) listados | $f congelados) ===\"; $rows | Select-Object @{N='PID';E={$_.pid}},@{N='Programa';E={$_.name}},@{N='Estado';E={if($_.responding){'OK'}else{'CONGELADO'}}},@{N='RAM_MB';E={$_.ram_mb}},@{N='Ventana';E={$_.title}} | Format-Table -AutoSize; Write-Output ('TOROBYTE_PROCS_JSON:' + ($rows | ConvertTo-Json -Compress))",
          },
          {
            id: "win_unfreeze", icon: "🔁", color: "#ef4444", warn: true,
            title: "Destrabar programas congelados",
            desc: "Encuentra todos los programas sin responder en Windows, fuerza su cierre y los vuelve a abrir automáticamente.",
            engine: "PowerShell", cmdType: "powershell",
            cmdArg: "$hung=@(Get-Process | Where-Object {$_.MainWindowHandle -ne 0 -and -not $_.Responding}); if($hung.Count -eq 0){Write-Output '[OK] No se detectaron programas congelados o sin responder.'}else{foreach($p in $hung){$exe='';try{$exe=$p.Path}catch{}; Write-Output \"[!] Forzando cierre de $($p.ProcessName) (PID $($p.Id))...\"; Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 700; if($exe -and (Test-Path $exe)){Start-Process -FilePath $exe -ErrorAction SilentlyContinue; Write-Output \"[OK] $($p.ProcessName) reiniciado correctamente.\"}else{Write-Output \"[OK] $($p.ProcessName) cerrado correctamente.\"}}}",
          },
          {
            id: "win_proc", icon: "📊", color: "#ec4899",
            title: "Top procesos (CPU / RAM)",
            desc: "Muestra los 15 procesos con mayor uso de CPU y memoria RAM en tiempo real.",
            engine: "PowerShell", cmdType: "diag_processes", cmdArg: "",
          },
          {
            id: "win_services", icon: "⚙️", color: "#f97316",
            title: "Servicios automáticos caídos",
            desc: "Detecta servicios configurados en inicio automático que actualmente están detenidos.",
            engine: "PowerShell", cmdType: "powershell",
            cmdArg: "$s=Get-Service | Where-Object {$_.StartType -eq 'Automatic' -and $_.Status -ne 'Running'} | Select-Object -First 15 Name,DisplayName,Status; if($s){$s | Format-Table -AutoSize}else{Write-Output '[OK] Todos los servicios automáticos están activos.'}",
          },
          {
            id: "win_events", icon: "📋", color: "#ef4444",
            title: "Últimos errores críticos del sistema",
            desc: "Consulta los 8 errores críticos más recientes del Visor de Eventos de Windows.",
            engine: "PowerShell", cmdType: "powershell",
            cmdArg: "Get-WinEvent -FilterHashtable @{LogName='System';Level=1,2} -MaxEvents 8 -ErrorAction SilentlyContinue | Select-Object TimeCreated,ProviderName,Id,@{N='Mensaje';E={$_.Message.Split(\"`n\")[0]}} | Format-Table -Wrap -AutoSize",
          },
          {
            id: "win_sysinfo", icon: "💻", color: "#3b82f6",
            title: "Info del sistema Windows",
            desc: "Edición, compilación, memoria física y fabricante del equipo.",
            engine: "CMD", cmdType: "diag_sysinfo", cmdArg: "",
          },
          {
            id: "win_update", icon: "⬆️", color: "#0f172a", warn: true,
            title: "Actualizar agente Torobyte",
            desc: "Descarga e instala silenciosamente la última versión disponible de Torobyte Remoto en este PC.",
            engine: "Agente", cmdType: "remote_update", cmdArg: "",
          },
        ],
      },
    ],
    linux: [
      {
        category: "Mantenimiento y Sistema (Linux)",
        items: [
          {
            id: "lin_disk", icon: "💾", color: "#f59e0b", featured: true,
            title: "Espacio en discos y memoria",
            desc: "Muestra uso de particiones montadas y memoria RAM/Swap disponible.",
            engine: "Bash", cmdType: "bash", cmdArg: "df -h; echo ''; free -h",
          },
          {
            id: "lin_proc", icon: "📊", color: "#ec4899",
            title: "Top procesos (CPU / RAM)",
            desc: "Muestra los 15 procesos con mayor consumo en el servidor.",
            engine: "Bash", cmdType: "diag_processes", cmdArg: "",
          },
          {
            id: "lin_net", icon: "📡", color: "#0284c7",
            title: "Red / IPs y Ping 8.8.8.8",
            desc: "Lista interfaces de red y comprueba conectividad saliente.",
            engine: "Bash", cmdType: "diag_net", cmdArg: "",
          },
          {
            id: "lin_sys", icon: "💻", color: "#3b82f6",
            title: "Info del sistema y servicios fallidos",
            desc: "Kernel, uptime y unidades systemd con fallo.",
            engine: "Bash", cmdType: "bash", cmdArg: "uname -a; uptime; systemctl --failed --no-pager 2>/dev/null || true",
          },
        ],
      },
    ],
  };

  let diagActiveCategory = "Mantenimiento";
  let diagSearchText = "";
  let lastParsedMaintReport = null;

  const MINIMAL_CAT_SVGS = {
    wrench: `<svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M14.7 6.3a1 1 0 0 0 0 1.4l1.6 1.6a1 1 0 0 0 1.4 0l3.77-3.77a6 6 0 0 1-7.94 7.94l-6.91 6.91a2.12 2.12 0 0 1-3-3l6.91-6.91a6 6 0 0 1 7.94-7.94l-3.76 3.76z"/></svg>`,
    disk: `<svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><ellipse cx="12" cy="5" rx="9" ry="3"/><path d="M21 12c0 1.66-4 3-9 3s-9-1.34-9-3"/><path d="M3 5v14c0 1.66 4 3 9 3s9-1.34 9-3V5"/></svg>`,
    net: `<svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M5 12.55a11 11 0 0 1 14.08 0"/><path d="M1.42 9a16 16 0 0 1 21.16 0"/><path d="M8.53 16.11a6 6 0 0 1 6.95 0"/><line x1="12" y1="20" x2="12.01" y2="20"/></svg>`,
    print: `<svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><polyline points="6 9 6 2 18 2 18 9"/><path d="M6 18H4a2 2 0 0 1-2-2v-5a2 2 0 0 1 2-2h16a2 2 0 0 1 2 2v5a2 2 0 0 1-2 2h-2"/><rect x="6" y="14" width="12" height="8"/></svg>`,
    cpu: `<svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><rect x="4" y="4" width="16" height="16" rx="2"/><rect x="9" y="9" width="6" height="6"/><line x1="9" y1="1" x2="9" y2="4"/><line x1="15" y1="1" x2="15" y2="4"/><line x1="9" y1="20" x2="9" y2="23"/><line x1="15" y1="20" x2="15" y2="23"/></svg>`,
    shield: `<svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M12 22s8-4 8-10V5l-8-3-8 3v7c0 6 8 10 8 10z"/></svg>`,
    refresh: `<svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><polyline points="23 4 23 10 17 10"/><path d="M20.49 15a9 9 0 1 1-2.12-9.36L23 10"/></svg>`,
    upload: `<svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4"/><polyline points="17 8 12 3 7 8"/><line x1="12" y1="3" x2="12" y2="15"/></svg>`,
    code: `<svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><polyline points="16 18 22 12 16 6"/><polyline points="8 6 2 12 8 18"/></svg>`,
    bolt: `<svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><polygon points="13 2 3 14 12 14 11 22 21 10 12 10 13 2"/></svg>`,
    folder: `<svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M22 19a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2h5l2 3h9a2 2 0 0 1 2 2z"/></svg>`,
    star: `<svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><polygon points="12 2 15.09 8.26 22 9.27 17 14.14 18.18 21.02 12 17.77 5.82 21.02 7 14.14 2 9.27 8.91 8.26 12 2"/></svg>`,
  };

  function iconForKind(k) {
    const keys = ["bolt", "disk", "net", "print", "cpu", "shield", "refresh", "upload"];
    return MINIMAL_CAT_SVGS[keys[Number(k) || 0] || "bolt"];
  }

  function engineLabelForType(ct) {
    if (ct === "powershell") return "PowerShell";
    if (ct === "bash") return "Zsh / Bash";
    if (ct === "shell" || ct === "cmd") return "CMD / Shell";
    if (ct === "remote_update") return "Agente";
    return "Nativo";
  }

  function renderDiagNativeActions(osKind) {
    const host = $("diag-native-grid");
    const customWrap = $("diag-custom-scripts-wrap");
    if (!host) return;
    host.replaceChildren();
    if (customWrap) {
      customWrap.classList.toggle("hidden", true);
    }
    const allItems = [];
    if (Array.isArray(savedScriptsCache) && savedScriptsCache.length > 0) {
      for (const s of savedScriptsCache) {
        if (s.enabled === false) continue;
        const tgt = String(s.os_target || "all").toLowerCase();
        if (tgt !== "all" && tgt !== osKind) continue;
        allItems.push({
          id: String(s.id),
          icon: iconForKind(s.icon_kind),
          color: s.color_hex || "#0ea5e9",
          title: s.name,
          desc: s.description || s.command_text || "",
          engine: engineLabelForType(s.command_type),
          cmdType: s.command_type || "shell",
          cmdArg: s.command_text || "",
          warn: !!s.warn_confirm,
          catGroup: s.category || "Personalizado",
        });
      }
    } else {
      const groups = DIAG_NATIVE_CATALOG[osKind] || DIAG_NATIVE_CATALOG.windows;
      for (const g of groups) {
        for (const item of g.items) {
          allItems.push({ ...item, catGroup: g.category });
        }
      }
    }
    const q = diagSearchText.trim().toLowerCase();
    const matchCategory = (item) => {
      if (q) {
        return `${item.title} ${item.desc} ${item.catGroup} ${item.engine}`.toLowerCase().includes(q);
      }
      if (diagActiveCategory === "Mantenimiento") return true;
      const g = `${item.catGroup} ${item.title} ${item.desc}`.toLowerCase();
      if (diagActiveCategory === "Personalizado") return item.catGroup === "Personalizado";
      if (diagActiveCategory === "Sistema") return item.catGroup === "Sistema" || g.includes("sistema") || g.includes("procesos") || g.includes("hardware") || g.includes("finder") || g.includes("explorador") || g.includes("servicios");
      if (diagActiveCategory === "Red") return item.catGroup === "Red" || g.includes("red") || g.includes("dns") || g.includes("ping") || g.includes("wi-fi") || g.includes("ip");
      if (diagActiveCategory === "Impresión") return item.catGroup === "Impresión" || g.includes("impres") || g.includes("spooler") || g.includes("cups");
      if (diagActiveCategory === "Disco") return item.catGroup === "Disco" || g.includes("disco") || g.includes("carpeta") || g.includes("espacio") || g.includes("smart");
      if (diagActiveCategory === "Seguridad") return item.catGroup === "Salud" || item.catGroup === "Agente" || g.includes("salud") || g.includes("dism") || g.includes("errores") || g.includes("actualizar");
      return true;
    };
    const filtered = allItems.filter(matchCategory);
    if (!filtered.length) {
      host.innerHTML = `<div style="font-size:11.5px;color:#64748b;padding:8px;">No se encontraron comandos activos para este filtro.</div>`;
      return;
    }
    for (const item of filtered) {
      const card = document.createElement("div");
      card.className = "dm-cmd-card";
      card.innerHTML = `
        <div class="dm-cmd-ico" style="background:${item.color}24;color:${item.color};">${item.icon}</div>
        <div class="dm-cmd-body">
          <strong>${item.title}</strong>
          <small>${item.desc}</small>
        </div>
        <button type="button" class="btn primary sm">▶ Ejecutar</button>
      `;
      card.addEventListener("click", () => confirmAndRunDiagAction(item));
      host.append(card);
    }
  }

  document.querySelectorAll("[data-diag-cat]").forEach((btn) => {
    btn.addEventListener("click", () => {
      diagActiveCategory = btn.getAttribute("data-diag-cat") || "Mantenimiento";
      document.querySelectorAll("[data-diag-cat]").forEach((b) => b.classList.toggle("active", b === btn));
      renderDiagNativeActions(diagDetectedOs || "windows");
    });
  });
  $("diag-cmd-search")?.addEventListener("input", (e) => {
    diagSearchText = String(e.target.value || "");
    renderDiagNativeActions(diagDetectedOs || "windows");
  });
  $("diag-expand-btn")?.addEventListener("click", () => {
    $("diag-modal-shell")?.classList.toggle("expanded");
  });
  $("diag-quick-btn")?.addEventListener("click", (ev) => {
    ev.stopPropagation();
    $("diag-quick-menu")?.classList.toggle("hidden");
  });
  document.addEventListener("click", () => {
    $("diag-quick-menu")?.classList.add("hidden");
  });
  $("diag-quick-maint")?.addEventListener("click", () => {
    const item = (DIAG_NATIVE_CATALOG[diagDetectedOs] || DIAG_NATIVE_CATALOG.windows)[0].items[0];
    confirmAndRunDiagAction(item);
  });
  $("diag-quick-update")?.addEventListener("click", () => {
    confirmAndRunDiagAction({
      icon: "⬆️", title: "Actualizar agente Torobyte", warn: true, engine: "Agente",
      desc: "Descarga e instala silenciosamente la última versión disponible en este equipo.",
      cmdType: "remote_update", cmdArg: "",
    });
  });
  $("diag-quick-expand")?.addEventListener("click", () => {
    $("diag-modal-shell")?.classList.toggle("expanded");
  });
  $("diag-dl-report-btn")?.addEventListener("click", () => {
    if (lastParsedMaintReport) {
      downloadMaintHtmlReport(lastParsedMaintReport);
      return;
    }
    const txt = $("diag-prog-preview")?.textContent || "";
    if (!txt) return;
    const blob = new Blob([txt], { type: "text/plain;charset=utf-8" });
    const url = URL.createObjectURL(blob);
    const a = document.createElement("a");
    a.href = url;
    a.download = `diagnostico-${String(diagDeviceName || "equipo").replace(/[^a-zA-Z0-9_-]+/g, "_")}.txt`;
    a.click();
    setTimeout(() => URL.revokeObjectURL(url), 4000);
  });
  document.querySelectorAll("[data-dm-tab]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const tab = btn.getAttribute("data-dm-tab");
      if (tab === "sysinfo" || tab === "processes" || tab === "services") {
        const label = tab === "sysinfo" ? "Información del equipo" : (tab === "processes" ? "Procesos en ejecución" : "Servicios / Red");
        if (!window.confirm(`¿Consultar «${label}» en ${diagDeviceName}? (Se ejecutará en segundo plano sin mostrar ventana al cliente)`)) return;
      }
      document.querySelectorAll("[data-dm-tab]").forEach((b) => b.classList.toggle("active", b === btn));
      $("form-diag-shell")?.classList.toggle("hidden", tab !== "shell");
      if (tab === "sysinfo") queueDiagCommand("diag_sysinfo", "", { icon: "💻", title: "Información del equipo" });
      if (tab === "processes") queueDiagCommand("diag_processes", "", { icon: "📊", title: "Top procesos (CPU / RAM)" });
      if (tab === "services") queueDiagCommand("diag_net", "", { icon: "📡", title: "Diagnóstico Red / IPs" });
    });
  });

  function confirmAndRunDiagAction(item) {
    if (!item || !diagDeviceId) return;
    pendingDiagConfirm = item;
    if ($("dc-icon")) $("dc-icon").textContent = item.icon || "⚡";
    if ($("dc-title")) $("dc-title").textContent = item.title || "Ejecutar acción";
    if ($("dc-target")) {
      const osLbl = diagDetectedOs === "macos" ? "macOS" : (diagDetectedOs === "linux" ? "Linux" : "Windows");
      $("dc-target").textContent = `Equipo destino: ${diagDeviceName} (${osLbl})`;
    }
    if ($("dc-desc")) $("dc-desc").textContent = item.desc || "Se ejecutará este comando en segundo plano en el equipo remoto.";
    if ($("dc-engine")) $("dc-engine").textContent = item.engine || item.cmdType || "shell";
    const safety = $("dc-safety");
    if (safety) {
      safety.className = "diag-safety-pill " + (item.warn ? "warn" : "safe");
      safety.textContent = item.warn ? "⚠ Reinicia servicio o actualiza agente" : "✓ Ejecución segura en segundo plano";
    }
    $("modal-diag-confirm")?.classList.remove("hidden");
  }

  $("dc-cancel")?.addEventListener("click", () => {
    pendingDiagConfirm = null;
    $("modal-diag-confirm")?.classList.add("hidden");
  });
  $("dc-ok")?.addEventListener("click", async () => {
    const item = pendingDiagConfirm;
    pendingDiagConfirm = null;
    $("modal-diag-confirm")?.classList.add("hidden");
    if (!item) return;
    await queueDiagCommand(item.cmdType, item.cmdArg || "", item);
  });

  function parseMaintReport(output) {
    const raw = String(output || "");
    const m = raw.match(/TOROBYTE_MAINT_JSON:(\{[\s\S]*?\})(?:\r?\n|$)/);
    if (!m) return null;
    try {
      const obj = JSON.parse(m[1]);
      return obj && typeof obj === "object" ? obj : null;
    } catch (_) {
      return null;
    }
  }

  function downloadMaintHtmlReport(rep) {
    const freedTxt = rep.freed_mb >= 1024 ? `${(rep.freed_mb / 1024).toFixed(2)} GB` : `${rep.freed_mb || 0} MB`;
    const stepsHtml = (rep.steps || []).map((s) =>
      `<tr><td style="padding:8px 10px;border-bottom:1px solid #e2e8f0;">${s.ok ? "✅" : "⚠️"} ${String(s.name || "").replace(/</g, "&lt;")}</td><td style="padding:8px 10px;border-bottom:1px solid #e2e8f0;text-align:right;font-weight:700;color:#0284c7;">${String(s.detail || "OK").replace(/</g, "&lt;")}</td></tr>`
    ).join("");
    const startupHtml = (rep.startup || []).length
      ? (rep.startup || []).map((x) => `<span style="display:inline-block;padding:4px 10px;margin:3px;border-radius:999px;background:#f1f5f9;border:1px solid #cbd5e1;font-size:12px;">${String(x).replace(/</g, "&lt;")}</span>`).join("")
      : "<span style='color:#64748b;font-size:12px;'>Sin programas adicionales detectados en el inicio.</span>";
    const nowStr = new Date().toLocaleString();
    const html = `<!doctype html><html lang="es"><head><meta charset="utf-8"><title>Reporte de Mantención — ${diagDeviceName}</title></head>
<body style="font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;background:#f8fafc;color:#0f172a;padding:28px;">
  <div style="max-width:740px;margin:0 auto;background:#fff;border:1px solid #e2e8f0;border-radius:16px;overflow:hidden;box-shadow:0 12px 32px rgba(15,23,42,.08);">
    <div style="background:linear-gradient(135deg,#071734,#0284c7);color:#fff;padding:22px 26px;">
      <div style="font-size:12px;opacity:.85;text-transform:uppercase;letter-spacing:.08em;">Torobyte Remoto · Reporte Ejecutivo de Mantención</div>
      <h1 style="margin:6px 0 4px;font-size:22px;">${String(diagDeviceName || "").replace(/</g, "&lt;")} (${String(rep.os || "").replace(/</g, "&lt;")})</h1>
      <div style="font-size:12.5px;opacity:.9;">ID ${formatId(diagDeviceId)} · Fecha: ${nowStr}</div>
    </div>
    <div style="padding:22px 26px;">
      <div style="display:grid;grid-template-columns:repeat(3,1fr);gap:12px;margin-bottom:18px;">
        <div style="padding:14px;border-radius:12px;background:#ecfdf5;border:1px solid #a7f3d0;"><div style="font-size:11px;color:#047857;font-weight:700;">ESPACIO LIBERADO</div><div style="font-size:22px;font-weight:800;color:#059669;margin-top:4px;">+${freedTxt}</div></div>
        <div style="padding:14px;border-radius:12px;background:#f0f9ff;border:1px solid #bae6fd;"><div style="font-size:11px;color:#0369a1;font-weight:700;">DISCO LIBRE ACTUAL</div><div style="font-size:22px;font-weight:800;color:#0284c7;margin-top:4px;">${rep.free_gb || 0} GB</div><div style="font-size:11px;color:#64748b;">Uso total: ${rep.disk_pct || 0}%</div></div>
        <div style="padding:14px;border-radius:12px;background:#f8fafc;border:1px solid #e2e8f0;"><div style="font-size:11px;color:#475569;font-weight:700;">TAREAS COMPLETADAS</div><div style="font-size:22px;font-weight:800;color:#0f172a;margin-top:4px;">${(rep.steps || []).filter((s) => s.ok).length} / ${(rep.steps || []).length}</div></div>
      </div>
      <h3 style="margin:0 0 8px;font-size:14px;">Detalle de optimizaciones ejecutadas</h3>
      <table style="width:100%;border-collapse:collapse;font-size:13px;margin-bottom:18px;">${stepsHtml}</table>
      <h3 style="margin:0 0 8px;font-size:14px;">Programas detectados al inicio del sistema</h3>
      <div>${startupHtml}</div>
    </div>
  </div>
</body></html>`;
    const blob = new Blob([html], { type: "text/html;charset=utf-8" });
    const url = URL.createObjectURL(blob);
    const a = document.createElement("a");
    a.href = url;
    a.download = `reporte-mantencion-${String(diagDeviceName || "equipo").replace(/[^a-zA-Z0-9_-]+/g, "_")}.html`;
    a.click();
    setTimeout(() => URL.revokeObjectURL(url), 4000);
  }

  function renderMaintVisualCard(container, rep) {
    if (!container || !rep) return;
    const freedTxt = rep.freed_mb >= 1024 ? `${(rep.freed_mb / 1024).toFixed(2)} GB` : `${rep.freed_mb || 0} MB`;
    const okCount = (rep.steps || []).filter((s) => s.ok).length;
    const totalCount = (rep.steps || []).length;
    const diskCls = (rep.disk_pct || 0) >= 85 ? "amber" : "blue";
    const stepsHtml = (rep.steps || []).map((s) => `
      <div class="maint-step-row">
        <div class="maint-step-left">
          <span class="maint-step-check">${s.ok ? "✓" : "!"}</span>
          <span style="overflow:hidden;text-overflow:ellipsis;white-space:nowrap;">${String(s.name || "").replace(/</g, "&lt;")}</span>
        </div>
        <span class="maint-step-detail">${String(s.detail || "OK").replace(/</g, "&lt;")}</span>
      </div>
    `).join("");
    const startupHtml = (rep.startup || []).length
      ? `<div style="font-size:11px;font-weight:700;color:var(--muted);margin-top:2px;">Programas en el inicio del sistema (${rep.startup.length}):</div>
         <div class="maint-startup-wrap">${rep.startup.map((x) => `<span class="maint-chip">${String(x).replace(/</g, "&lt;")}</span>`).join("")}</div>`
      : "";
    container.innerHTML = `
      <div class="maint-report-card">
        <div class="maint-kpi-grid">
          <div class="maint-kpi green"><small>Espacio liberado</small><strong>+${freedTxt}</strong></div>
          <div class="maint-kpi ${diskCls}"><small>Disco libre actual</small><strong>${rep.free_gb || 0} GB (${rep.disk_pct || 0}%)</strong></div>
          <div class="maint-kpi"><small>Tareas completadas</small><strong>${okCount} / ${totalCount} OK</strong></div>
        </div>
        <div class="maint-steps-grid">${stepsHtml}</div>
        ${startupHtml}
        <div class="maint-rep-footer">
          <span style="font-size:11.5px;color:var(--muted);">Mantención profunda completada en ${String(rep.os || "equipo").replace(/</g, "&lt;")}</span>
          <button type="button" class="btn primary sm js-dl-maint-report">📄 Descargar reporte visual</button>
        </div>
      </div>
    `;
    container.querySelector(".js-dl-maint-report")?.addEventListener("click", () => downloadMaintHtmlReport(rep));
  }

  let diagShowRawConsole = false;
  $("diag-toggle-raw-btn")?.addEventListener("click", () => {
    diagShowRawConsole = !diagShowRawConsole;
    const vis = $("diag-prog-visual");
    const prev = $("diag-prog-preview");
    const btn = $("diag-toggle-raw-btn");
    if (vis && prev) {
      vis.classList.toggle("hidden", diagShowRawConsole);
      prev.classList.toggle("hidden", !diagShowRawConsole);
    }
    if (btn) btn.innerHTML = diagShowRawConsole ? "<span>✦ Vista visual</span>" : "<span>&gt;_ Consola</span>";
  });

  function renderStructuredDiagVisual(container, rawOutput) {
    if (!container || !rawOutput) return false;
    const text = String(rawOutput);
    const sysM = text.match(/TOROBYTE_SYS_JSON:(\{[^\r\n]*\})/);
    if (sysM) {
      try {
        const d = JSON.parse(sysM[1]);
        const disks = Array.isArray(d.disks) ? d.disks : [];
        const disksHtml = disks.map((dk) => {
          const pct = Math.max(0, Math.min(100, Number(dk.pct || 0)));
          const cls = pct >= 90 ? "crit" : (pct >= 75 ? "warn" : "");
          return `<div class="dv-disk-row">
            <div class="dv-disk-top"><span>${dcatEsc(dk.name || "Disco")}</span><span>${dk.free_gb ?? 0} GB libres de ${dk.total_gb ?? 0} GB (${pct}% usado)</span></div>
            <div class="dv-bar-track"><div class="dv-bar-fill ${cls}" style="width:${pct}%;"></div></div>
          </div>`;
        }).join("");
        container.innerHTML = `<div class="dv-wrap">
          <div class="dv-cards">
            <div class="dv-card"><small>Sistema Operativo</small><strong title="${dcatEsc(d.os)}">${dcatEsc(d.os || "—")}</strong></div>
            <div class="dv-card"><small>Equipo / Modelo</small><strong title="${dcatEsc(d.model || d.hostname)}">${dcatEsc(d.model || d.hostname || "—")}</strong></div>
            <div class="dv-card"><small>Procesador (CPU)</small><strong title="${dcatEsc(d.cpu)}">${dcatEsc(d.cpu || "—")}</strong></div>
            <div class="dv-card"><small>Memoria RAM</small><strong>${d.ram_used_gb ? `${d.ram_used_gb} / ` : ""}${d.ram_total_gb ?? 0} GB</strong></div>
            <div class="dv-card"><small>Tiempo encendido</small><strong>${dcatEsc(d.uptime || "—")}</strong></div>
          </div>
          ${disksHtml ? `<div class="dv-section-title">Almacenamiento</div>${disksHtml}` : ""}
        </div>`;
        return true;
      } catch (_) {}
    }
    const procM = text.match(/TOROBYTE_PROC_JSON:(\{[^\r\n]*\})/);
    if (procM) {
      try {
        const d = JSON.parse(procM[1]);
        const items = Array.isArray(d.items) ? d.items : [];
        const isWin = String(d.os || "").toLowerCase().includes("win");
        const rowsHtml = items.map((p) => {
          const frozen = String(p.status || "").toUpperCase() === "CONGELADO";
          return `<tr>
            <td style="font-family:monospace;">${Number(p.pid || 0)}</td>
            <td><strong>${dcatEsc(p.name || "proceso")}</strong></td>
            <td>${Number(p.cpu || 0).toFixed(1)}</td>
            <td>${Number(p.ram_mb || 0).toFixed(1)} MB</td>
            <td><span class="diag-proc-badge ${frozen ? "frozen" : "ok"}">${frozen ? "CONGELADO" : "OK"}</span></td>
            <td style="text-align:right;"><button type="button" class="dv-kill-btn" data-dv-kill-pid="${Number(p.pid || 0)}" data-dv-kill-name="${dcatEsc(p.name || "")}" data-dv-kill-win="${isWin ? "1" : "0"}">✕ Finalizar</button></td>
          </tr>`;
        }).join("");
        container.innerHTML = `<div class="dv-wrap">
          <div style="overflow-x:auto;">
            <table class="dv-proc-table">
              <thead><tr><th>PID</th><th>Proceso</th><th>CPU</th><th>RAM</th><th>Estado</th><th style="text-align:right;">Acción</th></tr></thead>
              <tbody>${rowsHtml || '<tr><td colspan="6" style="text-align:center;color:var(--muted);">Sin procesos listados</td></tr>'}</tbody>
            </table>
          </div>
        </div>`;
        container.querySelectorAll("[data-dv-kill-pid]").forEach((b) => {
          b.addEventListener("click", () => {
            const pid = Number(b.getAttribute("data-dv-kill-pid") || 0);
            const pname = b.getAttribute("data-dv-kill-name") || "proceso";
            const win = b.getAttribute("data-dv-kill-win") === "1";
            if (!pid) return;
            if (!window.confirm(`¿Finalizar el proceso «${pname}» (PID ${pid}) en ${diagDeviceName}?`)) return;
            queueDiagCommand(
              win ? "powershell" : "bash",
              win ? `Stop-Process -Id ${pid} -Force; Write-Output '[OK] Proceso ${pname.replace(/'/g, "")} (PID ${pid}) finalizado.'`
                  : `kill -9 ${pid} && echo '[OK] Proceso ${pname.replace(/'/g, "")} (PID ${pid}) finalizado.'`,
              { icon: "✕", title: `Finalizar ${pname} (PID ${pid})` }
            );
          });
        });
        return true;
      } catch (_) {}
    }
    const netM = text.match(/TOROBYTE_NET_JSON:(\{[^\r\n]*\})/);
    if (netM) {
      try {
        const d = JSON.parse(netM[1]);
        const adapters = Array.isArray(d.adapters) ? d.adapters : [];
        const cardsHtml = adapters.map((a) => `
          <div class="dv-net-card">
            <div class="dv-net-head">
              <strong>${dcatEsc(a.name || "Adaptador")}</strong>
              <div style="display:flex;gap:6px;align-items:center;">
                <span class="diag-status-badge ok">${dcatEsc(a.status || "Up")}</span>
                ${a.ip ? `<button type="button" class="dv-copy-mini" data-dv-copy="${dcatEsc(a.ip)}">Copiar IP</button>` : ""}
              </div>
            </div>
            <div class="dv-net-grid">
              <div><small>Dirección IP</small><strong>${dcatEsc(a.ip || "—")}</strong></div>
              <div><small>Puerta de enlace</small><strong>${dcatEsc(a.gw || "—")}</strong></div>
              <div><small>DNS</small><strong>${dcatEsc(a.dns || "—")}</strong></div>
              <div><small>MAC</small><strong style="font-family:monospace;">${dcatEsc(a.mac || "—")}</strong></div>
            </div>
          </div>`).join("");
        container.innerHTML = `<div class="dv-wrap">${cardsHtml || '<div style="font-size:12px;color:var(--muted);">No se detectaron adaptadores activos.</div>'}</div>`;
        container.querySelectorAll("[data-dv-copy]").forEach((b) => {
          b.addEventListener("click", async () => {
            try {
              await navigator.clipboard.writeText(b.getAttribute("data-dv-copy") || "");
              b.textContent = "✓ Copiada";
              setTimeout(() => { b.textContent = "Copiar IP"; }, 1500);
            } catch (_) {}
          });
        });
        return true;
      } catch (_) {}
    }
    return false;
  }

  function updateDiagProgressPanel(cmds) {
    const panel = $("diag-exec-progress");
    if (!panel || !activeDiagCmdId) return;
    const match = (cmds || []).find((c) => Number(c.id) === Number(activeDiagCmdId));
    if (!match) return;
    const elapsed = Math.max(1, Math.round((Date.now() - activeDiagStartedAt) / 1000));
    const fill = $("diag-prog-fill");
    const badge = $("diag-prog-badge");
    const sub = $("diag-prog-sub");
    const prev = $("diag-prog-preview");
    const vis = $("diag-prog-visual");
    const copyBtn = $("diag-prog-copy");
    panel.classList.remove("hidden", "done", "fail");
    if (match.status === "pending") {
      if (fill) fill.style.width = "35%";
      if (badge) { badge.className = "diag-status-badge run"; badge.textContent = `⟳ Enviado (${elapsed}s)`; }
      if (sub) sub.textContent = "Esperando que el agente remoto tome la orden...";
    } else if (match.status === "running") {
      if (fill) fill.style.width = "72%";
      if (badge) { badge.className = "diag-status-badge run"; badge.textContent = `⟳ Ejecutando (${elapsed}s)`; }
      if (sub) sub.textContent = "Ejecutando en segundo plano en el equipo remoto...";
    } else if (match.status === "completed") {
      panel.classList.add("done");
      if (fill) fill.style.width = "100%";
      if (badge) { badge.className = "diag-status-badge ok"; badge.textContent = `✓ Completado (${elapsed}s)`; }
      if (sub) sub.textContent = "Finalizado correctamente en el equipo remoto.";
      const rep = parseMaintReport(match.output);
      const rawClean = (match.output || "(Sin salida de texto)")
        .replace(/TOROBYTE_(MAINT|SYS|PROC|NET)_JSON:[^\r\n]*/g, "")
        .trim();
      const rawBtn = $("diag-toggle-raw-btn");
      if (rep && vis) {
        lastParsedMaintReport = rep;
        $("diag-dl-report-btn")?.classList.remove("hidden");
        renderMaintVisualCard(vis, rep);
        diagShowRawConsole = false;
        vis.classList.remove("hidden");
        rawBtn?.classList.remove("hidden");
        if (rawBtn) rawBtn.innerHTML = "<span>&gt;_ Consola</span>";
        if (prev) {
          prev.textContent = rawClean;
          prev.classList.add("hidden");
        }
      } else if (vis && renderStructuredDiagVisual(vis, match.output)) {
        diagShowRawConsole = false;
        vis.classList.remove("hidden");
        rawBtn?.classList.remove("hidden");
        if (rawBtn) rawBtn.innerHTML = "<span>&gt;_ Consola</span>";
        if (prev) {
          prev.textContent = rawClean;
          prev.classList.add("hidden");
        }
      } else if (prev) {
        if (vis) vis.classList.add("hidden");
        rawBtn?.classList.add("hidden");
        prev.textContent = rawClean;
        prev.classList.remove("hidden");
      }
      copyBtn?.classList.remove("hidden");
      activeDiagCmdId = 0;
    } else if (match.status === "failed") {
      panel.classList.add("fail");
      if (fill) fill.style.width = "100%";
      if (badge) { badge.className = "diag-status-badge err"; badge.textContent = `✕ Error (${elapsed}s)`; }
      if (sub) sub.textContent = "El comando devolvió un error en el equipo remoto.";
      if (vis) vis.classList.add("hidden");
      if (prev) {
        prev.textContent = (match.output || "(Sin detalle del error)").trim();
        prev.classList.remove("hidden");
      }
      copyBtn?.classList.remove("hidden");
      activeDiagCmdId = 0;
    }
  }
  $("diag-prog-copy")?.addEventListener("click", async () => {
    const txt = $("diag-prog-preview")?.textContent || "";
    if (!txt) return;
    try {
      await navigator.clipboard.writeText(txt);
      $("diag-prog-copy").textContent = "✓ Copiado";
      setTimeout(() => { if ($("diag-prog-copy")) $("diag-prog-copy").textContent = "Copiar salida"; }, 1800);
    } catch (_) {}
  });

  async function refreshDiagnostics() {
    if (!diagDeviceId) return;
    try {
      const data = await api(`/api/account/devices/${diagDeviceId}/diagnostics`);
      const tel = data.telemetry;
      renderDiagKpisAndVisuals(tel, data.online);
      const listEl = $("diag-cmd-list");
      listEl.replaceChildren();
      const histEl = $("diag-history-cards");
      if (histEl) histEl.replaceChildren();
      const cmds = data.commands || [];
      updateDiagProgressPanel(cmds);
      // Populate visual process / ping cards from latest completed command outputs
      const lastMaint = cmds.find((c) => c.command_type === "maint_full" && c.status === "completed" && c.output);
      if (lastMaint && $("diag-v-storage")) {
        const rep = parseMaintReport(lastMaint.output);
        if (rep) renderMaintVisualCard($("diag-v-storage"), rep);
      }
      const lastProcJsonCmd = cmds.find((c) => c.status === "completed" && c.output && String(c.output).includes("TOROBYTE_PROCS_JSON:"));
      const lastProc = cmds.find((c) => c.command_type === "diag_processes" && c.status === "completed" && c.output);
      if ($("diag-v-processes")) {
        let renderedProcs = false;
        if (lastProcJsonCmd) {
          const m = String(lastProcJsonCmd.output).match(/TOROBYTE_PROCS_JSON:(\[.*\]|\{.*\})/);
          if (m) {
            try {
              const parsed = JSON.parse(m[1]);
              const rows = Array.isArray(parsed) ? parsed : [parsed];
              if (rows.length) {
                const osKey = diagDetectedOs || "windows";
                const frozenCnt = rows.filter((r) => r && r.responding === false).length;
                const headHtml = `<div class="diag-proc-summary"><span>${rows.length} programas detectados</span><span class="diag-proc-badge ${frozenCnt ? "frozen" : "ok"}">${frozenCnt ? `⚠ ${frozenCnt} congelado(s)` : "✓ Todos respondiendo"}</span></div>`;
                const listHtml = rows.map((r) => {
                  const pid = Number(r.pid || 0);
                  const name = String(r.name || "proceso").replace(/</g, "&lt;");
                  const title = String(r.title || "").replace(/</g, "&lt;");
                  const ram = r.ram_mb != null ? `${r.ram_mb} ${osKey === "macos" ? "% RAM" : "MB"}` : "";
                  const frozen = r.responding === false;
                  const pathEnc = encodeURIComponent(String(r.path || ""));
                  const nameEnc = encodeURIComponent(String(r.name || ""));
                  return `<div class="diag-proc-row ${frozen ? "is-frozen" : ""}">
                    <div class="diag-proc-main">
                      <div class="diag-proc-name"><span class="diag-proc-badge ${frozen ? "frozen" : "ok"}">${frozen ? "⚠ CONGELADO" : "OK"}</span><strong>${name}</strong><span class="diag-proc-pid">PID ${pid}${ram ? ` · ${ram}` : ""}</span></div>
                      ${title ? `<div class="diag-proc-title">${title}</div>` : ""}
                    </div>
                    <div class="diag-proc-actions">
                      <button type="button" class="diag-proc-btn restart" data-proc-action="restart" data-pid="${pid}" data-name="${nameEnc}" data-path="${pathEnc}" title="Forzar cierre y volver a abrir">↻ Reiniciar</button>
                      <button type="button" class="diag-proc-btn kill" data-proc-action="kill" data-pid="${pid}" data-name="${nameEnc}" title="Forzar cierre del proceso">✕ Cerrar</button>
                    </div>
                  </div>`;
                }).join("");
                $("diag-v-processes").innerHTML = `${headHtml}<div class="diag-proc-list">${listHtml}</div>`;
                $("diag-v-processes").querySelectorAll("button[data-proc-action]").forEach((btn) => {
                  btn.addEventListener("click", () => {
                    const act = btn.getAttribute("data-proc-action");
                    const pid = Number(btn.getAttribute("data-pid") || 0);
                    const pName = decodeURIComponent(btn.getAttribute("data-name") || "proceso");
                    const pPath = decodeURIComponent(btn.getAttribute("data-path") || "");
                    if (!pid) return;
                    const isWin = (diagDetectedOs || "windows") === "windows";
                    const escWin = pPath.replace(/'/g, "''");
                    const escSh = pPath.replace(/'/g, "'\\''");
                    if (act === "kill") {
                      openDiagConfirm({
                        icon: "✕", color: "#ef4444", warn: true,
                        title: `Forzar cierre: ${pName} (PID ${pid})`,
                        desc: `Se terminará inmediatamente el proceso ${pName} (PID ${pid}) en el equipo remoto.`,
                        engine: isWin ? "PowerShell" : "Zsh / Bash",
                        cmdType: isWin ? "powershell" : "bash",
                        cmdArg: isWin
                          ? `Stop-Process -Id ${pid} -Force; Write-Output '[OK] Proceso ${pName.replace(/'/g, "")} (PID ${pid}) cerrado.'`
                          : `kill -9 ${pid} && echo '[OK] Proceso ${pName.replace(/'/g, "")} (PID ${pid}) cerrado.'`,
                      });
                    } else {
                      openDiagConfirm({
                        icon: "↻", color: "#0ea5e9", warn: true,
                        title: `Reiniciar programa: ${pName}`,
                        desc: `Se forzará el cierre de ${pName} (PID ${pid}) y se volverá a abrir automáticamente.`,
                        engine: isWin ? "PowerShell" : "Zsh / Bash",
                        cmdType: isWin ? "powershell" : "bash",
                        cmdArg: isWin
                          ? `Stop-Process -Id ${pid} -Force -ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 700; ${escWin ? `Start-Process -FilePath '${escWin}';` : ""} Write-Output '[OK] ${pName.replace(/'/g, "")} reiniciado correctamente.'`
                          : `kill -9 ${pid} 2>/dev/null || true; sleep 1; ${escSh ? `open '${escSh}' && ` : ""}echo '[OK] ${pName.replace(/'/g, "")} reiniciado correctamente.'`,
                      });
                    }
                  });
                });
                renderedProcs = true;
              }
            } catch (_) {}
          }
        }
        if (!renderedProcs && lastProc) {
          const lines = String(lastProc.output).split(/\r?\n/).filter((l) => l.trim()).slice(0, 12);
          $("diag-v-processes").innerHTML = `<pre style="margin:0;font-size:11px;white-space:pre-wrap;color:var(--text);">${lines.join("\n").replace(/</g, "&lt;")}</pre>`;
        }
      }
      const lastPing = cmds.find((c) => c.command_type === "diag_ping" && c.status === "completed" && c.output);
      if (lastPing && $("diag-v-network")) {
        const okPing = /TTL=|ttl=|bytes from|Respuesta desde/i.test(lastPing.output);
        $("diag-v-network").insertAdjacentHTML("beforeend",
          `<div class="diag-ping-pill ${okPing ? "ok" : "warn"}"><span>Ping 8.8.8.8</span><strong>${okPing ? "✓ Éxito" : "Revisar"}</strong></div>`);
      }
      if (!cmds.length) {
        const p = document.createElement("p");
        p.style.cssText = "font-size:12px;color:#94a3b8;text-align:center;";
        p.textContent = "Usa los botones superiores para actualizar el agente o ejecutar diagnósticos sin abrir el escritorio.";
        listEl.append(p);
        if (histEl) histEl.append(p.cloneNode(true));
      } else {
        for (const c of cmds) {
          const item = document.createElement("div");
          item.className = "diag-cmd-item";
          const head = document.createElement("div");
          head.className = "diag-cmd-head";
          head.textContent = `#${c.id} · ${c.command_type}${c.command_arg ? " " + c.command_arg : ""} · [${c.status}] · por ${c.requested_by}`;
          const pre = document.createElement("pre");
          pre.className = "diag-cmd-out";
          pre.textContent = c.output || (c.status === "pending" ? "Esperando respuesta en tiempo real..." : c.status === "running" ? "Ejecutando en el equipo remoto..." : "(sin salida)");
          item.append(head, pre);
          listEl.append(item);
          if (histEl) {
            const hrow = document.createElement("div");
            hrow.className = "diag-hist-row";
            const badgeCls = c.status === "completed" ? "ok" : (c.status === "failed" ? "err" : "run");
            const badgeTxt = c.status === "completed" ? "Completado" : (c.status === "failed" ? "Error" : "En curso");
            const dotIco = c.status === "completed" ? "✓" : (c.status === "failed" ? "✕" : "⟳");
            const niceNames = {
              maint_full: "Mantención completa",
              diag_sysinfo: "Información del equipo",
              diag_processes: "Top procesos (CPU / RAM)",
              diag_net: "Diagnóstico Red / IPs",
              diag_ping: "Ping 8.8.8.8",
              remote_update: "Actualizar agente",
            };
            const label = niceNames[c.command_type] || (c.command_arg ? String(c.command_arg).slice(0, 38) : c.command_type);
            const tStr = c.created_at ? new Date(Number(c.created_at) * 1000).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" }) : "";
            hrow.innerHTML = `<span class="diag-hist-dot ${badgeCls}">${dotIco}</span><strong>${String(label).replace(/</g, "&lt;")}</strong><span class="diag-status-badge ${badgeCls}">${badgeTxt}</span><span style="font-size:10.5px;color:var(--dm-muted);white-space:nowrap;">${tStr}</span>`;
            histEl.append(hrow);
          }
        }
      }
    } catch (err) {
      $("diag-alert").textContent = translateError(err.message);
      $("diag-alert").className = "alert error";
    }
  }
  function openDiagnosticsModal(deviceId, name) {
    diagDeviceId = String(deviceId || "").replace(/\D/g, "");
    diagDeviceName = name || formatId(diagDeviceId);
    $("diag-title").textContent = `Diagnóstico · ${diagDeviceName}`;
    $("diag-subtitle").textContent = `ID ${formatId(diagDeviceId)} · Telemetría en vivo y acciones remotas`;
    $("diag-alert").className = "alert hidden";
    // Immediately render cached KPI cards (0ms instant display before live fetch returns)
    let cachedDev = null;
    for (const f of folders) {
      for (const dd of f.devices || []) {
        if (String(dd.device_id || "").replace(/\D/g, "") === diagDeviceId) { cachedDev = dd; break; }
      }
      if (cachedDev) break;
    }
    if (cachedDev) renderDiagKpisAndVisuals(cachedDev.telemetry || null, Boolean(cachedDev.online));
    const isViewer = session?.user?.role === "viewer";
    $("diag-actions-bar")?.classList.toggle("hidden", isViewer);
    $("form-diag-shell")?.classList.add("hidden");
    document.querySelectorAll("[data-dm-tab]").forEach((b) => {
      b.classList.toggle("active", b.getAttribute("data-dm-tab") === "console");
    });
    activeDiagCmdId = 0;
    $("diag-exec-progress")?.classList.add("hidden");
    diagDetectedOs = "";
    renderDiagNativeActions(detectDiagOsKind(cachedDev?.telemetry?.os_name || ""));
    $("modal-diag").classList.remove("hidden");
    loadDiagCategories();
    loadSavedScripts();
    refreshDiagnostics();
    if (diagPollTimer) clearInterval(diagPollTimer);
    diagPollTimer = setInterval(() => {
      if (!$("modal-diag").classList.contains("hidden")) refreshDiagnostics();
    }, 1500);
  }
  document.querySelectorAll(".diag-tab").forEach((btn) => {
    btn.addEventListener("click", () => {
      const target = btn.getAttribute("data-diag-tab");
      document.querySelectorAll(".diag-tab").forEach((b) => b.classList.toggle("active", b === btn));
      ["actions", "visual", "scripts", "history"].forEach((k) => {
        const pane = $("diag-tab-" + k);
        if (pane) pane.classList.toggle("hidden", k !== target);
      });
    });
  });
  $("btn-toggle-diag-tech")?.addEventListener("click", () => {
    const dr = $("diag-tech-drawer");
    if (!dr) return;
    const isHidden = dr.classList.toggle("hidden");
    $("btn-toggle-diag-tech").textContent = isHidden ? ">_ Ver detalle técnico" : ">_ Ocultar detalle técnico";
  });

  $("diag-refresh")?.addEventListener("click", refreshDiagnostics);
  async function queueDiagCommand(cmdType, cmdArg = "", meta = null) {
    if (!diagDeviceId) return;
    $("diag-alert").className = "alert hidden";
    const panel = $("diag-exec-progress");
    if (panel) {
      panel.classList.remove("hidden", "done", "fail");
      if ($("diag-prog-icon")) $("diag-prog-icon").textContent = meta?.icon || "⚡";
      if ($("diag-prog-label")) $("diag-prog-label").textContent = meta?.title || `Ejecutando ${cmdType}`;
      if ($("diag-prog-sub")) $("diag-prog-sub").textContent = "Enviando orden al servidor...";
      if ($("diag-prog-fill")) $("diag-prog-fill").style.width = "18%";
      if ($("diag-prog-badge")) { $("diag-prog-badge").className = "diag-status-badge run"; $("diag-prog-badge").textContent = "⟳ Enviando…"; }
      $("diag-prog-visual")?.classList.add("hidden");
      $("diag-prog-preview")?.classList.add("hidden");
      $("diag-prog-copy")?.classList.add("hidden");
    }
    activeDiagAction = meta;
    activeDiagStartedAt = Date.now();
    try {
      const res = await api(`/api/account/devices/${diagDeviceId}/command`, {
        method: "POST",
        body: JSON.stringify({ command_type: cmdType, command_arg: cmdArg }),
      });
      activeDiagCmdId = Number(res?.command?.id || 0);
      await refreshDiagnostics();
    } catch (err) {
      $("diag-alert").textContent = translateError(err.message);
      $("diag-alert").className = "alert error";
      if (panel) panel.classList.add("fail");
    }
  }
  document.querySelectorAll("[data-diag-cmd]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const cmd = btn.getAttribute("data-diag-cmd");
      const arg = btn.getAttribute("data-diag-arg") || "";
      if (cmd === "remote_update" && !window.confirm("¿Enviar orden de actualización remota silenciosa a este equipo?")) return;
      queueDiagCommand(cmd, arg);
    });
  });
  $("form-diag-shell")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    const arg = $("diag-shell-input").value.trim();
    if (!arg) return;
    const mode = $("diag-shell-mode")?.value || "shell";
    $("diag-shell-input").value = "";
    await queueDiagCommand(mode, arg);
  });

  // === Feature #2: Synced Diagnostics Center Command Catalog & Categories ===
  let savedScriptsCache = [];
  let dcatFilterOs = "all";
  const DEFAULT_DIAG_CATS = [
    { name: "Mantenimiento", icon: "wrench", visible: true, custom: false },
    { name: "Sistema", icon: "cpu", visible: true, custom: false },
    { name: "Red", icon: "net", visible: true, custom: false },
    { name: "Impresión", icon: "print", visible: true, custom: false },
    { name: "Disco", icon: "disk", visible: true, custom: false },
    { name: "Salud", icon: "shield", visible: true, custom: false },
    { name: "Agente", icon: "upload", visible: true, custom: false },
    { name: "Personalizado", icon: "code", visible: true, custom: false },
  ];
  let diagCatsCache = DEFAULT_DIAG_CATS.map((c) => ({ ...c }));

  function dcatEsc(v) {
    return String(v ?? "")
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;")
      .replace(/'/g, "&#39;");
  }

  function syncCategorySelectsAndNav() {
    const filterSel = $("dcat-filter-cat");
    if (filterSel) {
      const cur = filterSel.value;
      filterSel.replaceChildren();
      const allOpt = document.createElement("option");
      allOpt.value = "";
      allOpt.textContent = "Todas las categorías";
      filterSel.append(allOpt);
      for (const c of diagCatsCache) {
        const o = document.createElement("option");
        o.value = c.name;
        o.textContent = c.visible ? c.name : `${c.name} (oculta)`;
        filterSel.append(o);
      }
      filterSel.value = cur;
    }
    const edSel = $("dcat-ed-cat");
    if (edSel) {
      const cur = edSel.value;
      edSel.replaceChildren();
      for (const c of diagCatsCache) {
        const o = document.createElement("option");
        o.value = c.name;
        o.textContent = c.name;
        edSel.append(o);
      }
      if (cur) edSel.value = cur;
    }
    const nav = $("diag-cat-nav");
    if (nav) {
      nav.replaceChildren();
      const visibleCats = diagCatsCache.filter((c) => c.visible !== false);
      for (const c of visibleCats) {
        const b = document.createElement("button");
        b.type = "button";
        b.className = `dm-cat-btn${diagActiveCategory === c.name ? " active" : ""}`;
        b.dataset.diagCat = c.name;
        b.innerHTML = `${MINIMAL_CAT_SVGS[c.icon] || MINIMAL_CAT_SVGS.code}<span>${dcatEsc(c.name)}</span>`;
        b.addEventListener("click", () => {
          diagActiveCategory = c.name;
          nav.querySelectorAll(".dm-cat-btn").forEach((x) => x.classList.toggle("active", x === b));
          renderDiagNativeActions(diagDetectedOs || "windows");
        });
        nav.append(b);
      }
    }
    // Sync visibility of the 3 informative quick tabs (Equipo / Procesos / Red) with enabled presets
    const hasEnabledType = (t) => savedScriptsCache.some((s) => s.command_type === t && s.enabled !== false);
    if (savedScriptsCache.length > 0) {
      document.querySelector('[data-dm-tab="sysinfo"]')?.classList.toggle("hidden", !hasEnabledType("diag_sysinfo"));
      document.querySelector('[data-dm-tab="processes"]')?.classList.toggle("hidden", !hasEnabledType("diag_processes"));
      document.querySelector('[data-dm-tab="services"]')?.classList.toggle("hidden", !hasEnabledType("diag_net"));
    }
  }

  function renderDiagCategoriesBar() {
    const bar = $("dcat-cats-bar");
    if (!bar) return;
    bar.replaceChildren();
    const eyeOn = `<svg viewBox="0 0 24 24" width="13" height="13" fill="none" stroke="currentColor" stroke-width="2"><path d="M1 12s4-8 11-8 11 8 11 8-4 8-11 8-11-8-11-8z"/><circle cx="12" cy="12" r="3"/></svg>`;
    const eyeOff = `<svg viewBox="0 0 24 24" width="13" height="13" fill="none" stroke="currentColor" stroke-width="2"><path d="M17.94 17.94A10.07 10.07 0 0 1 12 20c-7 0-11-8-11-8a18.45 18.45 0 0 1 5.06-5.94"/><line x1="1" y1="1" x2="23" y2="23"/></svg>`;
    for (const c of diagCatsCache) {
      const pill = document.createElement("span");
      pill.className = `dcat-cat-pill${c.visible === false ? " is-hidden" : ""}`;
      pill.innerHTML = `${MINIMAL_CAT_SVGS[c.icon] || MINIMAL_CAT_SVGS.code}<span>${dcatEsc(c.name)}</span>`;
      const tog = document.createElement("button");
      tog.type = "button";
      tog.title = c.visible === false ? "Mostrar categoría" : "Ocultar categoría";
      tog.innerHTML = c.visible === false ? eyeOff : eyeOn;
      tog.addEventListener("click", async () => {
        c.visible = c.visible === false;
        await saveDiagCategories();
        renderDiagCategoriesBar();
        syncCategorySelectsAndNav();
      });
      pill.append(tog);
      if (c.custom) {
        const del = document.createElement("button");
        del.type = "button";
        del.title = "Eliminar categoría";
        del.textContent = "×";
        del.addEventListener("click", async () => {
          diagCatsCache = diagCatsCache.filter((x) => x !== c);
          await saveDiagCategories();
          renderDiagCategoriesBar();
          syncCategorySelectsAndNav();
        });
        pill.append(del);
      }
      bar.append(pill);
    }
  }

  async function loadDiagCategories() {
    try {
      const data = await api("/api/account/diag-categories");
      if (Array.isArray(data.categories) && data.categories.length > 0) {
        diagCatsCache = data.categories;
      } else {
        diagCatsCache = DEFAULT_DIAG_CATS.map((c) => ({ ...c }));
      }
    } catch (_) {}
    renderDiagCategoriesBar();
    syncCategorySelectsAndNav();
  }

  async function saveDiagCategories() {
    try {
      await api("/api/account/diag-categories", {
        method: "POST",
        body: JSON.stringify({ categories: diagCatsCache }),
      });
    } catch (_) {}
  }

  $("btn-dcat-new-cat")?.addEventListener("click", () => {
    $("dcat-cat-name").value = "";
    $("dcat-cat-icon").value = "code";
    const grid = $("dcat-cat-icon-grid");
    if (grid) {
      grid.replaceChildren();
      for (const [key, svg] of Object.entries(MINIMAL_CAT_SVGS)) {
        const b = document.createElement("button");
        b.type = "button";
        b.className = `dcat-icon-opt${key === "code" ? " active" : ""}`;
        b.innerHTML = svg;
        b.addEventListener("click", () => {
          $("dcat-cat-icon").value = key;
          grid.querySelectorAll(".dcat-icon-opt").forEach((x) => x.classList.toggle("active", x === b));
        });
        grid.append(b);
      }
    }
    $("modal-dcat-cat")?.classList.remove("hidden");
  });

  $("form-dcat-cat")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    const name = $("dcat-cat-name").value.trim();
    const icon = $("dcat-cat-icon").value || "code";
    if (!name) return;
    if (!diagCatsCache.some((c) => c.name.toLowerCase() === name.toLowerCase())) {
      diagCatsCache.push({ name, icon, visible: true, custom: true });
      await saveDiagCategories();
      renderDiagCategoriesBar();
      syncCategorySelectsAndNav();
    }
    $("modal-dcat-cat")?.classList.add("hidden");
  });

  function renderDiagCatalogPage() {
    const list = $("dcat-list");
    if (!list) return;
    const all = Array.isArray(savedScriptsCache) ? savedScriptsCache : [];
    const activeCount = all.filter((s) => s.enabled !== false).length;
    const winCount = all.filter((s) => s.os_target === "windows" || s.os_target === "all").length;
    const macCount = all.filter((s) => s.os_target === "macos" || s.os_target === "all").length;
    const customCount = all.filter((s) => !s.is_builtin && !s.preset_key).length;
    if ($("dcat-stat-total")) $("dcat-stat-total").textContent = String(all.length);
    if ($("dcat-stat-active")) $("dcat-stat-active").textContent = String(activeCount);
    if ($("dcat-stat-win")) $("dcat-stat-win").textContent = String(winCount);
    if ($("dcat-stat-mac")) $("dcat-stat-mac").textContent = String(macCount);
    if ($("dcat-stat-custom")) $("dcat-stat-custom").textContent = String(customCount);

    const catF = $("dcat-filter-cat")?.value || "";
    const statusF = $("dcat-filter-status")?.value || "all";
    const q = ($("dcat-search")?.value || "").trim().toLowerCase();

    const filtered = all.filter((s) => {
      if (dcatFilterOs !== "all" && s.os_target !== dcatFilterOs && s.os_target !== "all") return false;
      if (catF && (s.category || "Personalizado") !== catF) return false;
      if (statusF === "enabled" && s.enabled === false) return false;
      if (statusF === "disabled" && s.enabled !== false) return false;
      if (q) {
        const hay = `${s.name} ${s.description || ""} ${s.category || ""} ${s.command_type || ""}`.toLowerCase();
        if (!hay.includes(q)) return false;
      }
      return true;
    });

    list.replaceChildren();
    if (!filtered.length) {
      list.innerHTML = `<div style="grid-column:1/-1;padding:18px;text-align:center;color:var(--muted);border:1px dashed var(--border);border-radius:10px;font-size:12px;">No hay comandos que coincidan con este filtro.</div>`;
      return;
    }

    const editSvg = `<svg viewBox="0 0 24 24" width="12" height="12" fill="none" stroke="currentColor" stroke-width="2"><path d="M11 4H4a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h14a2 2 0 0 0 2-2v-7"/><path d="M18.5 2.5a2.121 2.121 0 0 1 3 3L12 15l-4 1 1-4 9.5-9.5z"/></svg>`;
    const delSvg = `<svg viewBox="0 0 24 24" width="12" height="12" fill="none" stroke="currentColor" stroke-width="2"><polyline points="3 6 5 6 21 6"/><path d="M19 6l-1 14a2 2 0 0 1-2 2H8a2 2 0 0 1-2-2L5 6"/><path d="M10 11v6"/><path d="M14 11v6"/></svg>`;
    const lockSvg = `<svg viewBox="0 0 24 24" width="11" height="11" fill="none" stroke="currentColor" stroke-width="2"><rect x="3" y="11" width="18" height="11" rx="2"/><path d="M7 11V7a5 5 0 0 1 10 0v4"/></svg>`;

    for (const s of filtered) {
      const enabled = s.enabled !== false;
      const isPreset = !!(s.is_builtin || s.preset_key);
      const osClass = s.os_target === "windows" ? "os-win" : (s.os_target === "macos" ? "os-mac" : (s.os_target === "linux" ? "os-lin" : ""));
      const osText = s.os_target === "windows" ? "Windows" : (s.os_target === "macos" ? "macOS" : (s.os_target === "linux" ? "Linux" : "Todos"));
      const color = s.color_hex || "#0ea5e9";
      const card = document.createElement("div");
      card.className = `dcat-card${enabled ? "" : " is-disabled"}`;
      card.innerHTML = `
        <div class="dcat-card-top">
          <div class="dcat-ico" style="background:${color}1f;color:${color};">${iconForKind(s.icon_kind)}</div>
          <div class="dcat-title-wrap">
            <div class="dcat-title" title="${dcatEsc(s.name)}">${dcatEsc(s.name)}</div>
            <div class="dcat-desc" title="${dcatEsc(s.description || "")}">${dcatEsc(s.description || "Sin descripción")}</div>
          </div>
        </div>
        <div class="dcat-meta">
          <span class="dcat-chip ${osClass}">${osText}</span>
          <span class="dcat-chip">${dcatEsc(s.category || "Personalizado")}</span>
          <span class="dcat-chip">${dcatEsc(engineLabelForType(s.command_type))}</span>
          ${s.warn_confirm ? `<span class="dcat-chip warn">Confirmar</span>` : ""}
        </div>
        <div class="dcat-card-foot">
          <label class="dcat-switch">
            <input type="checkbox" class="dcat-toggle-cb" ${enabled ? "checked" : ""}>
            <span>${enabled ? "Activo" : "Inactivo"}</span>
          </label>
          ${isPreset
            ? `<span class="dcat-lock-tag" title="Comando predeterminado (solo activar o desactivar)">${lockSvg} Predeterminado</span>`
            : `<div class="dcat-card-btns">
                 <button type="button" class="dcat-icon-btn dcat-edit-btn" title="Editar">${editSvg}</button>
                 <button type="button" class="dcat-icon-btn danger dcat-del-btn" title="Eliminar">${delSvg}</button>
               </div>`}
        </div>
      `;
      card.querySelector(".dcat-toggle-cb")?.addEventListener("change", async (ev) => {
        const nextVal = ev.target.checked;
        try {
          await api(`/api/account/scripts/${s.id}/toggle`, {
            method: "POST",
            body: JSON.stringify({ enabled: nextVal }),
          });
          s.enabled = nextVal;
          renderDiagCatalogPage();
          syncCategorySelectsAndNav();
          if (diagDetectedOs) renderDiagNativeActions(diagDetectedOs);
        } catch (err) {
          ev.target.checked = !nextVal;
          if ($("dcat-alert")) {
            $("dcat-alert").textContent = translateError(err.message);
            $("dcat-alert").className = "alert error";
          }
        }
      });
      if (!isPreset) {
        card.querySelector(".dcat-edit-btn")?.addEventListener("click", () => openDiagCmdEditor(s, false));
        card.querySelector(".dcat-del-btn")?.addEventListener("click", async () => {
          if (!window.confirm(`¿Eliminar el comando personalizado «${s.name}»?`)) return;
          try {
            await api(`/api/account/scripts/${s.id}/delete`, { method: "POST", body: "{}" });
            await loadSavedScripts();
          } catch (err) {
            if ($("dcat-alert")) {
              $("dcat-alert").textContent = translateError(err.message);
              $("dcat-alert").className = "alert error";
            }
          }
        });
      }
      list.append(card);
    }
  }

  function openDiagCmdEditor(scriptObj, duplicate) {
    if ($("dcat-ed-alert")) $("dcat-ed-alert").className = "alert hidden";
    const isEdit = !!(scriptObj && !duplicate);
    $("dcat-ed-title").textContent = isEdit ? "Editar comando de diagnóstico" : (duplicate ? "Duplicar comando" : "Nuevo comando de diagnóstico");
    $("dcat-ed-id").value = isEdit ? String(scriptObj.id) : "";
    $("dcat-ed-name").value = scriptObj ? (duplicate ? `${scriptObj.name} (copia)` : scriptObj.name) : "";
    $("dcat-ed-desc").value = scriptObj?.description || "";
    $("dcat-ed-cat").value = scriptObj?.category || "Personalizado";
    $("dcat-ed-os").value = scriptObj?.os_target || "windows";
    $("dcat-ed-type").value = scriptObj?.command_type || "powershell";
    $("dcat-ed-order").value = String(scriptObj?.sort_order ?? 100);
    $("dcat-ed-icon").value = String(scriptObj?.icon_kind ?? 0);
    $("dcat-ed-color").value = scriptObj?.color_hex || "#0ea5e9";
    $("dcat-ed-cmd").value = scriptObj?.command_text || "";
    $("dcat-ed-enabled").checked = scriptObj ? scriptObj.enabled !== false : true;
    $("dcat-ed-warn").checked = !!(scriptObj?.warn_confirm);
    $("modal-dcat-editor")?.classList.remove("hidden");
  }

  $("nav-diag-catalog")?.addEventListener("click", async () => {
    showPortalPage("page-diag-catalog");
    if ($("dcat-alert")) $("dcat-alert").className = "alert hidden";
    await Promise.all([loadDiagCategories(), loadSavedScripts()]);
    renderDiagCatalogPage();
  });

  $("btn-dcat-new")?.addEventListener("click", () => openDiagCmdEditor(null, false));
  $("btn-dcat-reset")?.addEventListener("click", async () => {
    if (!window.confirm("¿Restaurar los comandos predeterminados que falten en tu perfil? Tus comandos personalizados se conservarán.")) return;
    try {
      await api("/api/account/scripts/reset", { method: "POST", body: JSON.stringify({ overwrite: false }) });
      await loadSavedScripts();
      if ($("dcat-alert")) {
        $("dcat-alert").textContent = "✓ Comandos predeterminados restaurados y sincronizados.";
        $("dcat-alert").className = "alert success";
      }
    } catch (err) {
      if ($("dcat-alert")) {
        $("dcat-alert").textContent = translateError(err.message);
        $("dcat-alert").className = "alert error";
      }
    }
  });

  $("dcat-os-pills")?.addEventListener("click", (e) => {
    const btn = e.target.closest("[data-dcat-os]");
    if (!btn) return;
    dcatFilterOs = btn.dataset.dcatOs || "all";
    $("dcat-os-pills").querySelectorAll(".dcat-pill").forEach((b) => b.classList.toggle("active", b === btn));
    renderDiagCatalogPage();
  });
  $("dcat-filter-cat")?.addEventListener("change", renderDiagCatalogPage);
  $("dcat-filter-status")?.addEventListener("change", renderDiagCatalogPage);
  $("dcat-search")?.addEventListener("input", renderDiagCatalogPage);

  $("form-dcat-editor")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    const al = $("dcat-ed-alert");
    if (al) al.className = "alert hidden";
    const sid = $("dcat-ed-id").value.trim();
    const payload = {
      name: $("dcat-ed-name").value.trim(),
      description: $("dcat-ed-desc").value.trim(),
      category: $("dcat-ed-cat").value,
      os_target: $("dcat-ed-os").value,
      command_type: $("dcat-ed-type").value,
      command_text: $("dcat-ed-cmd").value.trim(),
      sort_order: Number($("dcat-ed-order").value) || 100,
      icon_kind: Number($("dcat-ed-icon").value) || 0,
      color_hex: $("dcat-ed-color").value || "#0ea5e9",
      enabled: $("dcat-ed-enabled").checked,
      warn_confirm: $("dcat-ed-warn").checked,
    };
    try {
      if (sid) {
        await api(`/api/account/scripts/${sid}/update`, { method: "POST", body: JSON.stringify(payload) });
      } else {
        await api("/api/account/scripts", { method: "POST", body: JSON.stringify(payload) });
      }
      $("modal-dcat-editor")?.classList.add("hidden");
      await loadSavedScripts();
      if ($("dcat-alert")) {
        $("dcat-alert").textContent = sid ? "✓ Comando actualizado y sincronizado." : "✓ Comando creado y sincronizado.";
        $("dcat-alert").className = "alert success";
      }
    } catch (err) {
      if (al) {
        al.textContent = translateError(err.message);
        al.className = "alert error";
      }
    }
  });

  async function loadSavedScripts() {
    try {
      const data = await api("/api/account/scripts");
      savedScriptsCache = data.scripts || [];
      renderDiagCatalogPage();
      syncCategorySelectsAndNav();
      if (diagDetectedOs) renderDiagNativeActions(diagDetectedOs);
      const sel = $("batch-script-select");
      if (sel) {
        sel.replaceChildren();
        const customOpt = document.createElement("option");
        customOpt.value = "";
        customOpt.textContent = "— Comando personalizado —";
        sel.append(customOpt);
        for (const s of savedScriptsCache) {
          if (s.enabled === false) continue;
          const opt = document.createElement("option");
          opt.value = String(s.id);
          opt.textContent = `${s.name} (${s.os_target} · ${s.command_type})`;
          sel.append(opt);
        }
      }
    } catch (_) {}
  }

  $("btn-toggle-new-script")?.addEventListener("click", () => {
    $("form-new-script")?.classList.toggle("hidden");
  });
  $("form-new-script")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    try {
      await api("/api/account/scripts", {
        method: "POST",
        body: JSON.stringify({
          name: $("ns-name").value.trim(),
          command_type: $("ns-type").value,
          command_text: $("ns-cmd").value.trim(),
          os_target: "all",
        }),
      });
      $("form-new-script").reset();
      $("form-new-script").classList.add("hidden");
      await loadSavedScripts();
    } catch (err) {
      $("diag-alert").textContent = translateError(err.message);
      $("diag-alert").className = "alert error";
    }
  });

  $("btn-batch-script")?.addEventListener("click", async () => {
    if (selectedFolderId <= 0) return;
    await loadSavedScripts();
    $("batch-title").textContent = `⚡ Script en lote — ${$("selected-title").textContent}`;
    $("batch-alert").className = "alert hidden";
    $("modal-batch-script").classList.remove("hidden");
  });
  $("batch-script-select")?.addEventListener("change", () => {
    const sid = Number($("batch-script-select").value);
    const found = savedScriptsCache.find((s) => s.id === sid);
    if (found) {
      $("batch-cmd-type").value = found.command_type || "powershell";
      $("batch-cmd-arg").value = found.command_text || "";
    }
  });
  $("form-batch-script")?.addEventListener("submit", async (e) => {
    e.preventDefault();
    if (selectedFolderId <= 0) return;
    const cmdType = $("batch-cmd-type").value;
    const cmdArg = $("batch-cmd-arg").value.trim();
    if (!cmdArg) return;
    if (!window.confirm("¿Ejecutar este script en TODOS los equipos en línea de esta empresa?")) return;
    $("batch-submit-btn").disabled = true;
    try {
      const res = await api(`/api/account/folders/${selectedFolderId}/batch-command`, {
        method: "POST",
        body: JSON.stringify({ command_type: cmdType, command_arg: cmdArg }),
      });
      $("batch-alert").textContent = `✓ Script encolado en ${res.queued_count} equipo(s) en línea (${res.skipped_offline} desconectados omitidos).`;
      $("batch-alert").className = "alert ok";
    } catch (err) {
      $("batch-alert").textContent = translateError(err.message);
      $("batch-alert").className = "alert error";
    } finally {
      $("batch-submit-btn").disabled = false;
    }
  });

  // === Feature #5: Background File Explorer (Headless) ===
  let filesDeviceId = "";
  let filesCurrentPath = "";
  let filesParentPath = "";

  async function runFileCommandAndWait(devId, cmdType, cmdArg) {
    const created = await api(`/api/account/devices/${devId}/command`, {
      method: "POST",
      body: JSON.stringify({ command_type: cmdType, command_arg: cmdArg }),
    });
    const cmdId = created.command?.id;
    const deadline = Date.now() + 28000;
    while (Date.now() < deadline) {
      await new Promise((r) => setTimeout(r, 350));
      const diag = await api(`/api/account/devices/${devId}/diagnostics`);
      const item = (diag.commands || []).find((c) => c.id === cmdId);
      if (item && (item.status === "completed" || item.status === "failed")) {
        return item;
      }
    }
    throw new Error("El equipo remoto tardó demasiado en responder. Verifica que esté en línea.");
  }

  function fmtBytesShort(n) {
    if (!Number.isFinite(n) || n < 0) return "—";
    if (n >= 1048576) return (n / 1048576).toFixed(1) + " MB";
    if (n >= 1024) return (n / 1024).toFixed(1) + " KB";
    return n + " B";
  }

  let filesEntriesCache = [];
  let filesShortcuts = {};

  function fileIconFor(entry) {
    if (entry.is_dir) return "📁 ";
    const n = String(entry.name || "").toLowerCase();
    if (n.endsWith(".pdf")) return "📕 ";
    if (/\.(png|jpe?g|gif|webp|svg|bmp|ico)$/.test(n)) return "🖼 ";
    if (/\.(zip|rar|7z|tar|gz|tgz)$/.test(n)) return "🗜 ";
    if (/\.(exe|msi|pkg|dmg|apk|bat|ps1|sh)$/.test(n)) return "⚙ ";
    if (/\.(xlsx?|csv|ods)$/.test(n)) return "📊 ";
    if (/\.(docx?|txt|md|log|json|xml|ini|cfg)$/.test(n)) return "📝 ";
    if (/\.(mp4|mov|mkv|avi|mp3|wav)$/.test(n)) return "🎬 ";
    return "📄 ";
  }

  function renderFileBreadcrumbs(fullPath) {
    const bc = $("files-breadcrumbs");
    if (!bc) return;
    bc.replaceChildren();
    if (!fullPath || fullPath === "__DRIVES__") {
      const s = document.createElement("span");
      s.textContent = "💾 Unidades de disco";
      s.style.fontWeight = "700";
      bc.append(s);
      return;
    }
    const isWin = fullPath.includes("\\") || /^[A-Za-z]:/.test(fullPath);
    const sep = isWin ? "\\" : "/";
    const parts = fullPath.split(/[\\/]+/).filter(Boolean);
    if (!isWin) {
      const rootBtn = document.createElement("button");
      rootBtn.type = "button"; rootBtn.className = "files-crumb"; rootBtn.textContent = "/";
      rootBtn.addEventListener("click", () => browseRemoteFolder("/"));
      bc.append(rootBtn);
    }
    let acc = isWin ? "" : "";
    parts.forEach((seg, idx) => {
      if (idx > 0) {
        const s = document.createElement("span"); s.textContent = "›"; s.style.opacity = "0.5";
        bc.append(s);
      }
      if (isWin) {
        acc = idx === 0 ? (seg.endsWith(":") ? seg + "\\" : seg) : (acc.replace(/\\+$/, "") + "\\" + seg);
      } else {
        acc = "/" + parts.slice(0, idx + 1).join("/");
      }
      const target = acc;
      const b = document.createElement("button");
      b.type = "button"; b.className = "files-crumb"; b.textContent = seg;
      b.addEventListener("click", () => browseRemoteFolder(target));
      bc.append(b);
    });
  }

  function renderFilesTable() {
    const tbody = $("files-rows");
    tbody.replaceChildren();
    const filterQ = ($("files-filter-input")?.value || "").trim().toLowerCase();
    const entries = filterQ
      ? filesEntriesCache.filter((e) => String(e.name || "").toLowerCase().includes(filterQ))
      : filesEntriesCache;
    if (!entries.length) {
      const tr = document.createElement("tr");
      const td = document.createElement("td");
      td.colSpan = 5;
      td.textContent = filterQ ? "(Sin coincidencias para el filtro)" : "(Carpeta vacía)";
      td.style.textAlign = "center";
      tr.append(td);
      tbody.append(tr);
      return;
    }
    for (const e of entries) {
      const tr = document.createElement("tr");
      const tdName = document.createElement("td");
      tdName.style.cursor = e.is_dir ? "pointer" : "default";
      tdName.style.fontWeight = e.is_dir ? "700" : "500";
      tdName.textContent = fileIconFor(e) + e.name;
      if (e.is_dir) {
        tdName.addEventListener("click", () => browseRemoteFolder(e.full_path));
      }
      const tdType = document.createElement("td");
      tdType.textContent = e.is_dir ? "Carpeta" : "Archivo";
      const tdSize = document.createElement("td");
      tdSize.textContent = e.is_dir ? "—" : fmtBytesShort(e.size);
      const tdMod = document.createElement("td");
      tdMod.style.fontSize = "11.5px";
      tdMod.style.color = "var(--muted)";
      tdMod.textContent = e.modified ? new Date(e.modified * 1000).toLocaleString("es-CL") : "—";
      const tdAct = document.createElement("td");
      tdAct.style.cssText = "display:flex;gap:4px;flex-wrap:wrap;";
      if (e.is_dir) {
        const openBtn = document.createElement("button");
        openBtn.type = "button"; openBtn.className = "btn sm"; openBtn.textContent = "Abrir";
        openBtn.addEventListener("click", () => browseRemoteFolder(e.full_path));
        tdAct.append(openBtn);
      } else {
        const dlBtn = document.createElement("button");
        dlBtn.type = "button"; dlBtn.className = "btn primary sm"; dlBtn.textContent = "⬇ Descargar";
        dlBtn.addEventListener("click", async () => {
          dlBtn.disabled = true;
          $("files-alert").textContent = `Descargando ${e.name}...`;
          $("files-alert").className = "alert ok";
          try {
            const r = await runFileCommandAndWait(filesDeviceId, "fs_download", e.full_path);
            if (r.status !== "completed") throw new Error(r.output || "Error al leer archivo");
            const bin = atob(r.output.trim());
            const arr = new Uint8Array(bin.length);
            for (let i = 0; i < bin.length; i++) arr[i] = bin.charCodeAt(i);
            const blob = new Blob([arr]);
            const a = document.createElement("a");
            a.href = URL.createObjectURL(blob);
            a.download = e.name;
            a.click();
            setTimeout(() => URL.revokeObjectURL(a.href), 3000);
            $("files-alert").className = "alert hidden";
          } catch (err) {
            $("files-alert").textContent = err.message;
            $("files-alert").className = "alert error";
          } finally {
            dlBtn.disabled = false;
          }
        });
        tdAct.append(dlBtn);
      }
      const renBtn = document.createElement("button");
      renBtn.type = "button"; renBtn.className = "btn sm"; renBtn.textContent = "✏";
      renBtn.title = "Renombrar";
      renBtn.addEventListener("click", async () => {
        const nextName = window.prompt(`Nuevo nombre para «${e.name}»:`, e.name);
        if (!nextName || !nextName.trim() || nextName.trim() === e.name) return;
        const sep = e.full_path.includes("\\") ? "\\" : "/";
        const base = e.full_path.slice(0, e.full_path.lastIndexOf(sep));
        const dest = (base ? base + sep : "") + nextName.trim();
        try {
          const r = await runFileCommandAndWait(filesDeviceId, "fs_rename", e.full_path + "\n" + dest);
          if (r.status !== "completed") throw new Error(r.output || "No se pudo renombrar");
          await browseRemoteFolder(filesCurrentPath);
        } catch (err) {
          $("files-alert").textContent = err.message;
          $("files-alert").className = "alert error";
        }
      });
      tdAct.append(renBtn);

      const delBtn = document.createElement("button");
      delBtn.type = "button"; delBtn.className = "btn danger-outline sm"; delBtn.textContent = "🗑";
      delBtn.title = "Eliminar";
      delBtn.addEventListener("click", async () => {
        if (!window.confirm(`¿Eliminar «${e.name}» en el equipo remoto?`)) return;
        try {
          const r = await runFileCommandAndWait(filesDeviceId, "fs_delete", e.full_path);
          if (r.status !== "completed") throw new Error(r.output || "No se pudo eliminar");
          await browseRemoteFolder(filesCurrentPath);
        } catch (err) {
          $("files-alert").textContent = err.message;
          $("files-alert").className = "alert error";
        }
      });
      tdAct.append(delBtn);
      tr.append(tdName, tdType, tdSize, tdMod, tdAct);
      tbody.append(tr);
    }
  }

  async function browseRemoteFolder(pathStr) {
    if (!filesDeviceId) return;
    $("files-alert").textContent = "Cargando carpeta remota en segundo plano...";
    $("files-alert").className = "alert ok";
    try {
      const res = await runFileCommandAndWait(filesDeviceId, "fs_list", pathStr || "");
      if (res.status !== "completed") throw new Error(res.output || "No se pudo listar la carpeta.");
      const data = JSON.parse(res.output || "{}");
      filesCurrentPath = data.path || "";
      filesParentPath = data.parent || "";
      if (data.shortcuts && typeof data.shortcuts === "object") filesShortcuts = data.shortcuts;
      $("files-path-input").value = filesCurrentPath;
      renderFileBreadcrumbs(filesCurrentPath);
      $("files-alert").className = "alert hidden";
      filesEntriesCache = data.entries || [];
      renderFilesTable();
    } catch (err) {
      $("files-alert").textContent = err.message || "Error al explorar archivos.";
      $("files-alert").className = "alert error";
    }
  }

  let filesUploadCancelled = false;
  $("files-prog-cancel")?.addEventListener("click", () => { filesUploadCancelled = true; });

  async function uploadMultipleFiles(fileList) {
    const arr = Array.from(fileList || []);
    if (!arr.length || !filesDeviceId) return;
    const MAX_BYTES = 2 * 1024 * 1024 * 1024; // 2 GB
    const CHUNK_BYTES = 2 * 1024 * 1024;      // 2 MB raw -> ~2.7 MB base64 per chunk
    const progBox = $("files-progress-box");
    const progName = $("files-prog-name");
    const progMeta = $("files-prog-meta");
    const progFill = $("files-prog-fill");
    filesUploadCancelled = false;
    let okCount = 0;

    for (let i = 0; i < arr.length; i++) {
      if (filesUploadCancelled) break;
      const file = arr[i];
      if (file.size > MAX_BYTES) {
        $("files-alert").textContent = `«${file.name}» supera el límite de 2 GB.`;
        $("files-alert").className = "alert error";
        continue;
      }
      const sep = filesCurrentPath.includes("\\") ? "\\" : "/";
      const dest = filesCurrentPath ? (filesCurrentPath.replace(/[\\/]+$/, "") + sep + file.name) : file.name;
      if (progBox) progBox.classList.remove("hidden");
      if (progName) progName.textContent = `Subiendo (${i + 1}/${arr.length}): ${file.name}`;
      if (progFill) progFill.style.width = "0%";
      if (progMeta) progMeta.textContent = `0% · 0 / ${fmtBytesShort(file.size)}`;
      $("files-alert").className = "alert hidden";

      const startedAt = Date.now();
      try {
        const total = file.size;
        let offset = 0;
        let partIdx = 0;
        do {
          if (filesUploadCancelled) throw new Error("Subida cancelada por el usuario.");
          const slice = file.slice(offset, Math.min(total, offset + CHUNK_BYTES));
          const b64 = await new Promise((resolve, reject) => {
            const rd = new FileReader();
            rd.onload = () => resolve(String(rd.result || "").split(",")[1] || "");
            rd.onerror = () => reject(new Error("No se pudo leer archivo local"));
            rd.readAsDataURL(slice);
          });
          const nextOffset = offset + slice.size;
          const isFinal = nextOffset >= total;
          const payload = JSON.stringify({
            path: dest,
            offset,
            total,
            final: isFinal,
            data_b64: b64
          });
          const r = await runFileCommandAndWait(filesDeviceId, "fs_upload_chunk", payload);
          if (r.status !== "completed") throw new Error(r.output || "Error al subir bloque " + partIdx);
          offset = nextOffset;
          partIdx++;
          const pct = total > 0 ? Math.min(100, Math.round((offset / total) * 100)) : 100;
          const elapsedSec = Math.max(0.2, (Date.now() - startedAt) / 1000);
          const speedMBs = (offset / (1024 * 1024)) / elapsedSec;
          const remSec = speedMBs > 0.01 ? Math.ceil(((total - offset) / (1024 * 1024)) / speedMBs) : 0;
          if (progFill) progFill.style.width = pct + "%";
          if (progMeta) progMeta.textContent = `${pct}% · ${fmtBytesShort(offset)} / ${fmtBytesShort(total)} · ${speedMBs.toFixed(1)} MB/s${remSec > 0 ? " · ~" + remSec + "s" : ""}`;
        } while (offset < total);
        okCount++;
      } catch (err) {
        $("files-alert").textContent = `Error con ${file.name}: ${err.message}`;
        $("files-alert").className = "alert error";
      }
    }
    if (progBox) progBox.classList.add("hidden");
    if (okCount > 0) {
      $("files-alert").textContent = `✓ ${okCount} ${okCount === 1 ? "archivo subido" : "archivos subidos"} correctamente.`;
      $("files-alert").className = "alert ok";
      await browseRemoteFolder(filesCurrentPath);
    }
  }

  function openFilesModal(deviceId, name) {
    filesDeviceId = String(deviceId || "").replace(/\D/g, "");
    filesCurrentPath = "";
    filesParentPath = "";
    filesEntriesCache = [];
    if ($("files-filter-input")) $("files-filter-input").value = "";
    $("files-title").textContent = `📁 Archivos · ${name || formatId(filesDeviceId)}`;
    $("files-subtitle").textContent = `ID ${formatId(filesDeviceId)} · Acceso silencioso en segundo plano (máx. 12 MB por archivo · arrastra y suelta aquí)`;
    $("modal-files").classList.remove("hidden");
    browseRemoteFolder("");
  }
  $("files-btn-home")?.addEventListener("click", () => browseRemoteFolder(filesShortcuts.home || ""));
  $("files-btn-desktop")?.addEventListener("click", () => browseRemoteFolder(filesShortcuts.desktop || (filesCurrentPath.includes("\\") ? (filesShortcuts.home || "C:\\Users") + "\\Desktop" : (filesShortcuts.home || "") + "/Desktop")));
  $("files-btn-docs")?.addEventListener("click", () => browseRemoteFolder(filesShortcuts.documents || (filesCurrentPath.includes("\\") ? (filesShortcuts.home || "C:\\Users") + "\\Documents" : (filesShortcuts.home || "") + "/Documents")));
  $("files-btn-downloads")?.addEventListener("click", () => browseRemoteFolder(filesShortcuts.downloads || (filesCurrentPath.includes("\\") ? (filesShortcuts.home || "C:\\Users") + "\\Downloads" : (filesShortcuts.home || "") + "/Downloads")));
  $("files-btn-drives")?.addEventListener("click", () => browseRemoteFolder(filesCurrentPath.includes("\\") || /^[A-Za-z]:/.test(filesCurrentPath) ? "__DRIVES__" : "/"));
  $("files-btn-up")?.addEventListener("click", () => browseRemoteFolder(filesParentPath));
  $("files-btn-refresh")?.addEventListener("click", () => browseRemoteFolder(filesCurrentPath));
  $("files-btn-go")?.addEventListener("click", () => browseRemoteFolder($("files-path-input").value.trim()));
  $("files-filter-input")?.addEventListener("input", renderFilesTable);
  $("files-btn-mkdir")?.addEventListener("click", async () => {
    const name = window.prompt("Nombre de la nueva carpeta:");
    if (!name || !name.trim()) return;
    const sep = filesCurrentPath.includes("\\") ? "\\" : "/";
    const full = filesCurrentPath ? (filesCurrentPath.replace(/[\\/]+$/, "") + sep + name.trim()) : name.trim();
    try {
      const r = await runFileCommandAndWait(filesDeviceId, "fs_mkdir", full);
      if (r.status !== "completed") throw new Error(r.output || "No se pudo crear carpeta");
      await browseRemoteFolder(filesCurrentPath);
    } catch (err) {
      $("files-alert").textContent = err.message;
      $("files-alert").className = "alert error";
    }
  });
  $("files-upload-input")?.addEventListener("change", async (ev) => {
    const files = ev.target.files;
    ev.target.value = "";
    await uploadMultipleFiles(files);
  });
  const dropZone = $("files-dropzone");
  if (dropZone) {
    dropZone.addEventListener("dragover", (e) => { e.preventDefault(); dropZone.classList.add("drag-over"); });
    dropZone.addEventListener("dragleave", () => dropZone.classList.remove("drag-over"));
    dropZone.addEventListener("drop", async (e) => {
      e.preventDefault();
      dropZone.classList.remove("drag-over");
      if (e.dataTransfer?.files?.length) await uploadMultipleFiles(e.dataTransfer.files);
    });
  }

  // === Feature #6: Soporte Rápido Live Queue + Sound Alert ===
  let lastQueueWaiting = -1;
  function playQueueChime() {
    try {
      const AC = window.AudioContext || window.webkitAudioContext;
      if (!AC) return;
      const ctx = new AC();
      const osc = ctx.createOscillator();
      const gain = ctx.createGain();
      osc.type = "sine";
      osc.frequency.setValueAtTime(880, ctx.currentTime);
      osc.frequency.exponentialRampToValueAtTime(1174, ctx.currentTime + 0.18);
      gain.gain.setValueAtTime(0.14, ctx.currentTime);
      gain.gain.exponentialRampToValueAtTime(0.001, ctx.currentTime + 0.45);
      osc.connect(gain); gain.connect(ctx.destination);
      osc.start(); osc.stop(ctx.currentTime + 0.45);
    } catch (_) {}
  }

  async function loadSupportQueue(renderModal) {
    if (!session) return;
    try {
      const data = await api("/api/account/sr-queue");
      const waiting = Number(data.waiting_count || 0);
      const badge = $("sr-queue-badge");
      if (badge) {
        badge.textContent = String(waiting);
        badge.style.display = waiting > 0 ? "inline-block" : "none";
      }
      if (lastQueueWaiting >= 0 && waiting > lastQueueWaiting) {
        playQueueChime();
        showPortalAlert(`🛎 Nuevo cliente esperando en Cola de Soporte Rápido (${waiting} en espera).`, "ok");
      }
      lastQueueWaiting = waiting;
      if (!renderModal) return;
      const wrap = $("srq-list");
      if (!wrap) return;
      wrap.replaceChildren();
      const items = data.items || [];
      if (!items.length) {
        const p = document.createElement("p");
        p.style.cssText = "text-align:center;color:var(--muted);padding:20px;font-size:13px;";
        p.textContent = "No hay solicitudes en la cola de Soporte Rápido.";
        wrap.append(p);
        return;
      }
      for (const it of items) {
        const card = document.createElement("div");
        card.className = "device-card";
        card.style.cssText = "padding:12px 14px;display:flex;justify-content:space-between;align-items:center;gap:12px;flex-wrap:wrap;";
        const left = document.createElement("div");
        const title = document.createElement("strong");
        title.textContent = `#${it.id} · ${it.client_name}`;
        const meta = document.createElement("div");
        meta.style.cssText = "font-size:12px;color:var(--muted);margin-top:2px;";
        const stLabel = it.status === "waiting" ? "🟡 En espera" : it.status === "attending" ? "🔵 Atendiendo" : it.status === "done" ? "🟢 Resuelto" : "⚪ Cancelado";
        meta.textContent = `${stLabel} · ${it.created_at ? new Date(it.created_at * 1000).toLocaleString("es-CL") : ""}` + (it.device_id ? ` · ID ${formatId(it.device_id)}` : "");
        const prob = document.createElement("div");
        prob.style.cssText = "font-size:13px;margin-top:4px;";
        prob.textContent = it.client_problem || "(Sin descripción)";
        left.append(title, meta, prob);

        const acts = document.createElement("div");
        acts.style.cssText = "display:flex;gap:6px;flex-wrap:wrap;";
        if (it.status === "waiting") {
          const attBtn = document.createElement("button");
          attBtn.type = "button"; attBtn.className = "btn primary sm"; attBtn.textContent = "Atender";
          attBtn.addEventListener("click", async () => {
            await api(`/api/account/sr-queue/${it.id}/status`, { method: "POST", body: JSON.stringify({ status: "attending" }) });
            if (it.device_id) {
              $("qc-id").value = formatId(it.device_id);
              $("modal-sr-queue").classList.add("hidden");
            }
            await loadSupportQueue(true);
          });
          acts.append(attBtn);
        }
        if (it.status === "waiting" || it.status === "attending") {
          const doneBtn = document.createElement("button");
          doneBtn.type = "button"; doneBtn.className = "btn sm"; doneBtn.textContent = "✓ Resuelto";
          doneBtn.addEventListener("click", async () => {
            await api(`/api/account/sr-queue/${it.id}/status`, { method: "POST", body: JSON.stringify({ status: "done" }) });
            await loadSupportQueue(true);
          });
          acts.append(doneBtn);
        }
        card.append(left, acts);
        wrap.append(card);
      }
    } catch (_) {}
  }
  $("btn-sr-queue")?.addEventListener("click", () => {
    $("modal-sr-queue").classList.remove("hidden");
    loadSupportQueue(true);
  });
  $("srq-refresh-btn")?.addEventListener("click", () => loadSupportQueue(true));

  // === Feature #7: Self-Service Plan Renewal & Payments ===
  async function loadUpgradePlans() {
    $("upgrade-alert").className = "alert hidden";
    try {
      const data = await api("/api/account/payments/plans");
      const grid = $("upgrade-plans-grid");
      grid.replaceChildren();
      if (!data.enabled) {
        $("upgrade-alert").textContent = "La pasarela de pagos automática aún no ha sido activada por el administrador.";
        $("upgrade-alert").className = "alert ok";
      } else {
        const prices = data.prices || {};
        for (const [planName, amount] of Object.entries(prices)) {
          const card = document.createElement("div");
          card.className = "device-card";
          card.style.cssText = "flex-direction:column;align-items:stretch;gap:8px;padding:14px;";
          const h = document.createElement("strong");
          h.textContent = planName;
          const p = document.createElement("div");
          p.style.cssText = "font-size:20px;font-weight:800;color:var(--primary);";
          p.textContent = `${Number(amount).toLocaleString("es-CL")} ${data.currency || "CLP"}`;
          const btn = document.createElement("button");
          btn.type = "button"; btn.className = "btn primary sm"; btn.textContent = `Pagar con ${data.provider}`;
          btn.addEventListener("click", async () => {
            btn.disabled = true;
            try {
              const res = await api("/api/account/payments/checkout", {
                method: "POST",
                body: JSON.stringify({ plan_name: planName }),
              });
              const ord = res.order || {};
              $("upgrade-alert").textContent = `✓ Orden ${ord.external_ref} creada. Abriendo pasarela de pago...`;
              $("upgrade-alert").className = "alert ok";
              if (ord.checkout_url) window.open(ord.checkout_url, "_blank", "noopener");
              await loadUpgradePlans();
            } catch (err) {
              $("upgrade-alert").textContent = translateError(err.message);
              $("upgrade-alert").className = "alert error";
            } finally {
              btn.disabled = false;
            }
          });
          card.append(h, p, btn);
          grid.append(card);
        }
      }
      const tbody = $("upgrade-orders-rows");
      tbody.replaceChildren();
      for (const o of data.orders || []) {
        const tr = document.createElement("tr");
        for (const v of [o.external_ref, o.plan_name, `${Math.round((o.amount_cents || 0) / 100)} ${o.currency}`, o.status === "paid" ? "Pagada ✓" : "Pendiente"]) {
          const td = document.createElement("td"); td.textContent = v; tr.append(td);
        }
        tbody.append(tr);
      }
    } catch (err) {
      $("upgrade-alert").textContent = translateError(err.message);
      $("upgrade-alert").className = "alert error";
    }
  }
  $("btn-upgrade-plan")?.addEventListener("click", () => {
    $("modal-upgrade").classList.remove("hidden");
    loadUpgradePlans();
  });

  // Poll Soporte Rápido queue every 15s for live sound notifications
  setInterval(() => {
    if (session && !document.hidden) loadSupportQueue(false);
  }, 15000);

  // =========================================================================
  // Synced Technician Settings & Live Privacy Screen Controller
  // =========================================================================
  let portalPrefs = {
    privacy_on_connect: false,
    privacy_mode: 0,
    privacy_theme: 0,
    privacy_show_text: true,
    privacy_show_image: true,
    privacy_show_timer: true,
    privacy_show_technician: true,
    privacy_image_opacity: 100,
    privacy_local_unlock: false,
    lock_on_disconnect: false,
    privacy_custom_text: "",
    privacy_custom_image_name: "",
    privacy_custom_image_b64: "",
  };

  function showPsAlert(msg, kind = "ok") {
    const el = $("ps-alert");
    if (!el) return;
    if (!msg) { el.classList.add("hidden"); return; }
    el.textContent = msg;
    el.className = "alert " + (kind === "error" ? "error" : "ok");
    el.classList.remove("hidden");
  }

  function renderPrivacyPreview() {
    const black = Number(portalPrefs.privacy_mode) === 1;
    const scr = $("ps-preview-screen");
    const bg = $("ps-preview-bg");
    const scrim = $("ps-preview-scrim");
    const txt = $("ps-preview-text");
    const tmr = $("ps-preview-timer");
    const unl = $("ps-preview-unlock");
    const blk = $("ps-preview-black-lbl");
    const imgLbl = $("ps-image-name");
    if (imgLbl) imgLbl.textContent = portalPrefs.privacy_custom_image_name || "Ninguna";
    if (!scr) return;
    scr.style.background = black ? "#000000" : "#071734";
    const hasImg = !black && portalPrefs.privacy_show_image && !!portalPrefs.privacy_custom_image_b64;
    const imgOp = Math.max(10, Math.min(100, Number(portalPrefs.privacy_image_opacity ?? 100)));
    if ($("ps-image-opacity-val")) $("ps-image-opacity-val").textContent = imgOp + "%";
    if (bg) {
      if (hasImg) {
        const name = (portalPrefs.privacy_custom_image_name || "").toLowerCase();
        const mime = name.endsWith(".jpg") || name.endsWith(".jpeg") ? "image/jpeg"
          : name.endsWith(".webp") ? "image/webp" : "image/png";
        bg.src = "data:" + mime + ";base64," + portalPrefs.privacy_custom_image_b64;
        bg.style.opacity = String(imgOp / 100);
        bg.style.display = "block";
      } else {
        bg.style.display = "none";
      }
    }
    if (scrim) scrim.style.display = hasImg ? "block" : "none";
    if (txt) {
      const headline = portalPrefs.privacy_custom_text || "Modo de privacidad activo";
      const techName = (session && session.user && (session.user.display_name || session.user.username)) || "Técnico";
      const sub = portalPrefs.privacy_show_technician
        ? ("El equipo está siendo atendido por " + techName + " (técnico autorizado).")
        : "El equipo está siendo atendido por un técnico autorizado.";
      txt.textContent = "";
      if (portalPrefs.privacy_show_text) {
        const hDiv = document.createElement("div");
        hDiv.textContent = headline;
        txt.appendChild(hDiv);
      }
      if (portalPrefs.privacy_show_text || portalPrefs.privacy_show_technician) {
        const sDiv = document.createElement("div");
        sDiv.style.fontSize = "11px";
        sDiv.style.fontWeight = "400";
        sDiv.style.opacity = "0.9";
        sDiv.style.marginTop = "4px";
        sDiv.textContent = sub;
        txt.appendChild(sDiv);
      }
      txt.style.display = (!black && (portalPrefs.privacy_show_text || portalPrefs.privacy_show_technician)) ? "block" : "none";
    }
    const th = Number(portalPrefs.privacy_theme || 0);
    if (scr && !black) {
      scr.style.borderColor = th === 2 ? "#f59e0b" : (th === 1 ? "#3b82f6" : "#38bdf8");
      scr.style.background = th === 2 ? "#14100b" : (th === 1 ? "#0f172a" : "#071734");
    }
    if (tmr) tmr.style.display = (!black && portalPrefs.privacy_show_timer) ? "block" : "none";
    if (unl) unl.style.display = (!black && portalPrefs.privacy_local_unlock) ? "block" : "none";
    if (blk) blk.style.display = black ? "block" : "none";
  }

  function applyPrefsToModal() {
    if ($("ps-theme-mode")) $("ps-theme-mode").value = String([0, 1, 2].includes(Number(portalPrefs.theme_mode)) ? Number(portalPrefs.theme_mode) : 0);
    if ($("ps-language")) $("ps-language").value = String(Number(portalPrefs.language) === 1 ? 1 : 0);
    if ($("ps-notify-status")) $("ps-notify-status").checked = !!portalPrefs.notify_device_status;
    if ($("ps-show-wol")) $("ps-show-wol").checked = portalPrefs.show_wol !== false;
    if ($("ps-save-previews")) $("ps-save-previews").checked = portalPrefs.save_remote_previews !== false;
    if ($("ps-show-recent")) $("ps-show-recent").checked = portalPrefs.show_recent_connections !== false;
    if ($("ps-ip-direct")) $("ps-ip-direct").checked = !!portalPrefs.ip_direct_enabled;
    if ($("ps-deskhub")) $("ps-deskhub").checked = !!portalPrefs.deskhub_enabled;
    if ($("ps-video-codec")) $("ps-video-codec").value = String([0, 1, 2].includes(Number(portalPrefs.video_codec)) ? Number(portalPrefs.video_codec) : 1);
    if ($("ps-realtime-rc")) $("ps-realtime-rc").checked = !!portalPrefs.desktop_realtime_rate_control;
    if ($("ps-force-relay")) $("ps-force-relay").checked = !!portalPrefs.force_relay;
    if ($("ps-pause-min")) $("ps-pause-min").checked = portalPrefs.pause_video_when_minimized !== false;
    if ($("ps-auto-record")) $("ps-auto-record").checked = !!portalPrefs.auto_record_sessions;
    if ($("ps-clipboard-sync")) $("ps-clipboard-sync").checked = portalPrefs.clipboard_sync !== false;
    if ($("ps-remote-cursor")) $("ps-remote-cursor").checked = portalPrefs.use_remote_cursor !== false;
    if ($("ps-swap-ctrl-cmd")) $("ps-swap-ctrl-cmd").checked = !!portalPrefs.swap_macos_ctrl_cmd;
    if ($("ps-mute-local-audio")) $("ps-mute-local-audio").checked = !!portalPrefs.mute_local_audio;
    if ($("ps-auto-vdisplay")) $("ps-auto-vdisplay").checked = portalPrefs.auto_virtual_display !== false;
    if ($("ps-mac-immersive")) $("ps-mac-immersive").checked = portalPrefs.macos_immersive_fullscreen !== false;
    if ($("ps-trusted-only")) $("ps-trusted-only").checked = !!portalPrefs.trusted_devices_only;
    if ($("ps-on-connect")) $("ps-on-connect").checked = !!portalPrefs.privacy_on_connect;
    if ($("ps-mode")) $("ps-mode").value = String(Number(portalPrefs.privacy_mode) === 1 ? 1 : 0);
    if ($("ps-theme")) $("ps-theme").value = String([0, 1, 2].includes(Number(portalPrefs.privacy_theme)) ? Number(portalPrefs.privacy_theme) : 0);
    if ($("ps-show-text")) $("ps-show-text").checked = portalPrefs.privacy_show_text !== false;
    if ($("ps-show-technician")) $("ps-show-technician").checked = portalPrefs.privacy_show_technician !== false;
    if ($("ps-image-opacity")) $("ps-image-opacity").value = String(Math.max(10, Math.min(100, Number(portalPrefs.privacy_image_opacity ?? 100))));
    if ($("ps-show-image")) $("ps-show-image").checked = portalPrefs.privacy_show_image !== false;
    if ($("ps-show-timer")) $("ps-show-timer").checked = portalPrefs.privacy_show_timer !== false;
    if ($("ps-local-unlock")) $("ps-local-unlock").checked = !!portalPrefs.privacy_local_unlock;
    if ($("ps-lock-disconnect")) $("ps-lock-disconnect").checked = !!portalPrefs.lock_on_disconnect;
    if ($("ps-custom-text")) $("ps-custom-text").value = portalPrefs.privacy_custom_text || "";
    const wpMode = Number(portalPrefs.wallpaper_mode || 0);
    if ($("ps-wp-mode")) $("ps-wp-mode").value = String([0, 1, 2].includes(wpMode) ? wpMode : 0);
    if ($("ps-wp-custom-wrap")) $("ps-wp-custom-wrap").style.display = wpMode === 2 ? "flex" : "none";
    if ($("ps-wp-name")) $("ps-wp-name").textContent = portalPrefs.wallpaper_custom_image_name || "Ninguna";
    const callBgMode = Number(portalPrefs.call_bg_mode || 0);
    if ($("ps-call-bg-mode")) $("ps-call-bg-mode").value = String([0, 1, 2].includes(callBgMode) ? callBgMode : 0);
    if ($("ps-call-bg-wrap")) $("ps-call-bg-wrap").style.display = callBgMode === 2 ? "flex" : "none";
    if ($("ps-call-bg-name")) $("ps-call-bg-name").textContent = portalPrefs.call_bg_image_name || "Ninguna";
    renderAllBgSlotGrids();
    renderPrivacyPreview();
  }

  async function loadPortalSettings() {
    showPsAlert("");
    try {
      const res = await api("/api/account/preferences");
      const p = res.preferences || {};
      portalPrefs.show_wol = p.show_wol !== undefined ? !!p.show_wol : true;
      portalPrefs.theme_mode = Number(p.theme_mode || 0);
      portalPrefs.language = Number(p.language || 0);
      portalPrefs.notify_device_status = !!p.notify_device_status;
      portalPrefs.save_remote_previews = p.save_remote_previews !== undefined ? !!p.save_remote_previews : true;
      portalPrefs.show_recent_connections = p.show_recent_connections !== undefined ? !!p.show_recent_connections : true;
      portalPrefs.ip_direct_enabled = !!p.ip_direct_enabled;
      portalPrefs.deskhub_enabled = !!p.deskhub_enabled;
      portalPrefs.video_codec = p.video_codec !== undefined ? Number(p.video_codec) : 1;
      portalPrefs.desktop_realtime_rate_control = !!p.desktop_realtime_rate_control;
      portalPrefs.force_relay = !!p.force_relay;
      portalPrefs.clipboard_sync = p.clipboard_sync !== undefined ? !!p.clipboard_sync : true;
      portalPrefs.use_remote_cursor = p.use_remote_cursor !== undefined ? !!p.use_remote_cursor : true;
      portalPrefs.pause_video_when_minimized = p.pause_video_when_minimized !== undefined ? !!p.pause_video_when_minimized : true;
      portalPrefs.swap_macos_ctrl_cmd = !!p.swap_macos_ctrl_cmd;
      portalPrefs.mute_local_audio = !!p.mute_local_audio;
      portalPrefs.auto_record_sessions = !!p.auto_record_sessions;
      portalPrefs.auto_virtual_display = p.auto_virtual_display !== undefined ? !!p.auto_virtual_display : true;
      portalPrefs.macos_immersive_fullscreen = p.macos_immersive_fullscreen !== undefined ? !!p.macos_immersive_fullscreen : true;
      portalPrefs.trusted_devices_only = !!p.trusted_devices_only;
      portalPrefs.privacy_on_connect = !!p.privacy_on_connect;
      portalPrefs.privacy_mode = Number(p.privacy_mode || 0);
      portalPrefs.privacy_theme = Number(p.privacy_theme || 0);
      portalPrefs.privacy_show_text = p.privacy_show_text !== undefined ? !!p.privacy_show_text : true;
      portalPrefs.privacy_show_image = p.privacy_show_image !== undefined ? !!p.privacy_show_image : true;
      portalPrefs.privacy_show_timer = p.privacy_show_timer !== undefined ? !!p.privacy_show_timer : true;
      portalPrefs.privacy_show_technician = p.privacy_show_technician !== undefined ? !!p.privacy_show_technician : true;
      portalPrefs.privacy_image_opacity = p.privacy_image_opacity !== undefined ? Number(p.privacy_image_opacity) : 100;
      portalPrefs.privacy_local_unlock = !!p.privacy_local_unlock;
      portalPrefs.lock_on_disconnect = !!p.lock_on_disconnect;
      portalPrefs.privacy_custom_text = String(p.privacy_custom_text || "");
      portalPrefs.privacy_custom_image_name = String(p.privacy_custom_image_name || "");
      portalPrefs.privacy_custom_image_b64 = String(p.privacy_custom_image_b64 || "");
      portalPrefs.privacy_slots = normalizeBgSlots(p.privacy_slots, portalPrefs.privacy_custom_image_name, portalPrefs.privacy_custom_image_b64);
      portalPrefs.privacy_active_slot = Number.isInteger(p.privacy_active_slot) ? p.privacy_active_slot : (portalPrefs.privacy_custom_image_b64 ? 0 : -1);
      portalPrefs.wallpaper_mode = Number(p.wallpaper_mode || 0);
      portalPrefs.wallpaper_custom_image_name = String(p.wallpaper_custom_image_name || "");
      portalPrefs.wallpaper_custom_image_b64 = String(p.wallpaper_custom_image_b64 || "");
      portalPrefs.wallpaper_slots = normalizeBgSlots(p.wallpaper_slots, portalPrefs.wallpaper_custom_image_name, portalPrefs.wallpaper_custom_image_b64);
      portalPrefs.wallpaper_active_slot = Number.isInteger(p.wallpaper_active_slot) ? p.wallpaper_active_slot : (portalPrefs.wallpaper_custom_image_b64 ? 0 : -1);
      portalPrefs.call_bg_mode = Number(p.call_bg_mode || 0);
      portalPrefs.call_bg_image_name = String(p.call_bg_image_name || "");
      portalPrefs.call_bg_image_b64 = String(p.call_bg_image_b64 || "");
      portalPrefs.call_bg_slots = normalizeBgSlots(p.call_bg_slots, portalPrefs.call_bg_image_name, portalPrefs.call_bg_image_b64);
      portalPrefs.call_bg_active_slot = Number.isInteger(p.call_bg_active_slot) ? p.call_bg_active_slot : (portalPrefs.call_bg_image_b64 ? 0 : -1);
      applyPrefsToModal();
    } catch (err) {
      showPsAlert("No se pudieron cargar las configuraciones: " + translateError(err.message), "error");
    }
  }

  async function savePortalPrefs(patch, statusMsg) {
    Object.assign(portalPrefs, patch);
    renderPrivacyPreview();
    try {
      await api("/api/account/preferences", {
        method: "POST",
        body: JSON.stringify(patch),
      });
      showPsAlert(statusMsg || "✓ Sincronizado en tiempo real con tu cuenta y apps.", "ok");
    } catch (err) {
      showPsAlert("Error al guardar: " + translateError(err.message), "error");
    }
  }

  $("btn-portal-settings")?.addEventListener("click", () => {
    showPortalPage("modal-portal-settings");
    loadPortalSettings();
  });
  document.querySelectorAll("[data-ps-tab]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const tab = btn.getAttribute("data-ps-tab");
      document.querySelectorAll("[data-ps-tab]").forEach((b) => {
        b.classList.toggle("primary", b === btn);
      });
      document.querySelectorAll("[data-ps-pane]").forEach((pane) => {
        pane.classList.toggle("hidden", pane.getAttribute("data-ps-pane") !== tab);
      });
    });
  });
  $("ps-theme-mode")?.addEventListener("change", (e) => savePortalPrefs({ theme_mode: Number(e.target.value) }));
  $("ps-language")?.addEventListener("change", (e) => savePortalPrefs({ language: Number(e.target.value) }));
  $("ps-notify-status")?.addEventListener("change", (e) => savePortalPrefs({ notify_device_status: !!e.target.checked }));
  $("ps-show-wol")?.addEventListener("change", (e) => {
    showWol = !!e.target.checked;
    savePortalPrefs({ show_wol: showWol });
    render();
  });
  $("ps-save-previews")?.addEventListener("change", (e) => savePortalPrefs({ save_remote_previews: !!e.target.checked }));
  $("ps-show-recent")?.addEventListener("change", (e) => savePortalPrefs({ show_recent_connections: !!e.target.checked }));
  $("ps-ip-direct")?.addEventListener("change", (e) => savePortalPrefs({ ip_direct_enabled: !!e.target.checked }));
  $("ps-deskhub")?.addEventListener("change", (e) => savePortalPrefs({ deskhub_enabled: !!e.target.checked }));
  $("ps-video-codec")?.addEventListener("change", (e) => savePortalPrefs({ video_codec: Number(e.target.value) }));
  $("ps-realtime-rc")?.addEventListener("change", (e) => savePortalPrefs({ desktop_realtime_rate_control: !!e.target.checked }));
  $("ps-force-relay")?.addEventListener("change", (e) => savePortalPrefs({ force_relay: !!e.target.checked }));
  $("ps-pause-min")?.addEventListener("change", (e) => savePortalPrefs({ pause_video_when_minimized: !!e.target.checked }));
  $("ps-auto-record")?.addEventListener("change", (e) => savePortalPrefs({ auto_record_sessions: !!e.target.checked }));
  $("ps-clipboard-sync")?.addEventListener("change", (e) => savePortalPrefs({ clipboard_sync: !!e.target.checked }));
  $("ps-remote-cursor")?.addEventListener("change", (e) => savePortalPrefs({ use_remote_cursor: !!e.target.checked }));
  $("ps-swap-ctrl-cmd")?.addEventListener("change", (e) => savePortalPrefs({ swap_macos_ctrl_cmd: !!e.target.checked }));
  $("ps-mute-local-audio")?.addEventListener("change", (e) => savePortalPrefs({ mute_local_audio: !!e.target.checked }));
  $("ps-auto-vdisplay")?.addEventListener("change", (e) => savePortalPrefs({ auto_virtual_display: !!e.target.checked }));
  $("ps-mac-immersive")?.addEventListener("change", (e) => savePortalPrefs({ macos_immersive_fullscreen: !!e.target.checked }));
  $("ps-trusted-only")?.addEventListener("change", (e) => savePortalPrefs({ trusted_devices_only: !!e.target.checked }));
  $("ps-call-bg-mode")?.addEventListener("change", (e) => {
    const mode = Number(e.target.value);
    if ($("ps-call-bg-wrap")) $("ps-call-bg-wrap").style.display = mode === 2 ? "flex" : "none";
    savePortalPrefs({ call_bg_mode: mode }, "✓ Fondo virtual de videollamada sincronizado.");
  });
  $("ps-on-connect")?.addEventListener("change", (e) => savePortalPrefs({ privacy_on_connect: !!e.target.checked }));
  $("ps-mode")?.addEventListener("change", (e) => savePortalPrefs({ privacy_mode: Number(e.target.value) }));
  $("ps-theme")?.addEventListener("change", (e) => savePortalPrefs({ privacy_theme: Number(e.target.value) }));
  $("ps-show-text")?.addEventListener("change", (e) => savePortalPrefs({ privacy_show_text: !!e.target.checked }));
  $("ps-show-technician")?.addEventListener("change", (e) => savePortalPrefs({ privacy_show_technician: !!e.target.checked }));
  $("ps-image-opacity")?.addEventListener("input", (e) => {
    portalPrefs.privacy_image_opacity = Number(e.target.value);
    renderPrivacyPreview();
  });
  $("ps-image-opacity")?.addEventListener("change", (e) => savePortalPrefs({ privacy_image_opacity: Number(e.target.value) }, "✓ Opacidad de fondo sincronizada."));
  $("ps-show-image")?.addEventListener("change", (e) => savePortalPrefs({ privacy_show_image: !!e.target.checked }));
  $("ps-show-timer")?.addEventListener("change", (e) => savePortalPrefs({ privacy_show_timer: !!e.target.checked }));
  $("ps-local-unlock")?.addEventListener("change", (e) => savePortalPrefs({ privacy_local_unlock: !!e.target.checked }));
  $("ps-lock-disconnect")?.addEventListener("change", (e) => savePortalPrefs({ lock_on_disconnect: !!e.target.checked }));
  $("ps-save-text-btn")?.addEventListener("click", () => {
    const val = ($("ps-custom-text")?.value || "").trim();
    savePortalPrefs({ privacy_custom_text: val }, "✓ Texto de privacidad sincronizado.");
  });
  $("ps-clear-image-btn")?.addEventListener("click", () => {
    savePortalPrefs({ privacy_custom_image_name: "", privacy_custom_image_b64: "" }, "✓ Imagen de fondo eliminada y sincronizada.");
  });
  $("ps-wp-mode")?.addEventListener("change", (e) => {
    const mode = Number(e.target.value);
    if ($("ps-wp-custom-wrap")) $("ps-wp-custom-wrap").style.display = mode === 2 ? "flex" : "none";
    savePortalPrefs({ wallpaper_mode: mode }, "✓ Modo de fondo de escritorio sincronizado.");
  });

  // ==================== RIGHT-CLICK CONTEXT MENU FOR COMPANY FOLDERS ====================
  let ctxFolderTarget = null;
  function closeFolderContextMenu() {
    $("folder-ctx-menu")?.classList.add("hidden");
    ctxFolderTarget = null;
  }
  function openFolderContextMenu(folder, x, y) {
    const menu = $("folder-ctx-menu");
    if (!menu || !folder) return;
    ctxFolderTarget = folder;
    if ($("folder-ctx-title")) $("folder-ctx-title").textContent = folder.name || "Empresa";
    const owned = !!folder.owned;
    menu.querySelector('[data-fctx="subfolder"]')?.classList.toggle("hidden", !owned);
    menu.querySelector('[data-fctx="edit"]')?.classList.toggle("hidden", !owned);
    menu.querySelector('[data-fctx="share"]')?.classList.toggle("hidden", !owned);
    menu.querySelector('[data-fctx="delete"]')?.classList.toggle("hidden", !owned);
    menu.classList.remove("hidden");
    const rect = menu.getBoundingClientRect();
    const left = Math.min(x, window.innerWidth - rect.width - 10);
    const top = Math.min(y, window.innerHeight - rect.height - 10);
    menu.style.left = `${Math.max(8, left)}px`;
    menu.style.top = `${Math.max(8, top)}px`;
  }
  document.addEventListener("click", (e) => {
    if (!$("folder-ctx-menu")?.contains(e.target)) closeFolderContextMenu();
  });
  document.addEventListener("keydown", (e) => {
    if (e.key === "Escape") closeFolderContextMenu();
  });
  document.querySelectorAll("#folder-ctx-menu .folder-ctx-item").forEach((item) => {
    item.addEventListener("click", () => {
      const f = ctxFolderTarget;
      const act = item.dataset.fctx;
      closeFolderContextMenu();
      if (!f) return;
      selectedFolderId = f.id;
      showPortalPage("page-devices");
      render();
      if (act === "add-device") $("btn-add-device")?.click();
      else if (act === "subfolder") $("btn-new-subfolder")?.click();
      else if (act === "edit") $("btn-rename-folder")?.click();
      else if (act === "share") $("btn-share-folder")?.click();
      else if (act === "delete") $("btn-delete-folder")?.click();
    });
  });

  // ==================== 3-SLOT BACKGROUND PICKER (WALLPAPER, CALL, PRIVACY) ====================
  function normalizeBgSlots(raw, legacyName, legacyB64) {
    const out = [null, null, null];
    if (Array.isArray(raw)) {
      for (let i = 0; i < 3; i++) {
        const s = raw[i];
        if (s && typeof s === "object" && s.b64) {
          out[i] = { name: String(s.name || `Fondo ${i + 1}.jpg`), b64: String(s.b64) };
        }
      }
    }
    if (!out[0] && !out[1] && !out[2] && legacyB64) {
      out[0] = { name: String(legacyName || "Fondo 1.jpg"), b64: String(legacyB64) };
    }
    return out;
  }

  let pendingBgUpload = { kind: null, slot: 0 };
  const BG_SLOT_CONFIGS = {
    privacy: {
      gridId: "ps-priv-slots-grid",
      fileId: "ps-image-file",
      slotsKey: "privacy_slots",
      activeKey: "privacy_active_slot",
      nameKey: "privacy_custom_image_name",
      b64Key: "privacy_custom_image_b64",
      maxW: 1600, maxH: 900,
      extraOnSelect: { privacy_show_image: true },
      label: "Fondo de privacidad",
    },
    wallpaper: {
      gridId: "ps-wp-slots-grid",
      fileId: "ps-wp-file",
      slotsKey: "wallpaper_slots",
      activeKey: "wallpaper_active_slot",
      nameKey: "wallpaper_custom_image_name",
      b64Key: "wallpaper_custom_image_b64",
      maxW: 1600, maxH: 900,
      extraOnSelect: { wallpaper_mode: 2 },
      label: "Fondo de escritorio",
    },
    call_bg: {
      gridId: "ps-call-bg-slots-grid",
      fileId: "ps-call-bg-file",
      slotsKey: "call_bg_slots",
      activeKey: "call_bg_active_slot",
      nameKey: "call_bg_image_name",
      b64Key: "call_bg_image_b64",
      maxW: 1280, maxH: 720,
      extraOnSelect: { call_bg_mode: 2 },
      label: "Fondo de videollamada",
    },
  };

  function renderBgSlotGrid(kind) {
    const cfg = BG_SLOT_CONFIGS[kind];
    const grid = $(cfg.gridId);
    if (!grid) return;
    const slots = normalizeBgSlots(portalPrefs[cfg.slotsKey], portalPrefs[cfg.nameKey], portalPrefs[cfg.b64Key]);
    portalPrefs[cfg.slotsKey] = slots;
    const activeIdx = Number.isInteger(portalPrefs[cfg.activeKey]) ? portalPrefs[cfg.activeKey] : -1;
    grid.replaceChildren();
    for (let i = 0; i < 3; i++) {
      const slot = slots[i];
      const isActive = Boolean(slot && i === activeIdx);
      const card = document.createElement("div");
      card.className = "bg-slot-card" + (isActive ? " active" : "");
      const thumb = document.createElement("div");
      thumb.className = "bg-slot-thumb";
      if (slot && slot.b64) {
        const img = document.createElement("img");
        img.src = slot.b64.startsWith("data:") ? slot.b64 : `data:image/jpeg;base64,${slot.b64}`;
        img.alt = slot.name || `Opción ${i + 1}`;
        thumb.append(img);
        if (isActive) {
          const badge = document.createElement("span");
          badge.className = "bg-slot-badge";
          badge.textContent = "✓ Activo";
          thumb.append(badge);
        }
        thumb.title = "Clic para activar este fondo";
        thumb.addEventListener("click", () => selectBgSlot(kind, i));
      } else {
        const empty = document.createElement("span");
        empty.className = "bg-slot-empty";
        empty.textContent = `Espacio ${i + 1} vacío`;
        thumb.append(empty);
        thumb.title = "Clic para subir una imagen";
        thumb.addEventListener("click", () => {
          pendingBgUpload = { kind, slot: i };
          $(cfg.fileId)?.click();
        });
      }
      const foot = document.createElement("div");
      foot.className = "bg-slot-foot";
      const title = document.createElement("div");
      title.className = "bg-slot-title";
      title.textContent = slot ? slot.name : `Opción ${i + 1}`;
      const acts = document.createElement("div");
      acts.className = "bg-slot-actions";
      const btnUp = document.createElement("button");
      btnUp.type = "button";
      btnUp.className = "btn sm " + (slot ? "" : "primary");
      btnUp.textContent = slot ? "Cambiar" : "Subir";
      btnUp.addEventListener("click", () => {
        pendingBgUpload = { kind, slot: i };
        $(cfg.fileId)?.click();
      });
      acts.append(btnUp);
      if (slot) {
        const btnUse = document.createElement("button");
        btnUse.type = "button";
        btnUse.className = "btn sm " + (isActive ? "primary" : "");
        btnUse.textContent = isActive ? "Activo" : "Usar";
        btnUse.disabled = isActive;
        btnUse.addEventListener("click", () => selectBgSlot(kind, i));
        const btnDel = document.createElement("button");
        btnDel.type = "button";
        btnDel.className = "btn sm danger-outline";
        btnDel.textContent = "✕";
        btnDel.title = "Eliminar este fondo";
        btnDel.style.flex = "0 0 auto";
        btnDel.addEventListener("click", () => clearBgSlot(kind, i));
        acts.append(btnUse, btnDel);
      }
      foot.append(title, acts);
      card.append(thumb, foot);
      grid.append(card);
    }
  }

  function renderAllBgSlotGrids() {
    renderBgSlotGrid("privacy");
    renderBgSlotGrid("wallpaper");
    renderBgSlotGrid("call_bg");
  }

  async function selectBgSlot(kind, idx) {
    const cfg = BG_SLOT_CONFIGS[kind];
    const slots = portalPrefs[cfg.slotsKey] || [null, null, null];
    const chosen = slots[idx];
    if (!chosen || !chosen.b64) return;
    portalPrefs[cfg.activeKey] = idx;
    portalPrefs[cfg.nameKey] = chosen.name;
    portalPrefs[cfg.b64Key] = chosen.b64;
    const patch = {
      [cfg.activeKey]: idx,
      [cfg.nameKey]: chosen.name,
      [cfg.b64Key]: chosen.b64,
      ...(cfg.extraOnSelect || {}),
    };
    if (kind === "wallpaper") portalPrefs.wallpaper_mode = 2;
    if (kind === "call_bg") portalPrefs.call_bg_mode = 2;
    if (kind === "privacy") portalPrefs.privacy_show_image = true;
    applyPrefsToModal();
    await savePortalPrefs(patch, `✓ ${cfg.label} #${idx + 1} activado y sincronizado.`);
  }

  async function clearBgSlot(kind, idx) {
    const cfg = BG_SLOT_CONFIGS[kind];
    const slots = (portalPrefs[cfg.slotsKey] || [null, null, null]).slice(0, 3);
    slots[idx] = null;
    portalPrefs[cfg.slotsKey] = slots;
    let activeIdx = Number.isInteger(portalPrefs[cfg.activeKey]) ? portalPrefs[cfg.activeKey] : -1;
    if (activeIdx === idx) {
      activeIdx = slots.findIndex((s) => s && s.b64);
    }
    const activeSlot = activeIdx >= 0 ? slots[activeIdx] : null;
    portalPrefs[cfg.activeKey] = activeIdx;
    portalPrefs[cfg.nameKey] = activeSlot ? activeSlot.name : "";
    portalPrefs[cfg.b64Key] = activeSlot ? activeSlot.b64 : "";
    applyPrefsToModal();
    await savePortalPrefs({
      [cfg.slotsKey]: slots,
      [cfg.activeKey]: activeIdx,
      [cfg.nameKey]: portalPrefs[cfg.nameKey],
      [cfg.b64Key]: portalPrefs[cfg.b64Key],
    }, `✓ ${cfg.label} #${idx + 1} eliminado.`);
  }

  async function handleBgSlotUpload(kind, file) {
    const cfg = BG_SLOT_CONFIGS[kind];
    if (!file) return;
    if (file.size > 5 * 1024 * 1024) {
      showPsAlert("La imagen supera 5 MB. Elige una imagen más ligera.", "error");
      return;
    }
    const idx = (pendingBgUpload.kind === kind && pendingBgUpload.slot >= 0 && pendingBgUpload.slot < 3)
      ? pendingBgUpload.slot : 0;
    showPsAlert(`Procesando y guardando ${cfg.label} #${idx + 1}...`, "ok");
    try {
      const dataUrl = await new Promise((resolve, reject) => {
        const reader = new FileReader();
        reader.onload = () => resolve(String(reader.result || ""));
        reader.onerror = () => reject(new Error("read_failed"));
        reader.readAsDataURL(file);
      });
      const img = await new Promise((resolve, reject) => {
        const el = new Image();
        el.onload = () => resolve(el);
        el.onerror = () => reject(new Error("img_decode_failed"));
        el.src = dataUrl;
      });
      const scale = Math.min(1, cfg.maxW / img.width, cfg.maxH / img.height);
      const canvas = document.createElement("canvas");
      canvas.width = Math.max(1, Math.round(img.width * scale));
      canvas.height = Math.max(1, Math.round(img.height * scale));
      canvas.getContext("2d").drawImage(img, 0, 0, canvas.width, canvas.height);
      const jpegUrl = canvas.toDataURL("image/jpeg", 0.84);
      const b64 = jpegUrl.split(",")[1] || "";
      const fname = (file.name || `${kind}_${idx + 1}.jpg`).replace(/\.[^.]+$/, "") + ".jpg";
      const slots = normalizeBgSlots(portalPrefs[cfg.slotsKey], portalPrefs[cfg.nameKey], portalPrefs[cfg.b64Key]);
      slots[idx] = { name: fname, b64 };
      portalPrefs[cfg.slotsKey] = slots;
      portalPrefs[cfg.activeKey] = idx;
      portalPrefs[cfg.nameKey] = fname;
      portalPrefs[cfg.b64Key] = b64;
      if (kind === "wallpaper") portalPrefs.wallpaper_mode = 2;
      if (kind === "call_bg") portalPrefs.call_bg_mode = 2;
      if (kind === "privacy") portalPrefs.privacy_show_image = true;
      applyPrefsToModal();
      await savePortalPrefs({
        [cfg.slotsKey]: slots,
        [cfg.activeKey]: idx,
        [cfg.nameKey]: fname,
        [cfg.b64Key]: b64,
        ...(cfg.extraOnSelect || {}),
      }, `✓ ${cfg.label} #${idx + 1} guardado y activado.`);
    } catch (err) {
      showPsAlert("No se pudo procesar la imagen: " + (err.message || "error"), "error");
    }
  }

  $("ps-wp-file")?.addEventListener("change", (e) => {
    const file = e.target.files && e.target.files[0];
    e.target.value = "";
    handleBgSlotUpload("wallpaper", file);
  });
  $("ps-call-bg-file")?.addEventListener("change", (e) => {
    const file = e.target.files && e.target.files[0];
    e.target.value = "";
    handleBgSlotUpload("call_bg", file);
  });
  $("ps-image-file")?.addEventListener("change", (e) => {
    const file = e.target.files && e.target.files[0];
    e.target.value = "";
    handleBgSlotUpload("privacy", file);
  });

  // AdminLTE v4 Theme & Sidebar Controls
  (function initPortalLteChrome() {
    const applyTheme = (mode) => {
      document.documentElement.setAttribute("data-theme", mode);
      const btn = $("portal-theme-toggle");
      if (btn) btn.textContent = mode === "dark" ? "☀️" : "🌙";
    };
    applyTheme(localStorage.getItem("torobyte_portal_theme") || "light");
    $("portal-theme-toggle")?.addEventListener("click", () => {
      const next = document.documentElement.getAttribute("data-theme") === "dark" ? "light" : "dark";
      localStorage.setItem("torobyte_portal_theme", next);
      applyTheme(next);
    });
    if (localStorage.getItem("torobyte_portal_sidebar_collapsed") === "1") {
      document.body.classList.add("portal-sidebar-collapsed");
    }
    $("portal-sidebar-toggle")?.addEventListener("click", () => {
      if (window.innerWidth < 900) {
        document.body.classList.toggle("portal-sidebar-mobile-open");
      } else {
        document.body.classList.toggle("portal-sidebar-collapsed");
        localStorage.setItem(
          "torobyte_portal_sidebar_collapsed",
          document.body.classList.contains("portal-sidebar-collapsed") ? "1" : "0"
        );
      }
    });
  })();

  // Auto-refresh online status every 20s while visible
  setInterval(() => {
    if (session && !document.hidden) refresh();
  }, 20000);

  // Boot
  applyWhiteLabelBranding();
  session = loadStoredSession();
  if (session) {
    showPortal();
    refresh();
    loadSoporteRapidoProfile();
  } else {
    showLogin("");
  }
})();
